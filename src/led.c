#include "led.h"

#include "config.h"

void led_activity(led_t *l, uint32_t now_ms) {
    if (now_ms - l->window_ms >= LED_WINDOW_MS) {
        l->window_ms = now_ms;
        l->count = 0;
    }
    /* OpenOCD 等は待機中も少量のポーリングをするので、まとまった量だけを通信中とする */
    if (++l->count >= LED_BUSY_PACKETS) {
        l->count = LED_BUSY_PACKETS;
        l->busy = true;
        l->busy_ms = now_ms;
    }
}

void led_result(led_t *l, uint32_t now_ms, bool ok) {
    l->result = ok ? 1 : 2;
    l->result_ms = now_ms;
}

bool led_state(led_t *l, uint32_t now_ms, bool gnd_warning, bool connected) {
    if (l->result && now_ms - l->result_ms >= LED_RESULT_MS) l->result = 0;
    if (l->result == 1) return true;                      /* 成功: 点灯 */
    if (l->result == 2) return (now_ms % 100u) < 50u;     /* 失敗: 10Hz */
    if (l->busy && now_ms - l->busy_ms >= LED_HOLD_MS) l->busy = false;
    if (l->busy) return (now_ms % 200u) < 100u;          /* 5Hz */
    if (gnd_warning) {                                    /* 1 秒ごとに 2 回 */
        uint32_t t = now_ms % 1000u;
        return t < 100u || (t >= 200u && t < 300u);
    }
    return connected;
}
