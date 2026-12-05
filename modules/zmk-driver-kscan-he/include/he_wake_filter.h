/* SPDX-License-Identifier: MIT
 * Decision 242: which input events on the central count as "the right half is in use" (and so keep
 * the left half's scan fast and awake through "hwk", decision 220).
 *
 * 2026-12-01: the left cell lasted about 3 days. Every input event counted - also value 0, sync-only
 * and sensor jitter - and the right half (on USB) never sleeps, so a trackball that reported tiny
 * motion now and then kept the left half at the active scan rate and out of System OFF all night.
 *
 * Counts:
 * - a button press (INPUT_EV_KEY, value != 0);
 * - relative motion (INPUT_EV_REL) once its net distance (|x| + |y|, signed sums per axis) reaches
 *   HE_WAKE_MIN_COUNTS within HE_WAKE_WINDOW_MS (about 0.2 mm on the trackball). A deliberate move
 *   crosses this in its first report or two; jitter that goes back and forth, or creeps 1 count at a
 *   time, never does.
 * Never counts: value 0, other event types (sync, abs, ...).
 * Pure C (no Zephyr), so the host test runs the same code.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifndef HE_WAKE_WINDOW_MS
#define HE_WAKE_WINDOW_MS 250
#endif
#ifndef HE_WAKE_MIN_COUNTS
#define HE_WAKE_MIN_COUNTS 6
#endif

/* Zephyr's input event types (zephyr/dt-bindings/input/input-event-codes.h). */
#define HE_WAKE_EV_KEY 0x01
#define HE_WAKE_EV_REL 0x02

struct he_wake_motion {
    uint32_t window_start;
    int32_t net[2]; /* net motion per axis (REL_X, REL_Y; other codes go with X) in this window */
    bool open;
};

static inline bool he_wake_input_counts(struct he_wake_motion *m, uint8_t type, uint16_t code, int32_t value,
                                        uint32_t now) {
    if (value == 0) return false;
    if (type == HE_WAKE_EV_KEY) return true;
    if (type != HE_WAKE_EV_REL) return false;
    if (!m->open || (uint32_t)(now - m->window_start) > HE_WAKE_WINDOW_MS) {
        m->open = true;
        m->window_start = now;
        m->net[0] = m->net[1] = 0;
    }
    int32_t *n = &m->net[code == 1 ? 1 : 0];
    if (value > 1000) value = 1000;
    if (value < -1000) value = -1000;
    *n += value;
    uint32_t dist = (uint32_t)(m->net[0] < 0 ? -m->net[0] : m->net[0]) +
                    (uint32_t)(m->net[1] < 0 ? -m->net[1] : m->net[1]);
    if (dist < HE_WAKE_MIN_COUNTS) return false;
    m->open = false; /* the next window starts with the next event */
    return true;
}
