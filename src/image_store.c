#include "image_store.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include "config.h"
#include "probe_io.h"
#include "stm32g4.h"

/* ターゲットのアドレス順に 2KB ブロック単位で置く。map は保存したブロックのビット列。 */
#define BLOCK   2048u
#define BLOCKS  256u
#define SECTOR  4096u
#define MAGIC   0x31474d49u /* "IMG1" */

typedef struct {
    uint32_t magic, bytes, crc;
    uint8_t map[BLOCKS / 8];
    char name[STORE_NAME_SIZE]; /* CRC の対象外。未設定は 0x00 か 0xFF */
} header_t;
_Static_assert(sizeof(header_t) <= 256, "header must fit in one page");

static uint8_t buf[SECTOR];

static bool used(const uint8_t *map, unsigned i) { return map[i / 8] & (1u << (i % 8)); }

static uint32_t crc32(uint32_t crc, const uint8_t *p, uint32_t n) {
    while (n--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
}

static uint32_t image_crc(const header_t *h) {
    uint32_t crc = crc32(0xffffffffu, (const uint8_t *)&h->bytes, sizeof h->bytes);
    crc = crc32(crc, h->map, sizeof h->map);
    for (unsigned i = 0; i < BLOCKS; i++) {
        if (used(h->map, i)) crc = crc32(crc, io_store_ptr(STORE_DATA_OFFSET + i * BLOCK), BLOCK);
    }
    return ~crc;
}

static bool load_header(header_t *h) {
    memcpy(h, io_store_ptr(STORE_HEADER_OFFSET), sizeof *h);
    return h->magic == MAGIC && h->bytes && h->crc == image_crc(h);
}

static uint32_t cached_size;
static bool cached;

uint32_t store_refresh(void) {
    header_t h;
    cached_size = load_header(&h) ? h.bytes : 0;
    cached = true;
    return cached_size;
}

uint32_t store_size(void) { return cached ? cached_size : store_refresh(); }

static void write_header(const header_t *h) {
    memset(buf, 0xff, 256);
    memcpy(buf, h, sizeof *h);
    io_store_erase(STORE_HEADER_OFFSET, SECTOR);
    io_store_program(STORE_HEADER_OFFSET, buf, 256);
}

const char *store_name(void) {
    if (!store_size()) return "";
    const char *name = (const char *)io_store_ptr(STORE_HEADER_OFFSET + offsetof(header_t, name));
    return (uint8_t)name[0] == 0xff || !memchr(name, 0, STORE_NAME_SIZE) ? "" : name;
}

void store_set_name(const char *name) {
    header_t h;
    if (!load_header(&h) || !strcmp(store_name(), name)) return;
    memset(h.name, 0, sizeof h.name);
    strncpy(h.name, name, sizeof h.name - 1);
    write_header(&h);
}

const char *store_save(void) {
    header_t h = {.magic = MAGIC, .bytes = g4_bytes_written()}, old;
    cached = false;
    g4_touched_blocks(h.map);
    bool valid = load_header(&old);
    bool changed = !valid || old.bytes != h.bytes || memcmp(old.map, h.map, sizeof h.map);

    for (unsigned s = 0; s < BLOCKS * BLOCK / SECTOR; s++) {
        if (!used(h.map, 2 * s) && !used(h.map, 2 * s + 1)) continue;
        memset(buf, 0xff, sizeof buf);
        for (unsigned half = 0; half < 2; half++) {
            unsigned b = 2 * s + half;
            if (!used(h.map, b)) continue;
            const char *err = g4_read(G4_FLASH_BASE + b * BLOCK, buf + half * BLOCK, BLOCK);
            if (err) return err;
        }
        uint32_t off = STORE_DATA_OFFSET + s * SECTOR;
        if (!memcmp(io_store_ptr(off), buf, SECTOR)) continue; /* 同じなら消耗させない */
        /* 途中で電源が切れても壊れた内容を使わないよう、先にヘッダを消す */
        if (valid) {
            io_store_erase(STORE_HEADER_OFFSET, SECTOR);
            valid = false;
        }
        changed = true;
        io_store_erase(off, SECTOR);
        io_store_program(off, buf, SECTOR);
    }
    if (!changed) return NULL;

    h.crc = image_crc(&h);
    write_header(&h);
    return load_header(&old) ? NULL : "could not save to probe flash";
}

const char *store_write_to_target(void) {
    header_t h;
    if (!load_header(&h)) return "no saved image";
    for (unsigned i = 0; i < BLOCKS; i++) {
        if (!used(h.map, i)) continue;
        const char *err = g4_write(G4_FLASH_BASE + i * BLOCK,
                                   io_store_ptr(STORE_DATA_OFFSET + i * BLOCK), BLOCK);
        if (err) return err;
    }
    return NULL;
}
