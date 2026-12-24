#include "vfat.h"

#include <string.h>

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static void boot_sector(uint8_t *b) {
    static const uint8_t head[] = {0xeb, 0x3c, 0x90, 'M', 'S', 'D', 'O', 'S', '5', '.', '0'};
    memcpy(b, head, sizeof head);
    put16(b + 11, VFAT_SECTOR);
    b[13] = VFAT_SPC;
    put16(b + 14, 1);                       /* 予約セクタ */
    b[16] = 2;                              /* FAT の数 */
    put16(b + 17, VFAT_ROOT_SECTORS * 16);  /* ルートのエントリ数 */
    put16(b + 19, VFAT_SECTORS);
    b[21] = 0xf8;
    put16(b + 22, VFAT_FAT_SECTORS);
    put16(b + 24, 1);
    put16(b + 26, 1);
    b[36] = 0x80;
    b[38] = 0x29;
    put16(b + 39, 0x2040);
    memcpy(b + 43, "RP2040PROBEFAT12   ", 19);
    b[510] = 0x55;
    b[511] = 0xaa;
}

void vfat_read(uint32_t lba, uint8_t *buf, const char *status) {
    memset(buf, 0, VFAT_SECTOR);
    size_t len = strlen(status);
    if (len > VFAT_SECTOR) len = VFAT_SECTOR;

    if (lba == 0) {
        boot_sector(buf);
    } else if (lba == 1 || lba == 1 + VFAT_FAT_SECTORS) {
        static const uint8_t fat[] = {0xf8, 0xff, 0xff, 0xff, 0x0f}; /* cluster 2 = 終端 */
        memcpy(buf, fat, sizeof fat);
    } else if (lba == VFAT_ROOT_LBA) {
        memcpy(buf, "RP2040PROBE", 11);
        buf[11] = 0x08;                     /* ボリュームラベル */
        uint8_t *e = buf + 32;
        memcpy(e, "STATUS  TXT", 11);
        e[11] = 0x01;                       /* 読み取り専用 */
        put16(e + 24, 0x5999);              /* 日付 */
        put16(e + 26, 2);                   /* 先頭クラスタ */
        put16(e + 28, (uint32_t)len);
    } else if (lba == VFAT_DATA_LBA) {
        memcpy(buf, status, len);
    }
}
