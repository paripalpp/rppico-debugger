#include "dap.h"

#include <stdbool.h>
#include <string.h>

#include "config.h"
#include "probe_io.h"
#include "swd.h"

#define DAP_OK    0x00u
#define DAP_ERROR 0xffu

#define TRANSFER_MATCH_VALUE 0x10u
#define TRANSFER_MATCH_MASK  0x20u
#define TRANSFER_MISMATCH    0x10u  /* 応答側のビット */

static struct {
    bool connected;
    swd_config_t swd;
    uint16_t wait_retry;
    uint16_t match_retry;
    uint32_t match_mask;
    volatile bool abort;
} dap;

static bool locked; /* ドライブ経由の書き込み中。USB リセットでは解除しない */

bool dap_is_connected(void) { return dap.connected; }

void dap_set_locked(bool on) { locked = on; }

void dap_init(void) {
    memset(&dap, 0, sizeof dap);
    dap.swd.turnaround = 1;
    dap.wait_retry = 100;
}

void dap_abort(void) { dap.abort = true; }

void dap_target_lost(void) { dap.connected = false; }

static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint8_t transfer_retry(uint8_t request, uint32_t *data) {
    uint32_t retry = dap.wait_retry;
    uint8_t ack;
    do {
        ack = swd_transfer(&dap.swd, request, data);
        if (ack != SWD_ACK_WAIT) break;
        io_idle();
    } while (retry-- && !dap.abort);
    return ack;
}

/* コマンド全体の長さ。req が途中で切れていれば 0。 */
static uint32_t command_length(const uint8_t *req, uint32_t len) {
    uint32_t n = 1;
    switch (req[0]) {
    case 0x00: case 0x02: case 0x13: n = 2; break;
    case 0x01: case 0x09: n = 3; break;
    case 0x03: case 0x0a: n = 1; break;
    case 0x04: n = 6; break;
    case 0x08: n = 6; break;
    case 0x10: n = 7; break;
    case 0x11: n = 5; break;
    case 0x05:
        if (len < 3) return 0;
        n = 3;
        for (unsigned i = 0; i < req[2]; i++) {
            if (n >= len) return 0;
            uint8_t r = req[n++];
            if (!(r & SWD_REQ_RNW) || (r & TRANSFER_MATCH_VALUE)) n += 4;
        }
        break;
    case 0x06:
        if (len < 5) return 0;
        n = 5;
        if (!(req[4] & SWD_REQ_RNW)) n += 4u * get16(req + 2);
        break;
    case 0x12:
        if (len < 2) return 0;
        n = 2 + ((req[1] ? req[1] : 256u) + 7) / 8;
        break;
    case 0x1d:
        if (len < 2) return 0;
        n = 2;
        for (unsigned i = 0; i < req[1]; i++) {
            if (n >= len) return 0;
            uint8_t info = req[n++];
            unsigned bits = info & 0x3f;
            if (!bits) bits = 64;
            if (!(info & 0x80)) n += (bits + 7) / 8;
        }
        break;
    default: return 0;
    }
    return n <= len ? n : 0;
}

static uint32_t info_string(uint8_t *out, uint32_t cap, const char *s) {
    size_t n = strlen(s) + 1;
    if (n + 1 > cap) n = 0;
    out[0] = (uint8_t)n;
    memcpy(out + 1, s, n);
    return 1 + (uint32_t)n;
}

static uint32_t cmd_info(uint8_t id, uint8_t *out, uint32_t cap) {
    switch (id) {
    case 0x01: return info_string(out, cap, "DIY");
    case 0x02: return info_string(out, cap, "RP2040 CMSIS-DAP");
    case 0x03: return info_string(out, cap, io_serial());
    case 0x04: return info_string(out, cap, "2.1.0");     /* プロトコル版 */
    case 0x09: return info_string(out, cap, FW_VERSION);
    case 0xf0: out[0] = 1; out[1] = 0x01; return 2;       /* SWD のみ */
    case 0xfe: out[0] = 1; out[1] = DAP_PACKET_COUNT; return 2;
    case 0xff:
        out[0] = 2; out[1] = DAP_PACKET_SIZE & 0xff; out[2] = DAP_PACKET_SIZE >> 8;
        return 3;
    default: out[0] = 0; return 1;
    }
}

/* resp = [id, count, ack, data...] */
static uint32_t cmd_transfer(const uint8_t *req, uint8_t *resp, uint32_t cap) {
    const uint8_t *p = req + 3;
    uint32_t pos = 3;
    unsigned done = 0;
    uint8_t ack = 0;
    bool post_read = false, check_write = false;
    uint32_t data;

    dap.abort = false;
    for (unsigned i = 0; dap.connected && i < req[2]; i++) {
        uint8_t r = *p++;
        bool ap = r & SWD_REQ_APNDP;
        if (r & SWD_REQ_RNW) {
            bool match = r & TRANSFER_MATCH_VALUE;
            if (post_read) {
                /* 前の AP 読み出し結果を回収する */
                if (pos + 4 > cap) break;
                if (ap && !match) {
                    ack = transfer_retry(r & 0x0f, &data);
                } else {
                    ack = transfer_retry(SWD_DP_RDBUFF, &data);
                    post_read = false;
                }
                if (ack != SWD_ACK_OK) break;
                put32(resp + pos, data);
                pos += 4;
            }
            if (match) {
                uint32_t expect = get32(p);
                p += 4;
                if (ap) {
                    ack = transfer_retry(r & 0x0f, NULL);
                    if (ack != SWD_ACK_OK) break;
                }
                uint32_t retry = dap.match_retry;
                for (;;) {
                    ack = transfer_retry(r & 0x0f, &data);
                    if (ack != SWD_ACK_OK || (data & dap.match_mask) == expect) break;
                    if (!retry-- || dap.abort) { ack |= TRANSFER_MISMATCH; break; }
                    io_idle();
                }
            } else if (ap) {
                if (!post_read) {
                    ack = transfer_retry(r & 0x0f, NULL);
                    post_read = true;
                } else {
                    ack = SWD_ACK_OK;
                }
            } else {
                if (pos + 4 > cap) break;
                ack = transfer_retry(r & 0x0f, &data);
                if (ack == SWD_ACK_OK) { put32(resp + pos, data); pos += 4; }
            }
            check_write = false;
        } else {
            if (post_read) {
                if (pos + 4 > cap) break;
                ack = transfer_retry(SWD_DP_RDBUFF, &data);
                if (ack != SWD_ACK_OK) break;
                put32(resp + pos, data);
                pos += 4;
                post_read = false;
            }
            data = get32(p);
            p += 4;
            if (r & TRANSFER_MATCH_MASK) {
                dap.match_mask = data;
                ack = SWD_ACK_OK;
            } else {
                ack = transfer_retry(r & 0x0f, &data);
                check_write = true;
            }
        }
        if (ack != SWD_ACK_OK) break;
        done++;
        if (dap.abort) break;
    }

    if (ack == SWD_ACK_OK) {
        if (post_read && pos + 4 <= cap) {
            ack = transfer_retry(SWD_DP_RDBUFF, &data);
            if (ack == SWD_ACK_OK) { put32(resp + pos, data); pos += 4; }
        } else if (check_write) {
            ack = transfer_retry(SWD_DP_RDBUFF, NULL);
        }
    }
    resp[1] = (uint8_t)done;
    resp[2] = ack;
    return pos;
}

/* resp = [id, count_lo, count_hi, ack, data...] */
static uint32_t cmd_transfer_block(const uint8_t *req, uint8_t *resp, uint32_t cap) {
    unsigned count = get16(req + 2), done = 0;
    uint8_t r = req[4] & 0x0f;
    uint32_t pos = 4, data;
    uint8_t ack = 0;

    dap.abort = false;
    if (dap.connected && count) {
        if (r & SWD_REQ_RNW) {
            if (count > (cap - 4) / 4) count = (cap - 4) / 4;
            ack = SWD_ACK_OK;
            if (r & SWD_REQ_APNDP) ack = transfer_retry(r, NULL);
            while (ack == SWD_ACK_OK && done < count && !dap.abort && dap.connected) {
                bool last = (r & SWD_REQ_APNDP) && done == count - 1;
                ack = transfer_retry(last ? SWD_DP_RDBUFF : r, &data);
                if (ack != SWD_ACK_OK) break;
                put32(resp + pos, data);
                pos += 4;
                done++;
            }
        } else {
            const uint8_t *p = req + 5;
            while (done < count && !dap.abort && dap.connected) {
                data = get32(p);
                p += 4;
                ack = transfer_retry(r, &data);
                if (ack != SWD_ACK_OK) break;
                done++;
            }
            if (ack == SWD_ACK_OK) ack = transfer_retry(SWD_DP_RDBUFF, NULL);
        }
    }
    resp[1] = (uint8_t)done;
    resp[2] = (uint8_t)(done >> 8);
    resp[3] = ack;
    return pos;
}

static void cmd_swj_sequence(const uint8_t *req) {
    unsigned bits = req[1] ? req[1] : 256;
    for (const uint8_t *p = req + 2; bits; p++) {
        unsigned n = bits > 8 ? 8 : bits;
        io_write_bits(*p, n);
        bits -= n;
    }
}

static uint32_t cmd_swd_sequence(const uint8_t *req, uint8_t *resp, uint32_t cap) {
    const uint8_t *p = req + 2;
    uint32_t pos = 2;
    resp[1] = dap.connected ? DAP_OK : DAP_ERROR;
    for (unsigned i = 0; dap.connected && i < req[1]; i++) {
        uint8_t info = *p++;
        unsigned bits = info & 0x3f;
        if (!bits) bits = 64;
        if ((info & 0x80) && pos + (bits + 7) / 8 > cap) { resp[1] = DAP_ERROR; break; }
        while (bits) {
            unsigned n = bits > 8 ? 8 : bits;
            if (info & 0x80) resp[pos++] = (uint8_t)io_read_bits(n);
            else io_write_bits(*p++, n);
            bits -= n;
        }
    }
    return pos;
}

/* 1 コマンドを実行する。*used に消費した要求バイト数を返す。 */
static uint32_t execute(const uint8_t *req, uint32_t len, uint8_t *resp, uint32_t cap,
                        uint32_t *used) {
    /* 固定長の応答が必ず入る余裕を要求する */
    uint32_t need = len ? command_length(req, len) : 0;
    if (!need || cap < 8) {
        *used = len;
        resp[0] = DAP_ERROR;
        return 1;
    }
    *used = need;
    resp[0] = req[0];
    resp[1] = DAP_OK;

    switch (req[0]) {
    case 0x00: return 1 + cmd_info(req[1], resp + 1, cap - 1);
    case 0x01: io_led(req[1], req[2] != 0); return 2;
    case 0x02: /* Connect: 0=既定, 1=SWD */
        if (req[1] <= 1 && !locked && io_connect()) {
            dap.connected = true;
            resp[1] = 1;
        } else {
            resp[1] = 0;
        }
        return 2;
    case 0x03:
        if (!locked) io_disconnect();
        dap.connected = false;
        return 2;
    case 0x04:
        dap.swd.idle_cycles = req[1];
        dap.wait_retry = get16(req + 2);
        dap.match_retry = get16(req + 4);
        return 2;
    case 0x05: return cmd_transfer(req, resp, cap);
    case 0x06: return cmd_transfer_block(req, resp, cap);
    case 0x08: {
        uint32_t data = get32(req + 2);
        if (!dap.connected || transfer_retry(0x00, &data) != SWD_ACK_OK) resp[1] = DAP_ERROR;
        return 2;
    }
    case 0x09: io_delay_us(get16(req + 1)); return 2;
    case 0x0a: resp[2] = 0; return 3; /* デバイス固有リセット手順なし */
    case 0x10: resp[1] = io_swj_pins(req[1], req[2], get32(req + 3)); return 2;
    case 0x11: {
        uint32_t hz = get32(req + 1);
        if (hz) io_set_clock(hz);
        else resp[1] = DAP_ERROR;
        return 2;
    }
    case 0x12:
        if (dap.connected) cmd_swj_sequence(req);
        else resp[1] = DAP_ERROR;
        return 2;
    case 0x13:
        dap.swd.turnaround = (uint8_t)((req[1] & 3) + 1);
        dap.swd.data_phase = req[1] & 4;
        return 2;
    case 0x1d: return cmd_swd_sequence(req, resp, cap);
    default:
        resp[0] = DAP_ERROR;
        return 1;
    }
}

uint32_t dap_process(const uint8_t *req, uint32_t req_len, uint8_t *resp, uint32_t resp_cap) {
    uint32_t used;
    if (req_len < 2 || req[0] != 0x7f) /* DAP_ExecuteCommands 以外 */
        return execute(req, req_len, resp, resp_cap, &used);

    uint32_t in = 2, out = 2;
    unsigned done = 0;
    while (done < req[1] && in < req_len && resp_cap - out >= 8) {
        out += execute(req + in, req_len - in, resp + out, resp_cap - out, &used);
        in += used;
        done++;
    }
    resp[0] = 0x7f;
    resp[1] = (uint8_t)done;
    return out;
}
