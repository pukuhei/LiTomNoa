/* Copyright (c) 2026 gohanda11. LiTomNoa adaptations 2026.
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
struct he_key_state {
    uint16_t filtered_mv;
    uint8_t distance;
    bool initialized, pressed, candidate;
    int64_t candidate_since;
};
/* SC4823 voltage FALLS on press. Endpoints are measured per key, fixed in
 * firmware; never auto-zero a held wake key and never use rapid trigger. */
static inline uint8_t he_distance(uint16_t mv, uint16_t rest, uint16_t bottom) {
    if (rest <= bottom || mv >= rest) return 0;
    if (mv <= bottom) return 255;
    return (uint32_t)(rest - mv) * 255 / (rest - bottom);
}
static inline bool he_update(struct he_key_state *s, uint16_t mv, uint16_t rest,
                             uint16_t bottom, uint8_t press, uint8_t release,
                             uint16_t debounce_ms, int64_t now) {
    /* HEball EMA architecture; 1/2 rather than 1/4 at our lower 125 Hz rate. */
    s->filtered_mv = s->initialized ? ((uint32_t)s->filtered_mv + mv) / 2 : mv;
    s->initialized = true;
    s->distance = he_distance(s->filtered_mv, rest, bottom);
    bool want = s->pressed ? s->distance > release : s->distance >= press;
    if (want != s->candidate) {
        s->candidate = want;
        s->candidate_since = now;
    }
    if (want != s->pressed && now - s->candidate_since >= debounce_ms) {
        s->pressed = want;
        return true;
    }
    return false;
}
