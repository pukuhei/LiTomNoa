/* SPDX-License-Identifier: MIT
 * Debug only (CONFIG_LITOMNOA_HE_TRACE, USB log build). 2026-11-24, user: "after about 30 s without
 * touching the left half, a sudden Cmd+C loses Cmd". Times every step of a key on its way:
 *   T C  key became a candidate in the scan (idle=1: found by an idle-rate frame)
 *   T K  key press/release decided by the scan (since = when it became a candidate)
 *   T E  scan frame rejected (ADC busy, ...)
 *   T L  position event of this half (lag = now - event timestamp, i.e. work queue delay)
 *   T P  position event from the other half (gap = since the previous one; MISSING = its press or
 *        release never came)
 *   T A  activity state of this half (0 active, 1 idle, 2 sleep)
 *   T W  wake message (hwk) sent / received
 *   T I  trackball (input) moves again after a pause
 *   T B  battery event (this half / the other half)
 */
#include <zephyr/kernel.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/layer_state_changed.h>

#include "litomnoa_he_depth.h"

LOG_MODULE_REGISTER(he_trace, LOG_LEVEL_INF);

void litomnoa_he_trace_key(char what, uint8_t key, bool pressed, uint8_t distance, int64_t since, bool idle) {
    int64_t now = k_uptime_get();
    if (what == 'C')
        LOG_INF("T C k=%u d=%u idle=%d t=%lld", key, distance, idle, now);
    else if (what == 'K')
        LOG_INF("T K k=%u %s d=%u since=%lld t=%lld", key, pressed ? "down" : "up", distance,
                now - since, now);
    else
        LOG_INF("T E err=%d t=%lld", (int)(int8_t)key, now);
}

void litomnoa_he_trace_wake(bool sent) { LOG_INF("T W %s t=%lld", sent ? "sent" : "got", k_uptime_get()); }

static uint8_t peer[8];
static int64_t last_peer, last_input;

static int on_event(const zmk_event_t *eh) {
    int64_t now = k_uptime_get();
    const struct zmk_position_state_changed *p = as_zmk_position_state_changed(eh);
    if (p) {
        if (p->source == ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL) {
            LOG_INF("T L pos=%u %s lag=%lld t=%lld", p->position, p->state ? "down" : "up",
                    now - p->timestamp, now);
        } else if (p->position < 64) {
            bool was = peer[p->position / 8] & BIT(p->position % 8);
            WRITE_BIT(peer[p->position / 8], p->position % 8, p->state);
            LOG_INF("T P pos=%u %s gap=%lld input_ago=%lld t=%lld%s", p->position, p->state ? "down" : "up",
                    last_peer ? now - last_peer : -1, last_input ? now - last_input : -1, now,
                    was == p->state ? " MISSING" : "");
            last_peer = now;
        }
        return ZMK_EV_EVENT_BUBBLE;
    }
    const struct zmk_activity_state_changed *a = as_zmk_activity_state_changed(eh);
    if (a) {
        LOG_INF("T A %d t=%lld", a->state, now);
        return ZMK_EV_EVENT_BUBBLE;
    }
    const struct zmk_battery_state_changed *b = as_zmk_battery_state_changed(eh);
    if (b) {
        LOG_INF("T B self=%u t=%lld", b->state_of_charge, now);
        return ZMK_EV_EVENT_BUBBLE;
    }
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL) || !IS_ENABLED(CONFIG_ZMK_SPLIT)
    const struct zmk_layer_state_changed *l = as_zmk_layer_state_changed(eh);
    if (l) LOG_INF("T Y layer=%u %d t=%lld", l->layer, l->state, now);
#endif
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(he_trace, on_event);
ZMK_SUBSCRIPTION(he_trace, zmk_position_state_changed);
ZMK_SUBSCRIPTION(he_trace, zmk_activity_state_changed);
ZMK_SUBSCRIPTION(he_trace, zmk_battery_state_changed);
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL) || !IS_ENABLED(CONFIG_ZMK_SPLIT)
ZMK_SUBSCRIPTION(he_trace, zmk_layer_state_changed);
#endif

static void on_input(struct input_event *evt, void *user_data) {
    ARG_UNUSED(evt);
    ARG_UNUSED(user_data);
    int64_t now = k_uptime_get();
    if (now - last_input > 500) LOG_INF("T I after=%lld t=%lld", last_input ? now - last_input : -1, now);
    last_input = now;
}
INPUT_CALLBACK_DEFINE(NULL, on_input, NULL);
