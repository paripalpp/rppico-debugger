/* ハードウェア依存部。ホストテストではモックに差し替える。 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

void io_write_bits(uint32_t data, unsigned n);  /* n = 1..32, LSB ファースト */
uint32_t io_read_bits(unsigned n);              /* n = 1..32, SWDIO は Hi-Z */
void io_set_clock(uint32_t hz);
bool io_connect(void);                          /* ターゲット未検出なら false */
void io_disconnect(void);
/* DAP_SWJ_Pins: bit0=SWCLK bit1=SWDIO bit7=nRESET */
uint8_t io_swj_pins(uint8_t value, uint8_t select, uint32_t wait_us);
void io_delay_us(uint32_t us);
void io_idle(void);                             /* 長い処理中に USB/UART を回す */
void io_led(uint8_t type, bool on);             /* 0=connect 1=running */
const char *io_serial(void);
void io_busy(void);                             /* 自前の書き込み中: LED と監視を更新 */
void io_result(bool ok);                        /* 書き込み結果を LED で示す */
bool io_button(void);                           /* 押されている間 true */
/* プローブ自身のフラッシュ (イメージ保存用)。offset はフラッシュ先頭から。 */
const uint8_t *io_store_ptr(uint32_t offset);
void io_store_erase(uint32_t offset, uint32_t len);                  /* 4096 単位 */
void io_store_program(uint32_t offset, const uint8_t *data, uint32_t len); /* 256 単位 */
void io_activity(void);                         /* SWD 転送のパケットを受けた */
