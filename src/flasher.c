#include "flasher.h"

#include <stdio.h>
#include <string.h>

#include "config.h"
#include "dap.h"
#include "image_store.h"
#include "probe_io.h"
#include "stm32g4.h"
#include "vfat.h"

static struct {
    enum { IDLE, HEX, BIN, DONE } state;
    uint32_t next_lba, start_cluster, last_ms;
    uint32_t bin_addr, bin_size;          /* bin_size 0 = 未判明 */
    uint32_t dir_cluster, dir_size;       /* 直近に見た .HEX/.BIN のディレクトリエントリ */
    char dir_name[STORE_NAME_SIZE];
    char name[STORE_NAME_SIZE];           /* 書き込み中・書き込んだファイル名 */
    bool from_button;                     /* 名前は保存内容のものを表示 */
    bool saved;                           /* 直前の書き込みを保存した */
    uint16_t lfn[131];                    /* 組み立て中の長いファイル名 */
    uint8_t lfn_sum;
    uint32_t hex_base;
    char line[1 + 2 * (255 + 5) + 1];
    unsigned line_len;
    uint8_t held[VFAT_SECTOR];            /* bin の末尾を切り詰めるため 1 セクタ遅らせる */
    bool holding;
    bool remount;
    bool restart_quiet;                   /* 長い処理の後、待ち時間を数え直す */
    bool button_raw, button, button_seen_released;
    uint32_t button_ms;
} f;

static char status[192]; /* 空なら起動後まだ何も書いていない */

const char *flasher_status(void) {
    static char text[VFAT_SECTOR];
    if (status[0]) {
        const char *name = f.from_button ? store_name() : f.name;
        snprintf(text, sizeof text, "%s%s%s%s", status, name[0] ? "File: " : "", name,
                 name[0] ? "\r\n" : "");
        return text;
    }
    uint32_t n = store_size();
    int len = snprintf(text, sizeof text, "Ready. Copy a .hex or .bin file to this drive.\r\n");
    if (n) snprintf(text + len, sizeof text - (size_t)len,
                    "Saved image: %lu bytes. Press the button to program it.\r\n%s%s%s",
                    (unsigned long)n, store_name()[0] ? "File: " : "", store_name(),
                    store_name()[0] ? "\r\n" : "");
    return text;
}

/* 後始末と結果の表示。save が true なら成功時にイメージを保存する。 */
static void complete(const char *err, bool save) {
    const char *save_err = NULL;
    if (!err) err = g4_flush();
    if (!err && save) save_err = store_save(); /* 保存に失敗しても書き込みは続ける */
    const char *end_err = g4_end(!err);
    if (!err) err = end_err;
    f.saved = save && !err && !save_err;
    if (f.saved && f.name[0]) store_set_name(f.name);
    if (err) {
        snprintf(status, sizeof status,
                 "FAILED: %s\r\nThe target stays halted if the flash was already modified.\r\n", err);
    } else {
        int len = snprintf(status, sizeof status, "OK: %lu bytes programmed and verified.\r\n",
                           (unsigned long)(save ? g4_bytes_written() : store_size()));
        if (save_err) snprintf(status + len, sizeof status - (size_t)len,
                               "Image was not saved: %s\r\n", save_err);
    }
    io_disconnect();
    dap_set_locked(false);
    io_result(!err);
    f.state = DONE;
    f.remount = true;
    f.restart_quiet = true;
}

static void finish(const char *err) { complete(err, true); }

static int nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* HEX 1 行を処理する。EOF レコードなら *eof = true。 */
static const char *hex_line(bool *eof) {
    uint8_t rec[255 + 5];
    unsigned n = 0;
    uint8_t sum = 0;
    if (f.line[0] != ':' || !(f.line_len & 1)) return "malformed HEX file";
    for (unsigned i = 1; i + 1 < f.line_len; i += 2) {
        int hi = nibble(f.line[i]), lo = nibble(f.line[i + 1]);
        if (hi < 0 || lo < 0) return "malformed HEX file";
        rec[n] = (uint8_t)(hi << 4 | lo);
        sum = (uint8_t)(sum + rec[n++]);
    }
    if (n < 5 || n != rec[0] + 5u || sum) return "HEX checksum or length error";

    uint32_t offset = (uint32_t)rec[1] << 8 | rec[2];
    switch (rec[3]) {
    case 0x00: return g4_write(f.hex_base + offset, rec + 4, rec[0]);
    case 0x01: *eof = true; return NULL;
    case 0x02: case 0x04:
        if (rec[0] != 2) return "malformed HEX file";
        f.hex_base = ((uint32_t)rec[4] << 8 | rec[5]) << (rec[3] == 0x04 ? 16 : 4);
        return NULL;
    case 0x03: case 0x05: return NULL; /* 開始アドレスは使わない */
    default: return "unsupported HEX record";
    }
}

static void feed_hex(const uint8_t *data) {
    for (unsigned i = 0; i < VFAT_SECTOR; i++) {
        char c = (char)data[i];
        if (c == '\r' || c == '\n') {
            if (!f.line_len) continue;
            bool eof = false;
            const char *err = hex_line(&eof);
            f.line_len = 0;
            if (err || eof) { finish(err); return; }
        } else {
            if (f.line_len >= sizeof f.line - 1) { finish("malformed HEX file"); return; }
            f.line[f.line_len++] = c;
        }
    }
}

static bool program_held(uint32_t len) {
    const char *err = g4_write(f.bin_addr, f.held, len);
    f.holding = false;
    f.bin_addr += len;
    if (err) finish(err);
    return !err;
}

/* bin のサイズまで受け取っていれば完了させる */
static void bin_check_complete(void) {
    if (f.state != BIN || !f.holding || !f.bin_size) return;
    uint32_t done = f.bin_addr - G4_FLASH_BASE;
    if (f.bin_size > done && f.bin_size - done <= VFAT_SECTOR) {
        if (program_held(f.bin_size - done)) finish(NULL);
    }
}

static void feed_bin(const uint8_t *data) {
    if (f.holding && !program_held(VFAT_SECTOR)) return;
    memcpy(f.held, data, VFAT_SECTOR);
    f.holding = true;
    bin_check_complete();
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ベクタテーブルらしいか: 初期 SP が RAM、リセットベクタがフラッシュ内の Thumb アドレス */
static bool looks_like_image(const uint8_t *d) {
    uint32_t sp = le32(d), pc = le32(d + 4);
    bool sp_ok = !(sp & 3) && ((sp > 0x20000000u && sp <= 0x20020000u) ||
                               (sp > 0x10000000u && sp <= 0x10008000u));
    return sp_ok && (pc & 1) && pc >= G4_FLASH_BASE && pc < G4_FLASH_BASE + 0x80000u;
}

static bool looks_like_hex(const uint8_t *d) {
    if (d[0] != ':') return false;
    for (int i = 1; i < 11; i++) if (nibble((char)d[i]) < 0) return false;
    return true;
}

/* ターゲットを確保する。できなければ理由を表示して false。 */
static bool claim_target(void) {
    if (dap_is_connected()) {
        snprintf(status, sizeof status, "FAILED: a debugger is connected.\r\n");
    } else if (!io_connect()) {
        snprintf(status, sizeof status, "FAILED: target not ready (check VTref).\r\n");
    } else {
        dap_set_locked(true);
        io_set_clock(MSC_SWD_HZ);
        return true;
    }
    io_result(false);
    f.state = DONE;
    f.remount = true;
    return false;
}

static void start(uint32_t lba, bool hex) {
    f.start_cluster = (lba - VFAT_DATA_LBA) / VFAT_SPC + 2;
    f.from_button = f.saved = false;
    /* ディレクトリが先に届いていれば名前がわかる。後から届く場合もある */
    strcpy(f.name, f.dir_cluster == f.start_cluster ? f.dir_name : "");
    if (!claim_target()) return;
    f.state = hex ? HEX : BIN;
    f.line_len = 0;
    f.hex_base = 0;
    f.holding = false;
    f.bin_addr = G4_FLASH_BASE;
    f.bin_size = f.dir_cluster == f.start_cluster ? f.dir_size : 0;
    const char *err = g4_begin();
    if (err) finish(err);
}

/* ボタン: 保存したイメージを書き込む */
static void replay(uint32_t now_ms) {
    f.last_ms = now_ms;
    f.from_button = true;
    f.saved = false;
    if (!store_refresh()) {
        snprintf(status, sizeof status, "FAILED: no saved image.\r\n");
        io_result(false);
        f.state = DONE;
        f.remount = true;
        return;
    }
    if (!claim_target()) return;
    const char *err = g4_begin();
    if (!err) err = store_write_to_target();
    complete(err, false);
}

static bool button_pressed(uint32_t now_ms) {
    bool raw = io_button();
    if (raw != f.button_raw) {
        f.button_raw = raw;
        f.button_ms = now_ms;
    }
    if (now_ms - f.button_ms < BUTTON_DEBOUNCE_MS) return false;
    /* 起動時に押しっぱなしでは反応しない */
    if (!raw) f.button_seen_released = true;
    bool edge = raw && !f.button && f.button_seen_released;
    f.button = raw;
    return edge;
}

/* 長いファイル名のエントリ (1 個で UTF-16 13 文字、後ろの部分から順に並ぶ) */
static void lfn_entry(const uint8_t *e) {
    static const uint8_t at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    unsigned seq = e[0] & 0x1f;
    if (e[0] & 0x40) {
        memset(f.lfn, 0, sizeof f.lfn);
        f.lfn_sum = e[13];
    }
    if (!seq || seq > 10 || e[13] != f.lfn_sum) return; /* 長すぎる分は捨てる */
    for (unsigned i = 0; i < 13; i++) {
        uint16_t c = (uint16_t)(e[at[i]] | e[at[i] + 1] << 8);
        f.lfn[(seq - 1) * 13 + i] = c == 0xffff ? 0 : c;
    }
}

/* 8.3 エントリ e の名前を UTF-8 で out に書く */
static void entry_name(const uint8_t *e, char *out) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + e[i]);
    size_t n = 0;
    if (f.lfn[0] && sum == f.lfn_sum) {
        for (unsigned i = 0; f.lfn[i] && n + 4 < STORE_NAME_SIZE; i++) {
            uint16_t c = f.lfn[i];
            if (c >= 0xd800 && c < 0xe000) c = '?'; /* 絵文字などは省略 */
            if (c < 0x80) {
                out[n++] = (char)c;
            } else if (c < 0x800) {
                out[n++] = (char)(0xc0 | c >> 6);
                out[n++] = (char)(0x80 | (c & 0x3f));
            } else {
                out[n++] = (char)(0xe0 | c >> 12);
                out[n++] = (char)(0x80 | (c >> 6 & 0x3f));
                out[n++] = (char)(0x80 | (c & 0x3f));
            }
        }
    } else {
        for (int i = 0; i < 11; i++) {
            if (e[i] == ' ') continue;
            if (i == 8) out[n++] = '.';
            char c = (char)e[i];
            /* e[12] は小文字指定 (bit3=名前, bit4=拡張子) */
            if ((e[12] & (i < 8 ? 0x08 : 0x10)) && c >= 'A' && c <= 'Z') c |= 0x20;
            out[n++] = c;
        }
    }
    out[n] = 0;
}

static void directory_sector(const uint8_t *d) {
    for (unsigned i = 0; i < VFAT_SECTOR; i += 32) {
        const uint8_t *e = d + i;
        if (e[0] && e[0] != 0xe5 && (e[11] & 0x3f) == 0x0f) { lfn_entry(e); continue; }
        bool image = e[0] && e[0] != 0xe5 && !(e[11] & 0x18) &&
                     (!memcmp(e + 8, "BIN", 3) || !memcmp(e + 8, "HEX", 3));
        uint32_t cluster = e[26] | (uint32_t)e[27] << 8, size = le32(e + 28);
        if (!image || !cluster || !size) { f.lfn[0] = 0; continue; }

        f.dir_cluster = cluster;
        f.dir_size = size;
        entry_name(e, f.dir_name);
        f.lfn[0] = 0;
        if (f.state == IDLE || f.from_button || cluster != f.start_cluster) continue;
        strcpy(f.name, f.dir_name);
        if (f.saved) store_set_name(f.name);
        if (f.state == BIN && !memcmp(e + 8, "BIN", 3)) {
            f.bin_size = size;
            bin_check_complete();
        }
    }
}

void flasher_sector(uint32_t lba, const uint8_t *data, uint32_t now_ms) {
    if (f.state == DONE) f.last_ms = now_ms; /* 書き込みが静まってから読み直させる */
    if (lba >= VFAT_ROOT_LBA && lba < VFAT_DATA_LBA) { directory_sector(data); return; }
    if (lba < VFAT_DATA_LBA) return;

    if (f.state == IDLE) {
        bool hex = looks_like_hex(data);
        if ((lba - VFAT_DATA_LBA) % VFAT_SPC || (!hex && !looks_like_image(data))) return;
        f.last_ms = now_ms;
        start(lba, hex);
        if (f.state != HEX && f.state != BIN) return;
        f.next_lba = lba;
    }
    /* 続きでないセクタ (OS が作る管理ファイルなど) は無視する */
    if ((f.state != HEX && f.state != BIN) || lba != f.next_lba) return;
    f.next_lba++;
    f.last_ms = now_ms;
    if (f.state == HEX) feed_hex(data);
    else feed_bin(data);
}

void flasher_task(uint32_t now_ms) {
    if (button_pressed(now_ms) && f.state != HEX && f.state != BIN) replay(now_ms);
    if (f.state == HEX && now_ms - f.last_ms >= MSC_HEX_TIMEOUT_MS) {
        finish("HEX file ended without EOF record");
    } else if (f.state == BIN && now_ms - f.last_ms >= MSC_BIN_TIMEOUT_MS) {
        /* サイズが分からないまま途絶えた場合は、受け取った分を書いて終了 */
        uint32_t done = f.bin_addr - G4_FLASH_BASE;
        if (f.bin_size > done + (f.holding ? VFAT_SECTOR : 0)) finish("file transfer was cut off");
        else if (!f.holding || program_held(VFAT_SECTOR)) finish(NULL);
    }
}

bool flasher_take_remount(uint32_t now_ms) {
    if (f.restart_quiet) { /* PC はこの後でファイル名などを書いてくる */
        f.restart_quiet = false;
        f.last_ms = now_ms;
    }
    if (f.state != DONE || now_ms - f.last_ms < MSC_REMOUNT_QUIET_MS) return false;
    bool r = f.remount;
    f.remount = false;
    f.state = IDLE;
    f.dir_cluster = f.dir_size = 0;
    return r;
}
