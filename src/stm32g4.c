/* レジスタ定義は RM0440 (CMSIS の stm32g474xx.h) による */
#include "stm32g4.h"

#include <string.h>

#include "probe_io.h"
#include "target_swd.h"

#define DHCSR      0xe000edf0u
#define DEMCR      0xe000edfcu
#define AIRCR      0xe000ed0cu
#define DBG_IDCODE 0xe0042000u
#define DBG_FZR1   0xe0042008u
#define FLASH_SIZE_REG 0x1fff75e0u
#define FLASH_KEYR 0x40022008u
#define FLASH_SR   0x40022010u
#define FLASH_CR   0x40022014u
#define FLASH_OPTR 0x40022020u

#define SR_ERRORS  0x0000c3fau /* OPERR..FASTERR, RDERR, OPTVERR */
#define SR_BSY     0x00010000u
#define CR_PG      (1u << 0)
#define CR_PER     (1u << 1)
#define CR_PNB_POS 3
#define CR_BKER    (1u << 11)
#define CR_STRT    (1u << 16)
#define CR_LOCK    (1u << 31)
#define OPTR_DBANK (1u << 22)

#define DEV_ID_G47X 0x469u

static struct {
    uint32_t flash_size, page_size, bank_size;
    bool dual, pg;
    bool attached, unlocked, erasing; /* 後始末の要否 */
    uint8_t erased[32];   /* 256 ページ分 */
    uint32_t dw_addr;     /* 組み立て中のダブルワード */
    bool dw_used;
    uint8_t dw[8];
    uint32_t written;
} g4;

#define TRY(x) do { if (!(x)) return "SWD communication error"; } while (0)

static const char *reset_target(bool halt) {
    TRY(target_write32(DHCSR, halt ? 0xa05f0003u : 0xa05f0000u));
    TRY(target_write32(DEMCR, halt ? 1u : 0u)); /* VC_CORERESET */
    TRY(target_write32(AIRCR, 0x05fa0004u));    /* SYSRESETREQ */
    io_delay_us(20000);
    if (!halt) return NULL;
    for (unsigned i = 0; i < 100; i++) {
        uint32_t v;
        if (target_read32(DHCSR, &v) && (v & (1u << 17))) {
            TRY(target_write32(DEMCR, 0));
            return NULL;
        }
        io_delay_us(1000);
    }
    return "could not halt the core";
}

static const char *wait_flash(void) {
    uint32_t sr;
    io_busy(); /* LED とターゲット監視 */
    for (unsigned i = 0; i < 100000; i++) {
        TRY(target_read32(FLASH_SR, &sr));
        if (!(sr & SR_BSY)) {
            if (!(sr & SR_ERRORS)) return NULL;
            target_write32(FLASH_SR, SR_ERRORS);
            return (sr & (1u << 4)) ? "flash is write protected" : "flash programming error";
        }
        io_busy();
    }
    return "flash timeout";
}

const char *g4_begin(void) {
    const char *err;
    uint32_t v, optr, cr;

    memset(&g4, 0, sizeof g4);
    if (!target_attach()) return "no response from target";
    g4.attached = true;
    if ((err = reset_target(true))) return err;

    TRY(target_read32(DBG_IDCODE, &v));
    if ((v & 0xfff) != DEV_ID_G47X) return "unsupported target (STM32G47x/G48x only)";
    /* 停止中にウォッチドッグで再リセットされないようにする */
    TRY(target_read32(DBG_FZR1, &v));
    TRY(target_write32(DBG_FZR1, v | (1u << 11) | (1u << 12)));

    TRY(target_read32(FLASH_OPTR, &optr));
    if ((optr & 0xff) != 0xaa) return "target is read protected (RDP)";
    TRY(target_read32(FLASH_SIZE_REG, &v));
    g4.flash_size = (v & 0xffff) * 1024u;
    if (g4.flash_size < 128u * 1024u || g4.flash_size > 512u * 1024u) return "unexpected flash size";
    g4.dual = optr & OPTR_DBANK;
    g4.page_size = g4.dual ? 2048u : 4096u;
    g4.bank_size = g4.dual ? g4.flash_size / 2u : g4.flash_size;

    TRY(target_read32(FLASH_CR, &cr));
    if (cr & CR_LOCK) {
        TRY(target_write32(FLASH_KEYR, 0x45670123u));
        TRY(target_write32(FLASH_KEYR, 0xcdef89abu));
        TRY(target_read32(FLASH_CR, &cr));
        if (cr & CR_LOCK) return "could not unlock flash";
    }
    g4.unlocked = true;
    TRY(target_write32(FLASH_CR, 0));
    TRY(target_write32(FLASH_SR, SR_ERRORS));
    return NULL;
}

static const char *erase_if_needed(uint32_t addr) {
    uint32_t offset = addr - G4_FLASH_BASE;
    uint32_t index = offset / g4.page_size;
    if (g4.erased[index / 8] & (1u << (index % 8))) return NULL;

    uint32_t page = (offset % g4.bank_size) / g4.page_size;
    uint32_t cr = CR_PER | (page << CR_PNB_POS);
    if (g4.dual && offset >= g4.bank_size) cr |= CR_BKER;
    g4.erasing = true;
    TRY(target_write32(FLASH_CR, cr));
    TRY(target_write32(FLASH_CR, cr | CR_STRT));
    g4.pg = false;
    const char *err = wait_flash();
    if (err) return err;
    g4.erased[index / 8] |= (uint8_t)(1u << (index % 8));
    return NULL;
}

static const char *flush(void) {
    if (!g4.dw_used) return NULL;
    g4.dw_used = false;
    const char *err = erase_if_needed(g4.dw_addr);
    if (err) return err;

    uint32_t lo, hi, rlo, rhi;
    memcpy(&lo, g4.dw, 4);
    memcpy(&hi, g4.dw + 4, 4);
    /* 全部 0xFF は消去状態のままにする (書くと後から追記できなくなる) */
    if (lo == 0xffffffffu && hi == 0xffffffffu) return NULL;

    if (!g4.pg) {
        TRY(target_write32(FLASH_CR, CR_PG));
        g4.pg = true;
    }
    TRY(target_write64(g4.dw_addr, lo, hi));
    if ((err = wait_flash())) return err;
    TRY(target_read64(g4.dw_addr, &rlo, &rhi));
    if (rlo != lo || rhi != hi) return "verify failed";
    return NULL;
}

const char *g4_write(uint32_t addr, const uint8_t *data, uint32_t len) {
    if (addr < G4_FLASH_BASE || len > g4.flash_size ||
        addr - G4_FLASH_BASE > g4.flash_size - len) return "address outside of flash";
    for (uint32_t i = 0; i < len; i++, addr++) {
        uint32_t base = addr & ~7u;
        if (!g4.dw_used || base != g4.dw_addr) {
            const char *err = flush();
            if (err) return err;
            g4.dw_addr = base;
            g4.dw_used = true;
            memset(g4.dw, 0xff, sizeof g4.dw);
        }
        g4.dw[addr & 7u] = data[i];
        g4.written++;
    }
    return NULL;
}

const char *g4_end(bool ok) {
    if (!g4.attached) return NULL;
    const char *err = ok ? flush() : NULL;
    if (g4.unlocked && !target_write32(FLASH_CR, CR_LOCK) && !err) err = "SWD communication error";
    if (ok && !err) err = reset_target(false);
    else if (!g4.erasing) reset_target(false); /* 何も消していなければ元のプログラムを再開 */
    target_detach();
    g4.attached = false;
    return err;
}

const char *g4_flush(void) { return flush(); }

void g4_touched_blocks(uint8_t map[32]) {
    memset(map, 0, 32);
    if (!g4.page_size) return;
    unsigned per_page = g4.page_size / 2048u;
    for (unsigned b = 0; b < 256; b++) {
        unsigned page = b / per_page;
        if (g4.erased[page / 8] & (1u << (page % 8))) map[b / 8] |= (uint8_t)(1u << (b % 8));
    }
}

const char *g4_read(uint32_t addr, uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; i += 8) {
        uint32_t lo, hi;
        if (!(i % 1024u)) io_busy();
        TRY(target_read64(addr + i, &lo, &hi));
        memcpy(data + i, &lo, 4);
        memcpy(data + i + 4, &hi, 4);
    }
    return NULL;
}

uint32_t g4_bytes_written(void) { return g4.written; }
