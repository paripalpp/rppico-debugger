/* 基板 LED の表示パターン。優先順: 通信中 > GND detect 警告 > 接続状態 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t window_ms;   /* 転送数を数え始めた時刻 */
    uint32_t count;
    uint32_t busy_ms;     /* 最後に「通信中」と判定した時刻 */
    bool busy;
} led_t;

/* SWD 転送を含む DAP パケットを 1 個受けるたびに呼ぶ */
void led_activity(led_t *l, uint32_t now_ms);
/* 今 LED を点けるべきか */
bool led_state(led_t *l, uint32_t now_ms, bool gnd_warning, bool connected);
