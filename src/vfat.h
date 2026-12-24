/* 8MB の仮想 FAT12 ドライブ。置いてあるのは STATUS.TXT だけ。 */
#pragma once
#include <stdint.h>

#define VFAT_SECTOR       512u
#define VFAT_SECTORS      16384u
#define VFAT_SPC          8u      /* セクタ/クラスタ */
#define VFAT_FAT_SECTORS  7u
#define VFAT_ROOT_LBA     (1u + 2u * VFAT_FAT_SECTORS)
#define VFAT_ROOT_SECTORS 4u
#define VFAT_DATA_LBA     (VFAT_ROOT_LBA + VFAT_ROOT_SECTORS)

void vfat_read(uint32_t lba, uint8_t *buf, const char *status);
