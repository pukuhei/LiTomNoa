/* SPDX-License-Identifier: MIT
 * Decision 237: "Initialize" re-measures each key's released voltage (its rest, position 0).
 * Pure arithmetic, shared by the firmware (src/he_rest.c) and the host test.
 *
 * SC4823 voltage FALLS on press (he_key_state.h). The thresholds are positions on the scale
 * rest (0) .. bottom (255), so they follow the rest: press point = rest - press * (rest - bottom) / 255.
 * The new rest is put a margin BELOW the released voltage (mean - margin, and never above the
 * lowest sample). The released voltage then sits above the rest, so a released key reads 0
 * and stays clear of the release and press points even with ADC noise.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "he_key_state.h"

/* Status of one key after Initialize (sent to the page as one byte per key). */
enum he_rest_status {
    HE_REST_OK = 0,           /* updated */
    HE_REST_MOVED = 1,        /* the voltage moved more than the noise limit while sampling (touched) */
    HE_REST_PRESSED = 2,      /* far below the rest in use: probably held down; not updated */
    HE_REST_UNREADABLE = 3,   /* too few samples, or stuck at a rail (no sensor / open input) */
    HE_REST_RANGE = 4,        /* the new rest would leave less than 201 mV above the bottom */
};

/* Samples of one key collected while the hands are off. */
struct he_rest_acc {
    uint32_t sum;
    uint16_t min, max, count;
};

struct he_rest_limits {
    uint16_t margin_mv;     /* new rest = mean - margin (CONFIG_LITOMNOA_HE_REST_MARGIN_MV) */
    uint16_t noise_max_mv;  /* max - min above this = the key moved */
    uint8_t max_drop;       /* mean deeper than this position on the scale in use = held down */
    uint16_t min_count;     /* fewer good samples = unreadable */
};

#define HE_REST_RAIL_LOW_MV 100
#define HE_REST_RAIL_HIGH_MV 3290
#define HE_REST_MIN_SPAN_MV 201 /* same rule as the devicetree check and the calibration tool */
#define HE_REST_MAX_MV 3300

static inline void he_rest_acc_add(struct he_rest_acc *a, uint16_t mv) {
    if (a->count == 0) {
        a->min = a->max = mv;
    } else {
        if (mv < a->min) a->min = mv;
        if (mv > a->max) a->max = mv;
    }
    a->sum += mv;
    a->count++;
}

/* Decide one key. *mean = the averaged released voltage (0 when nothing was read), *rest = the
 * rest to use from now on (unchanged unless HE_REST_OK). `cur_rest` is the rest in use before. */
static inline uint8_t he_rest_compute(const struct he_rest_acc *a, uint16_t cur_rest, uint16_t bottom,
                                      const struct he_rest_limits *lim, uint16_t *mean, uint16_t *rest) {
    *rest = cur_rest;
    *mean = 0;
    if (a->count == 0 || a->count < lim->min_count) return HE_REST_UNREADABLE;
    uint16_t m = (uint16_t)((a->sum + a->count / 2) / a->count);
    *mean = m;
    if (a->min < HE_REST_RAIL_LOW_MV || a->max > HE_REST_RAIL_HIGH_MV) return HE_REST_UNREADABLE;
    if (a->max - a->min > lim->noise_max_mv) return HE_REST_MOVED;
    /* Position of the mean on the scale in use. A rest that moved up always passes (it reads 0). */
    if (he_distance(m, cur_rest, bottom) > lim->max_drop) return HE_REST_PRESSED;
    int32_t r = (int32_t)m - lim->margin_mv;
    if (r > a->min) r = a->min;
    if (r < (int32_t)bottom + HE_REST_MIN_SPAN_MV || r > HE_REST_MAX_MV) return HE_REST_RANGE;
    *rest = (uint16_t)r;
    return HE_REST_OK;
}

/* A rest the driver accepts for this bottom (same rule as the devicetree check at boot). */
static inline bool he_rest_valid(uint16_t rest, uint16_t bottom) {
    return rest <= HE_REST_MAX_MV && rest >= bottom + HE_REST_MIN_SPAN_MV;
}

/* Fingerprint of the built-in calibration. A saved rest is used only while the firmware carries the
 * same devicetree calibration; a firmware with a new calibration starts from its own values. */
static inline uint32_t he_rest_hash(const uint16_t *rest, const uint16_t *bottom, uint8_t n) {
    uint32_t h = 2166136261u;
    for (uint8_t k = 0; k < n; k++) {
        uint16_t v[2] = {rest[k], bottom[k]};
        for (uint8_t j = 0; j < 2; j++) {
            h = (h ^ (v[j] & 0xff)) * 16777619u;
            h = (h ^ (v[j] >> 8)) * 16777619u;
        }
    }
    return h ^ n;
}
