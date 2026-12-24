/* SW-DP パケット層 (ADIv5) */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* request: bit0=APnDP bit1=RnW bit2=A2 bit3=A3 */
#define SWD_REQ_APNDP  0x01u
#define SWD_REQ_RNW    0x02u
#define SWD_DP_RDBUFF  0x0eu  /* DP read 0xC */

#define SWD_ACK_OK     0x01u
#define SWD_ACK_WAIT   0x02u
#define SWD_ACK_FAULT  0x04u
#define SWD_ERROR      0x08u  /* パリティ不一致 */

typedef struct {
    uint8_t turnaround;   /* 1..4 */
    bool data_phase;      /* WAIT/FAULT でもデータフェーズを出す */
    uint8_t idle_cycles;
} swd_config_t;

uint8_t swd_transfer(const swd_config_t *cfg, uint8_t request, uint32_t *data);
