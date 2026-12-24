#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { NOTICE_NONE, NOTICE_NOT_READY, NOTICE_NO_GNDDET } notice_t;
void uart_bridge_init(void);
void uart_bridge_task(void);
void uart_bridge_set_enabled(bool on);  /* false の間は TX/RX を Hi-Z */
/* 状態が変わるか端末が開かれたときに、シリアルへ 1 行表示する */
void uart_bridge_set_notice(notice_t n, uint32_t vtref_mv, bool gnd_present);
