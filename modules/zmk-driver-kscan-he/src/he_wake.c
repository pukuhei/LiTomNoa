/* SPDX-License-Identifier: MIT
 * Decision 220: keep the left half awake while the right half is in use.
 *
 * After 5 s without a key, a half scans its keys only every idle period (25 ms) to save the
 * battery, so its first key comes late. When only the right half (the central) was in use
 * - typing there, turning its knob, moving the trackball - the left half is idle, and a
 * shortcut like Cmd+C right after selecting text arrives with Cmd late (user, 2026-11-22).
 *
 * - Central: a local key press, a sensor (knob) event or any input event (trackball) keeps
 *   the local scan fast and, at most once per WAKE_RESEND_MS, raises "hwk" with a time to live.
 * - Peripheral: on "hwk" from the central, keeps its scan at the active rate for that long and
 *   scans at once if it was idle.
 * Cost: while only the right half is used, the left half scans at the active rate, and one
 * small relay message per second goes over the split link.
 */
#include <zephyr/kernel.h>
#include <zephyr/input/input.h>
#include <zephyr/logging/log.h>
#include <zmk/event_manager.h>
#include <zmk/workqueue.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/sensor_event.h>

#include "litomnoa_he_depth.h"
#include "he_wake_filter.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define WAKE_TTL_MS 5000    /* the other half stays fast this long after the last activity here */
#define WAKE_RESEND_MS 1000 /* at most one relay message per second */

struct zmk_he_wake {
    uint8_t source;
    uint16_t ttl_ms;
};
ZMK_EVENT_DECLARE(zmk_he_wake);
ZMK_EVENT_IMPL(zmk_he_wake);

ZMK_RELAY_EVENT_HANDLE(zmk_he_wake, hwk, source);
ZMK_RELAY_EVENT_CENTRAL_TO_PERIPHERAL(zmk_he_wake, hwk, source);

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zmk/split/central.h>

static uint32_t last_sent;
static bool sent_once;

static void send_wake(struct k_work *work) {
    ARG_UNUSED(work);
    if (IS_ENABLED(CONFIG_LITOMNOA_HE_TRACE)) litomnoa_he_trace_wake(true);
    raise_zmk_he_wake((struct zmk_he_wake){.source = ZMK_RELAY_EVENT_SOURCE_SELF, .ttl_ms = WAKE_TTL_MS});
}
static K_WORK_DEFINE(wake_work, send_wake);

static void note_activity(void) {
    litomnoa_he_keep_fast_at_least(WAKE_TTL_MS);
    uint32_t now = k_uptime_get_32();
    if (sent_once && (int32_t)(now - last_sent) < WAKE_RESEND_MS) return;
    sent_once = true;
    last_sent = now;
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &wake_work);
}

static int on_activity(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *p = as_zmk_position_state_changed(eh);
    if (p) {
        /* Keys of the peripheral itself already keep it awake. */
        if (p->state && p->source == ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL) note_activity();
        return ZMK_EV_EVENT_BUBBLE;
    }
    if (as_zmk_sensor_event(eh)) note_activity();
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(he_wake_central, on_activity);
ZMK_SUBSCRIPTION(he_wake_central, zmk_position_state_changed);
ZMK_SUBSCRIPTION(he_wake_central, zmk_sensor_event);

/* Trackball (and any other pointer): runs on the input thread, so only the cheap part here.
 * Decision 242: only real use counts (a button press, or motion adding up to about 0.2 mm within
 * 250 ms; he_wake_filter.h). Before, every event did - also value 0 and lone jitter counts - and
 * with the right half on USB (never asleep) that kept the left half fast and awake all night. */
static struct he_wake_motion motion;
static void on_input(struct input_event *evt, void *user_data) {
    ARG_UNUSED(user_data);
    if (he_wake_input_counts(&motion, evt->type, evt->code, evt->value, k_uptime_get_32())) note_activity();
}
BUILD_ASSERT(HE_WAKE_EV_KEY == INPUT_EV_KEY && HE_WAKE_EV_REL == INPUT_EV_REL && INPUT_REL_Y == 1);
INPUT_CALLBACK_DEFINE(NULL, on_input, NULL);

#else /* peripheral */

/* 2026-11-24 (user): after a long stretch on the trackball alone, Cmd+C on the left did nothing.
 * ZMK counts only this half's own keys and knob as activity, so after IDLE_SLEEP_TIMEOUT (20 min)
 * of right-only use the left half powered off; its first key then only woke it (reboot and
 * reconnect, 1-2 s) and was lost. While "hwk" keeps coming, tell ZMK's activity timer that this
 * half is in use - but only shortly before it would sleep, because that also turns the OLED on
 * for the idle timeout (5 s): about once per sleep timeout instead of every second. */
#if IS_ENABLED(CONFIG_ZMK_SLEEP)
#include <zmk/activity.h>

#define SLEEP_MARGIN_MS 120000 /* poke this long before the sleep timeout */

extern const struct zmk_listener zmk_listener_activity; /* zmk/app/src/activity.c */
static uint32_t last_use; /* this half's own keys/knob, or the last poke */

static void poke_activity(struct k_work *work) {
    ARG_UNUSED(work);
    zmk_listener_activity.callback(NULL); /* activity_event_listener ignores the event */
}
static K_WORK_DEFINE(poke_work, poke_activity);

static void keep_awake(void) {
    uint32_t sleep_ms = zmk_activity_get_sleep_ms();
    if (sleep_ms == 0) return;
    uint32_t lead = sleep_ms > 2 * SLEEP_MARGIN_MS ? sleep_ms - SLEEP_MARGIN_MS : sleep_ms / 2;
    uint32_t now = k_uptime_get_32();
    if ((uint32_t)(now - last_use) < lead) return;
    last_use = now;
    k_work_submit(&poke_work);
}

static int on_local_use(const zmk_event_t *eh) {
    last_use = k_uptime_get_32();
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(he_wake_local_use, on_local_use);
ZMK_SUBSCRIPTION(he_wake_local_use, zmk_position_state_changed);
ZMK_SUBSCRIPTION(he_wake_local_use, zmk_sensor_event);
#else
static inline void keep_awake(void) {}
#endif

static int on_wake(const zmk_event_t *eh) {
    const struct zmk_he_wake *w = as_zmk_he_wake(eh);
    if (!w || w->source == ZMK_RELAY_EVENT_SOURCE_SELF) return ZMK_EV_EVENT_BUBBLE;
    if (IS_ENABLED(CONFIG_LITOMNOA_HE_TRACE)) litomnoa_he_trace_wake(false);
    litomnoa_he_keep_peer_rate_at_least(w->ttl_ms); /* decision 245: 16 ms, not 8 ms */
    keep_awake();
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(he_wake_peripheral, on_wake);
ZMK_SUBSCRIPTION(he_wake_peripheral, zmk_he_wake);

#endif
