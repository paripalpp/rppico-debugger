#include "target_sense.h"

#include "config.h"

bool target_sense_update(target_sense_t *s, bool gnd_present, uint32_t vtref_mv, uint32_t now_ms) {
    /* 駆動中は閾値を少し広げて、境界でのばたつきを防ぐ */
    uint32_t margin = s->ready ? VTREF_HYSTERESIS_MV : 0;
    bool good = (gnd_present || !GNDDET_REQUIRED) && vtref_mv >= VTREF_MIN_MV - margin
                            && vtref_mv <= VTREF_MAX_MV + margin;
    if (!good) {                 /* 異常は即座に反映 */
        s->ready = s->settling = false;
    } else if (!s->ready) {      /* 復帰は一定時間安定してから */
        if (!s->settling) {
            s->settling = true;
            s->since_ms = now_ms;
        } else if (now_ms - s->since_ms >= TARGET_SETTLE_MS) {
            s->ready = true;
            s->settling = false;
        }
    }
    return s->ready;
}
