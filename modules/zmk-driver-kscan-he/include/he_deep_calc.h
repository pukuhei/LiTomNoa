/* SPDX-License-Identifier: MIT
 * Decision 246: the deep press of a measured key is judged on its own "deep scale", on which the key's
 * normal bottom (the deepest of the owner's normal keystrokes, measured on the settings page) reads 220.
 * Pressing harder than a normal keystroke goes past 220 toward 255, so the shared deep point (230 by default)
 * sits just beyond the normal bottom of every measured key.
 *
 *   deep position = (rest - mv) * 220 / (rest - normal)      (0 .. 255, clamped)
 *
 * Only the deep press uses this scale. The press / release points and the depth meter stay on the
 * calibrated scale (rest 0 .. bottom 255), so their real depth does not change. The scale is computed from
 * the rest in use, so it follows an Initialize (decision 237). A key that was never measured (normal = 0)
 * keeps the calibrated scale (the deep point 230 works as before).
 * Pure arithmetic, shared by the firmware (kscan_adc_mux.c, he_rest.c) and the host test.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define HE_DEEP_NORMAL_POS 220   /* where the normal bottom sits on the deep scale */
#define HE_DEEP_MIN_SPAN_MV 201  /* rest - normal at least this (same rule as rest - bottom) */
#define HE_DEEP_LOW_MV 100       /* a normal bottom below this is a stuck/unreadable input */
#define HE_DEEP_PEAKS_MAX 22     /* keystrokes kept while measuring one key */
#define HE_DEEP_REACH_POS 235    /* a hard press should reach at least the deep point + 5 here */

/* Position of mv on the deep scale of a key whose normal bottom is `normal` mV; -1 = not measured. */
static inline int he_deep_pos(uint16_t mv, uint16_t rest, uint16_t normal) {
    if (normal == 0 || normal < HE_DEEP_LOW_MV || rest < normal + HE_DEEP_MIN_SPAN_MV) return -1;
    if (mv >= rest) return 0;
    uint32_t p = (uint32_t)(rest - mv) * HE_DEEP_NORMAL_POS / (rest - normal);
    return p > 255 ? 255 : (int)p;
}

/* Voltage at which a measured key reaches deep position `pos` (the deep line in mV, for the page / tests). */
static inline int32_t he_deep_line_mv(uint16_t rest, uint16_t normal, uint8_t pos) {
    return (int32_t)rest - (int32_t)((uint32_t)(rest - normal) * pos / HE_DEEP_NORMAL_POS);
}

/* Is a key past the deep point? `distance` is its calibrated position, `press` the press point. Measured
 * keys use the deep scale; others the calibrated scale as before. Both need press + 10 on the calibrated
 * scale (the deep point never comes before the key is pressed). */
static inline bool he_deep_reached(uint16_t filtered_mv, uint8_t distance, uint16_t rest, uint16_t normal,
                                   uint8_t deep_th, uint8_t press) {
    uint16_t min_cal = (uint16_t)press + 10;
    if (distance < (min_cal > 255 ? 255 : min_cal)) return false;
    int p = he_deep_pos(filtered_mv, rest, normal);
    return p >= 0 ? p >= deep_th : distance >= deep_th;
}

/* The normal bottom from the peaks (lowest mV of each keystroke) of normal typing: the deepest one, so
 * that none of the measured normal keystrokes would have reached the deep point. 0 when there are none. */
static inline uint16_t he_deep_normal_from_peaks(const uint16_t *peaks, uint8_t n) {
    uint16_t m = 0;
    for (uint8_t i = 0; i < n; i++)
        if (peaks[i] && (m == 0 || peaks[i] < m)) m = peaks[i];
    return m;
}

/* The hard press from the peaks of deliberate deep presses: the shallowest one (the weakest deliberate
 * press must still reach the deep point). 0 when there are none. */
static inline uint16_t he_deep_hard_from_peaks(const uint16_t *peaks, uint8_t n) {
    uint16_t m = 0;
    for (uint8_t i = 0; i < n; i++)
        if (peaks[i] > m) m = peaks[i];
    return m;
}

/* A normal bottom the driver accepts for this rest. */
static inline bool he_deep_normal_valid(uint16_t normal, uint16_t rest) {
    return normal >= HE_DEEP_LOW_MV && rest >= normal + HE_DEEP_MIN_SPAN_MV;
}
