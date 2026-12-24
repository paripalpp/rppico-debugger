/* GND detect と VTref から、ターゲットを駆動してよいかを判定する */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool ready;
    bool settling;
    uint32_t since_ms;
} target_sense_t;

bool target_sense_update(target_sense_t *s, bool gnd_present, uint32_t vtref_mv, uint32_t now_ms);
