/* プローブ自身がターゲットのメモリを読み書きするための SWD ホスト処理 (MEM-AP #0) */
#pragma once
#include <stdbool.h>
#include <stdint.h>

bool target_attach(void);       /* ラインリセット、DP 電源投入、AP 設定 */
void target_detach(void);
bool target_write32(uint32_t addr, uint32_t value);
bool target_write64(uint32_t addr, uint32_t lo, uint32_t hi);
bool target_read32(uint32_t addr, uint32_t *value);
bool target_read64(uint32_t addr, uint32_t *lo, uint32_t *hi);
