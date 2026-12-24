/* TinyUSB MSC と仮想ドライブの接続。書き込みはコールバック内で同期的に行う
 * (その経路では tud_task を呼ばないので再入しない)。 */
#include "usb_msc.h"

#include <string.h>

#include "flasher.h"
#include "pico/stdlib.h"
#include "tusb.h"
#include "vfat.h"

#define EJECT_MS 3000u /* Linux のメディア監視は約 2 秒間隔 */

static bool ejected;
static uint32_t eject_ms;

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

void usb_msc_task(void) {
    flasher_task(now_ms());
    if (flasher_take_remount(now_ms())) {
        ejected = true;
        eject_ms = now_ms();
    }
    if (ejected && now_ms() - eject_ms >= EJECT_MS) ejected = false;
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor[8], uint8_t product[16], uint8_t rev[4]) {
    (void)lun;
    memcpy(vendor, "DIY     ", 8);
    memcpy(product, "RP2040 Probe    ", 16);
    memcpy(rev, "1.0 ", 4);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun) {
    if (!ejected) return true;
    tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3a, 0x00); /* medium not present */
    return false;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size) {
    (void)lun;
    *block_count = VFAT_SECTORS;
    *block_size = VFAT_SECTOR;
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer,
                          uint32_t bufsize) {
    (void)lun;
    if (offset || bufsize % VFAT_SECTOR) return -1;
    for (uint32_t i = 0; i < bufsize / VFAT_SECTOR; i++) {
        vfat_read(lba + i, (uint8_t *)buffer + i * VFAT_SECTOR, flasher_status());
    }
    return (int32_t)bufsize;
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer,
                           uint32_t bufsize) {
    (void)lun;
    if (offset || bufsize % VFAT_SECTOR) return -1;
    for (uint32_t i = 0; i < bufsize / VFAT_SECTOR; i++) {
        flasher_sector(lba + i, buffer + i * VFAT_SECTOR, now_ms());
    }
    return (int32_t)bufsize;
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const cmd[16], void *buffer, uint16_t bufsize) {
    (void)buffer; (void)bufsize;
    if (cmd[0] == SCSI_CMD_PREVENT_ALLOW_MEDIUM_REMOVAL) return 0;
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
    return -1;
}
