/* STM32G47x/G48x の内蔵フラッシュ書き込み。オプションバイトには触らない。
 * 戻り値は NULL が成功、それ以外はエラー内容。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define G4_FLASH_BASE 0x08000000u

const char *g4_begin(void);  /* リセットして停止し、品種と保護を確認してアンロック */
/* data の範囲を書き込む。ページは初めて触れるときに消去する。 */
const char *g4_write(uint32_t addr, const uint8_t *data, uint32_t len);
/* 成功時は残りを書いてリセット実行。消去を始めた後の失敗ではコアを停止したままにする。 */
const char *g4_end(bool ok);
uint32_t g4_bytes_written(void);
const char *g4_flush(void);                       /* 書き残しをすべて書く */
void g4_touched_blocks(uint8_t map[32]);          /* 消去したページを 2KB 単位で */
const char *g4_read(uint32_t addr, uint8_t *data, uint32_t len); /* 8 バイト単位 */
