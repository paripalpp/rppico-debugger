#include "flasher.h"

#include <stdio.h>
#include <string.h>

#include "config.h"
#include "dap.h"
#include "probe_io.h"
#include "stm32g4.h"
#include "vfat.h"

static struct {
    enum { IDLE, HEX, BIN, DONE } state;
    uint32_t next_lba, start_cluster, last_ms;
    uint32_t bin_addr, bin_size;          /* bin_size 0 = 未判明 */
    uint32_t dir_cluster, dir_size;       /* 直近に見た .BIN のディレクトリエントリ */
    uint32_t hex_base;
    char line[1 + 2 * (255 + 5) + 1];
    unsigned line_len;
    uint8_t held[VFAT_SECTOR];            /* bin の末尾を切り詰めるため 1 セクタ遅らせる */
    bool holding;
    bool remount;
} f;

static char status[192] = "Ready. Copy a .hex or .bin file to this drive.\r\n";

const char *flasher_status(void) { return status; }

static void finish(const char *err) {
    const char *end_err = g4_end(!err);
    if (!err) err = end_err;
    if (err) {
        snprintf(status, sizeof status,
                 "FAILED: %s\r\nThe target stays halted if the flash was already modified.\r\n", err);
    } else {
        snprintf(status, sizeof status, "OK: %lu bytes programmed and verified.\r\n",
                 (unsigned long)g4_bytes_written());
    }
    io_disconnect();
    dap_set_locked(false);
    f.state = DONE;
    f.remount = true;
}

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

static void start(uint32_t lba, bool hex) {
    if (dap_is_connected()) {
        snprintf(status, sizeof status, "FAILED: a debugger is connected.\r\n");
    } else if (!io_connect()) {
        snprintf(status, sizeof status, "FAILED: target not ready (check VTref).\r\n");
    } else {
        dap_set_locked(true);
        io_set_clock(MSC_SWD_HZ);
        f.state = hex ? HEX : BIN;
        f.start_cluster = (lba - VFAT_DATA_LBA) / VFAT_SPC + 2;
        f.line_len = 0;
        f.hex_base = 0;
        f.holding = false;
        f.bin_addr = G4_FLASH_BASE;
        f.bin_size = f.dir_cluster == f.start_cluster ? f.dir_size : 0;
        const char *err = g4_begin();
        if (err) finish(err);
        return;
    }
    f.state = DONE;
    f.remount = true;
}

static void directory_sector(const uint8_t *d) {
    for (unsigned i = 0; i < VFAT_SECTOR; i += 32) {
        const uint8_t *e = d + i;
        if (!e[0] || e[0] == 0xe5 || (e[11] & 0x18) || memcmp(e + 8, "BIN", 3)) continue;
        uint32_t cluster = e[26] | (uint32_t)e[27] << 8, size = le32(e + 28);
        if (!cluster || !size) continue;
        f.dir_cluster = cluster;
        f.dir_size = size;
        if (f.state == BIN && cluster == f.start_cluster) {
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
    if (f.state != DONE || now_ms - f.last_ms < MSC_REMOUNT_QUIET_MS) return false;
    bool r = f.remount;
    f.remount = false;
    f.state = IDLE;
    f.dir_cluster = f.dir_size = 0;
    return r;
}
