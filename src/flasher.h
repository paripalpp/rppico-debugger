/* ドライブに書かれたセクタ列から .hex / .bin を見つけてターゲットへ書き込む */
#pragma once
#include <stdbool.h>
#include <stdint.h>

void flasher_sector(uint32_t lba, const uint8_t *data, uint32_t now_ms);
void flasher_task(uint32_t now_ms);    /* タイムアウト処理 */
const char *flasher_status(void);      /* STATUS.TXT の中身 */
/* 書き込みが終わって、ドライブを読み直させるべきとき 1 回だけ true */
bool flasher_take_remount(uint32_t now_ms);
