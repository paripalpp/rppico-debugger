/* ドライブへのセクタ書き込み → 模擬 STM32G474 のフラッシュ、までの通しテスト。
 * 引数に .hex を渡すと、それを書き込んでフラッシュ内容を stdout に出力する。 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "dap.h"
#include "flasher.h"
#include "image_store.h"
#include "probe_io.h"
#include "swd.h"
#include "vfat.h"

#define FSIZE 0x80000u
static uint8_t flash[FSIZE];
static struct {
    uint32_t tar, rdbuff, cr, sr, optr, idcode, dhcsr, demcr;
    int key, resets, erases, halted;
} t;
static uint32_t pend_addr, pend_lo;

static uint32_t mem_read(uint32_t a) {
    if (a >= 0x08000000u && a < 0x08000000u + FSIZE) {
        uint32_t v;
        memcpy(&v, flash + (a - 0x08000000u), 4);
        return v;
    }
    switch (a) {
    case 0xe0042000u: return t.idcode;
    case 0xe000edf0u: return t.halted ? 1u << 17 : 0;
    case 0x1fff75e0u: return 0xffff0200u; /* 512KB */
    case 0x40022010u: return t.sr;
    case 0x40022014u: return t.cr;
    case 0x40022020u: return t.optr;
    default: return 0;
    }
}

static void mem_write(uint32_t a, uint32_t v) {
    if (a >= 0x08000000u && a < 0x08000000u + FSIZE) {
        assert((t.cr & 1) && !(t.cr >> 31));
        if (!(a & 4)) { pend_addr = a; pend_lo = v; return; }
        assert(a == pend_addr + 4);      /* 必ず 64bit 単位 */
        uint32_t o = pend_addr - 0x08000000u;
        for (int i = 0; i < 8; i++) if (flash[o + i] != 0xff) { t.sr |= 1u << 3; return; }
        memcpy(flash + o, &pend_lo, 4);
        memcpy(flash + o + 4, &v, 4);
        return;
    }
    switch (a) {
    case 0xe000edf0u: t.dhcsr = v; if (!(v & 2)) t.halted = 0; break;
    case 0xe000edfcu: t.demcr = v; break;
    case 0xe000ed0cu: t.resets++; t.halted = t.demcr & 1; break;
    case 0x40022008u:
        if (v == 0x45670123u) t.key = 1;
        else if (t.key && v == 0xcdef89abu) t.cr &= ~(1u << 31);
        break;
    case 0x40022010u: t.sr &= ~v; break;
    case 0x40022014u:
        if (t.cr >> 31) break;
        t.cr = v;
        if ((v & 2) && (v & (1u << 16))) {
            unsigned page = (v >> 3) & 0x7f, ps = (t.optr >> 22 & 1) ? 2048 : 4096;
            unsigned bank = (v >> 11) & 1;
            memset(flash + bank * (FSIZE / 2) + page * ps, 0xff, ps);
            t.erases++;
        }
        break;
    }
}

uint8_t swd_transfer(const swd_config_t *c, uint8_t req, uint32_t *d) {
    (void)c;
    switch (req) {
    case 0x02: *d = 0x2ba01477u; break;
    case 0x06: *d = 0xf0000000u; break;
    case 0x05: t.tar = *d; break;
    case 0x0d: mem_write(t.tar, *d); t.tar += 4; break;
    case 0x0f: { uint32_t v = mem_read(t.tar); t.tar += 4; if (d) *d = t.rdbuff; t.rdbuff = v; break; }
    case 0x0e: if (d) *d = t.rdbuff; break;
    }
    return SWD_ACK_OK;
}

/* ---- io モック ---- */
static int ready = 1, locked_seen;
void io_write_bits(uint32_t d, unsigned n) { (void)d; (void)n; }
uint32_t io_read_bits(unsigned n) { (void)n; return 0; }
void io_set_clock(uint32_t hz) { (void)hz; }
bool io_connect(void) { return ready; }
void io_disconnect(void) {}
uint8_t io_swj_pins(uint8_t v, uint8_t s, uint32_t w) { (void)s; (void)w; return v; }
void io_delay_us(uint32_t us) { (void)us; }
void io_idle(void) {}
void io_busy(void) {}
void io_led(uint8_t a, bool b) { (void)a; (void)b; }
const char *io_serial(void) { return "0"; }
bool dap_is_connected(void) { return false; }
void dap_set_locked(bool on) { if (on) locked_seen = 1; }

static uint8_t store[0x200000];
static int button, result = -1, store_writes;
bool io_button(void) { return button; }
void io_result(bool ok) { result = ok; }
const uint8_t *io_store_ptr(uint32_t o) { return store + o; }
void io_store_erase(uint32_t o, uint32_t n) {
    assert(!(o % 4096) && !(n % 4096) && o >= STORE_HEADER_OFFSET && o + n <= sizeof store);
    memset(store + o, 0xff, n);
}
void io_store_program(uint32_t o, const uint8_t *d, uint32_t n) {
    assert(!(o % 256) && !(n % 256) && o >= STORE_HEADER_OFFSET && o + n <= sizeof store);
    for (uint32_t i = 0; i < n; i++) assert(store[o + i] == 0xff);
    memcpy(store + o, d, n);
    store_writes++;
}

static uint32_t now = 1000;

/* ボタンを一度離してから押す */
static void press(void) {
    for (int level = 0; level < 2; level++) {
        button = level;
        flasher_task(now += 1);
        flasher_task(now += 100);
    }
    button = 0;            /* 離した状態も認識させる */
    flasher_task(now += 1);
    flasher_task(now += 100);
}

/* 長いファイル名つきのディレクトリセクタを書く (Linux と同じ並び) */
static void long_entry(const uint16_t *name, unsigned len, const char *sfn, uint32_t size) {
    static const uint8_t at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    uint8_t sec[512] = {0}, sum = 0;
    for (int i = 0; i < 11; i++) sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + (uint8_t)sfn[i]);
    unsigned count = (len + 12) / 13;
    for (unsigned k = 0; k < count; k++) {
        unsigned seq = count - k;
        uint8_t *e = sec + 32 * k;
        e[0] = (uint8_t)(seq | (k ? 0 : 0x40));
        e[11] = 0x0f;
        e[13] = sum;
        for (unsigned i = 0; i < 13; i++) {
            unsigned p = (seq - 1) * 13 + i;
            uint16_t c = p < len ? name[p] : p == len ? 0 : 0xffff;
            e[at[i]] = (uint8_t)c;
            e[at[i] + 1] = (uint8_t)(c >> 8);
        }
    }
    uint8_t *e = sec + 32 * count;
    memcpy(e, sfn, 11);
    e[26] = 3;
    memcpy(e + 28, &size, 4);
    flasher_sector(VFAT_ROOT_LBA, sec, ++now);
}

static void ascii_entry(const char *name, const char *sfn) {
    uint16_t w[64];
    unsigned n = 0;
    while (name[n]) { w[n] = (uint8_t)name[n]; n++; }
    long_entry(w, n, sfn, 1234);
}

#define SHOWS(s) (strstr(flasher_status(), "File: " s "\r\n") != NULL)

/* ---- テスト ---- */
static void reset_target(void) {
    memset(&t, 0, sizeof t);
    t.cr = 1u << 31;
    t.optr = (1u << 22) | 0xaa; /* dual bank, RDP level 0 */
    t.idcode = 0x20036469u;
    memset(flash, 0x5a, sizeof flash);
}

/* 前の書き込みを片付ける (再マウント) */
static void settle(void) {
    now += 10000;
    flasher_task(now);
    flasher_take_remount(now += 10000); /* 待ち時間の数え直し */
    flasher_take_remount(now += 10000);
}

static void copy_file(const uint8_t *p, size_t len) {
    for (size_t off = 0, i = 0; off < len; off += 512, i++) {
        uint8_t sec[512] = {0};
        memcpy(sec, p + off, len - off < 512 ? len - off : 512);
        flasher_sector(VFAT_DATA_LBA + VFAT_SPC * 1 + (uint32_t)i, sec, ++now);
    }
}

static void dir_entry(const char *name, uint32_t size) {
    uint8_t sec[512] = {0};
    memcpy(sec, name, 11);
    sec[26] = 3; /* cluster */
    memcpy(sec + 28, &size, 4);
    flasher_sector(VFAT_ROOT_LBA, sec, ++now);
}

static size_t hex_record(char *o, unsigned addr, unsigned type, const uint8_t *d, unsigned n) {
    uint8_t sum = (uint8_t)(n + (addr >> 8) + addr + type);
    size_t k = (size_t)sprintf(o, ":%02X%04X%02X", n, addr & 0xffff, type);
    for (unsigned i = 0; i < n; i++) { k += (size_t)sprintf(o + k, "%02X", d[i]); sum = (uint8_t)(sum + d[i]); }
    return k + (size_t)sprintf(o + k, "%02X\r\n", (uint8_t)-sum);
}

#define OK_STATUS()     (!strncmp(flasher_status(), "OK:", 3))
#define FAIL_WITH(s)    (!strncmp(flasher_status(), "FAILED:", 7) && strstr(flasher_status(), s))

static uint8_t image[5000];
static char hex[20000];

static size_t make_hex(unsigned upper) {
    uint8_t up[2] = {(uint8_t)(upper >> 8), (uint8_t)upper};
    size_t n = hex_record(hex, 0, 4, up, 2);
    for (unsigned a = 0; a < sizeof image; a += 16)
        n += hex_record(hex + n, a, 0, image + a, sizeof image - a < 16 ? sizeof image - a : 16);
    return n + hex_record(hex + n, 0, 1, NULL, 0);
}

int main(int argc, char **argv) {
    memset(store, 0xff, sizeof store);
    if (argc > 1) {
        FILE *fp = fopen(argv[1], "rb");
        assert(fp);
        static uint8_t file[2000000];
        size_t len = fread(file, 1, sizeof file, fp);
        fclose(fp);
        reset_target();
        memset(flash, 0xff, sizeof flash);
        copy_file(file, len);
        fprintf(stderr, "%s", flasher_status());
        if (!OK_STATUS()) return 1;
        fwrite(flash, 1, sizeof flash, stdout);
        return 0;
    }

    for (unsigned i = 0; i < sizeof image; i++) image[i] = (uint8_t)(i * 7 + 3);
    uint32_t sp = 0x20020000u, pc = 0x08000101u;
    memcpy(image, &sp, 4);
    memcpy(image + 4, &pc, 4);

    /* HEX */
    reset_target();
    size_t n = make_hex(0x0800);
    copy_file((const uint8_t *)hex, n);
    assert(OK_STATUS() && locked_seen);
    assert(!memcmp(flash, image, sizeof image));
    assert(t.erases == 3 && flash[3 * 2048] == 0x5a); /* 触れたページだけ消去 */
    assert((t.cr >> 31) && t.resets == 2 && !t.halted);
    settle();

    /* BIN: ディレクトリのサイズが先に届く */
    reset_target();
    dir_entry("APP     BIN", sizeof image);
    copy_file(image, sizeof image);
    assert(OK_STATUS());
    assert(!memcmp(flash, image, sizeof image) && flash[sizeof image] == 0xff);
    settle();

    /* BIN: サイズが後から届く */
    reset_target();
    copy_file(image, sizeof image);
    dir_entry("APP     BIN", sizeof image);
    assert(OK_STATUS() && flash[sizeof image] == 0xff && !memcmp(flash, image, sizeof image));
    settle();

    /* 2 バンク目、単一バンク構成 */
    for (int dual = 0; dual < 2; dual++) {
        reset_target();
        if (!dual) t.optr = 0xaa;
        n = make_hex(0x0804);
        copy_file((const uint8_t *)hex, n);
        assert(OK_STATUS() && !memcmp(flash + FSIZE / 2, image, sizeof image) && flash[0] == 0x5a);
        settle();
    }

    /* 失敗系: フラッシュ外、壊れた行、EOF なし、保護、品種違い、未接続 */
    reset_target();
    n = make_hex(0x1fff);
    copy_file((const uint8_t *)hex, n);
    assert(FAIL_WITH("outside") && t.erases == 0);
    settle();

    reset_target();
    n = make_hex(0x0800);
    hex[2000] = 'Z';
    copy_file((const uint8_t *)hex, n);
    assert(FAIL_WITH("HEX") && t.erases && t.halted);
    settle();

    reset_target();
    n = make_hex(0x0800);
    copy_file((const uint8_t *)hex, n - 600);
    settle();
    assert(FAIL_WITH("EOF") && t.halted);

    reset_target();
    t.optr = (1u << 22) | 0xbb;
    copy_file((const uint8_t *)hex, make_hex(0x0800));
    assert(FAIL_WITH("protected") && t.erases == 0 && flash[0] == 0x5a && !t.halted);
    settle();

    reset_target();
    t.idcode = 0x468;
    copy_file((const uint8_t *)hex, make_hex(0x0800));
    assert(FAIL_WITH("unsupported") && t.erases == 0 && !t.halted && (t.cr >> 31));
    settle();

    reset_target();
    ready = 0;
    copy_file((const uint8_t *)hex, make_hex(0x0800));
    assert(FAIL_WITH("VTref") && t.resets == 0);
    ready = 1;
    settle();

    /* 関係ないファイルは無視 */
    reset_target();
    copy_file((const uint8_t *)"[.ShellClassInfo]\r\n", 19);
    assert(t.resets == 0);

    /* 仮想ドライブ */
    uint8_t sec[512];
    vfat_read(0, sec, "x");
    assert(sec[510] == 0x55 && sec[511] == 0xaa);
    vfat_read(VFAT_ROOT_LBA, sec, "hello");
    assert(!memcmp(sec + 32, "STATUS  TXT", 11) && sec[32 + 28] == 5);

    /* 保存とボタン書き込み */
    memset(store, 0xff, sizeof store);
    settle();
    reset_target();
    press();
    assert(FAIL_WITH("no saved image") && result == 0 && t.resets == 0);
    settle();

    reset_target();
    copy_file((const uint8_t *)hex, make_hex(0x0800));
    assert(OK_STATUS() && result == 1 && store_size() == sizeof image);
    settle();

    reset_target();            /* 別の (中身が違う) ターゲット */
    press();
    assert(OK_STATUS() && result == 1 && !t.halted);
    assert(!memcmp(flash, image, sizeof image) && flash[sizeof image] == 0xff && flash[3 * 2048] == 0x5a);
    settle();

    int before = store_writes; /* 同じ内容は書き直さない */
    reset_target();
    copy_file((const uint8_t *)hex, make_hex(0x0800));
    assert(OK_STATUS() && store_writes == before);
    settle();

    reset_target();            /* 書き込みに失敗しても保存内容は残る */
    t.idcode = 0x468;
    copy_file((const uint8_t *)hex, make_hex(0x0804));
    assert(result == 0 && store_size() == sizeof image);
    settle();

    reset_target();            /* 単一バンク構成 (4KB ページ) で保存して書き戻す */
    t.optr = 0xaa;
    copy_file((const uint8_t *)hex, make_hex(0x0804));
    settle();
    reset_target();
    press();
    assert(OK_STATUS() && !memcmp(flash + FSIZE / 2, image, sizeof image) && flash[0] == 0x5a);
    settle();

    reset_target();            /* 押しっぱなしで繰り返さない */
    button = 1;
    flasher_task(now += 100);
    flasher_task(now += 100);
    int resets = t.resets;
    flasher_task(now += 10000);
    assert(resets == 2 && t.resets == resets);
    button = 0;
    settle();

    store[STORE_DATA_OFFSET + FSIZE / 2] ^= 1; /* 壊れた保存内容は使わない */
    assert(store_refresh() == 0);
    reset_target();
    press();
    assert(FAIL_WITH("no saved image") && t.erases == 0);

    /* ファイル名: 後から届く長い名前、ボタン書き込みでの表示 */
    button = 0;
    settle();
    memset(store, 0xff, sizeof store);
    store_refresh();
    reset_target();
    copy_file((const uint8_t *)hex, make_hex(0x0800));
    ascii_entry("STM_UNM_P2_ver.4.0.1.hex", "STM_UN~1HEX");
    assert(OK_STATUS() && SHOWS("STM_UNM_P2_ver.4.0.1.hex"));
    assert(!strcmp(store_name(), "STM_UNM_P2_ver.4.0.1.hex") && store_refresh());
    settle();
    reset_target();
    press();
    assert(OK_STATUS() && SHOWS("STM_UNM_P2_ver.4.0.1.hex"));
    settle();

    reset_target();            /* 同じ内容を別名で: 名前だけ更新。先に届く場合 */
    ascii_entry("renamed firmware.hex", "RENAME~1HEX");
    copy_file((const uint8_t *)hex, make_hex(0x0800));
    assert(SHOWS("renamed firmware.hex") && !strcmp(store_name(), "renamed firmware.hex"));
    settle();

    reset_target();            /* 日本語名 */
    copy_file((const uint8_t *)hex, make_hex(0x0800));
    const uint16_t ja[] = {0x30c6, 0x30b9, 0x30c8, '.', 'h', 'e', 'x'};
    long_entry(ja, 7, "TEST~1  HEX", 99);
    assert(SHOWS("\xe3\x83\x86\xe3\x82\xb9\xe3\x83\x88.hex"));
    settle();

    reset_target();            /* 短い名前だけ (小文字指定) */
    {
        uint8_t sec[512] = {0};
        memcpy(sec, "APP     HEX", 11);
        sec[12] = 0x18; sec[26] = 3; sec[28] = 9;
        copy_file((const uint8_t *)hex, make_hex(0x0800));
        flasher_sector(VFAT_ROOT_LBA, sec, ++now);
    }
    assert(SHOWS("app.hex"));
    settle();

    /* 書き込みに時間がかかっても、直後にはドライブを取り外さず名前を受け取る */
    reset_target();
    copy_file((const uint8_t *)hex, make_hex(0x0800));
    assert(!flasher_take_remount(now += 4000));  /* 処理直後の最初の呼び出し */
    assert(!flasher_take_remount(now += 1000));
    ascii_entry("late.hex", "LATE    HEX");
    assert(SHOWS("late.hex"));
    assert(!flasher_take_remount(now += MSC_REMOUNT_QUIET_MS - 100));
    assert(flasher_take_remount(now += 200));

    puts("OK: flash tests");
    return 0;
}
