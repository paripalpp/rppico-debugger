/* CMSIS-DAP コマンド処理 (SWD のみ) */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define DAP_ID_TRANSFER_ABORT 0x07u

void dap_init(void);
bool dap_is_connected(void);
void dap_set_locked(bool locked);  /* true の間は DAP_Connect を失敗させる */
void dap_abort(void);
void dap_target_lost(void);   /* ターゲットが外れた/電源断 */
/* req の 1 パケットを処理して resp に書き、応答長を返す */
uint32_t dap_process(const uint8_t *req, uint32_t req_len, uint8_t *resp, uint32_t resp_cap);
