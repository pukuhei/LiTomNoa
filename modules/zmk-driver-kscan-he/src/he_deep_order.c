/* SPDX-License-Identifier: MIT
 * Decision 229: typing order across the halves for deep-press keys (central only).
 *
 * A deep-press key is not sent when it goes down: the half waits to see a light press or a deep one
 * (decision 218). Inside one half, another key press decides it as a light press first (decision 223).
 * Keys of the other half reach the central as position events and went straight to the keymap, so a fast
 * roll such as O (right, deep-press key) then E (left) came out E, O ("moe" -> "めお", user 2026-11-23).
 *
 * Here, before the keymap: when a key press from the other half arrives while a deep-press key of this half
 * is undecided, the deep-press key is sent as a light press (through the kscan callback, which queues it on
 * the system work queue), the arriving event is captured, and a work item queued after it releases the
 * captured events in order. Events from the other half that arrive while some are held are held too, so a
 * press and its release keep their order. This listener runs before the keymap and hold-tap (module
 * subscriptions are linked first; checked in zephyr_final.map).
 *
 * Decision 232: the same for every key. A key of the other half reaches the central later than a key of this
 * half (the split link, about 0-8 ms), so Shift (left) pressed just before Enter (right) came out Enter,
 * Shift (user 2026-11-24). A press of this half is held for CROSS_WAIT_MS before it goes on. A key of the
 * other half that arrives meanwhile was pressed about CROSS_WAIT_MS before it arrived: local events older
 * than that go first, the newer ones after it. Once a local event is held, the next local events queue behind
 * it so their order stays; a local release with nothing held goes on at once.
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>

#include "litomnoa_he_depth.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define HELD_MAX 8

/* Events live on the raiser's stack and are gone once it returns, so a held event is kept as a copy
 * (copy_raised_..., as hold-tap does). The copy keeps last_listener_index, so release goes on after us.
 * (The first version kept pointers; at full speed the left key's event was overwritten and lost: user
 * 2026-11-23 "e is not typed".) */
static struct zmk_position_state_changed_event held[HELD_MAX];
static uint8_t held_n;

#define CROSS_WAIT_MS CONFIG_LITOMNOA_HE_CROSS_WAIT_MS
#define LOCAL_MAX 16

/* Decision 232: local events waiting for keys of the other half, oldest first. */
static struct zmk_position_state_changed_event local[LOCAL_MAX];
static int64_t local_due[LOCAL_MAX];
static uint8_t local_n;

static void local_flush(bool all) {
    int64_t now = k_uptime_get();
    while (local_n > 0 && (all || local_due[0] <= now)) {
        struct zmk_position_state_changed_event ev = local[0];
        for (uint8_t i = 1; i < local_n; i++) {
            local[i - 1] = local[i];
            local_due[i - 1] = local_due[i];
        }
        local_n--;
        zmk_event_manager_release(&ev.header);
    }
}
static void local_work_cb(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(local_work, local_work_cb);
static void local_schedule(void) {
    if (local_n > 0) k_work_reschedule(&local_work, K_TIMEOUT_ABS_MS(local_due[0]));
}
static void local_work_cb(struct k_work *work) {
    ARG_UNUSED(work);
    local_flush(false);
    local_schedule();
}

static void release_held(struct k_work *work) {
    ARG_UNUSED(work);
    /* The deep-press key of this half goes first (decision 229): it is in the local queue by now. */
    local_flush(true);
    while (held_n > 0) {
        struct zmk_position_state_changed_event ev = held[0];
        for (uint8_t i = 1; i < held_n; i++) held[i - 1] = held[i];
        held_n--;
        zmk_event_manager_release(&ev.header);
    }
}
static K_WORK_DEFINE(release_work, release_held);

static int on_position(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    if (!ev) return ZMK_EV_EVENT_BUBBLE;
    if (ev->source == ZMK_POSITION_STATE_CHANGE_SOURCE_LOCAL) {
        if (CROSS_WAIT_MS == 0 || (local_n == 0 && !ev->state)) return ZMK_EV_EVENT_BUBBLE;
        if (local_n == LOCAL_MAX) local_flush(true);
        local[local_n] = copy_raised_zmk_position_state_changed(ev);
        local_due[local_n] = ev->state ? ev->timestamp + CROSS_WAIT_MS : ev->timestamp;
        local_n++;
        local_schedule();
        return ZMK_EV_EVENT_CAPTURED;
    }
    /* A key of the other half: local events pressed before it go first. */
    local_flush(false);
    local_schedule();
    if (held_n > 0) {
        if (held_n < HELD_MAX) {
            held[held_n++] = copy_raised_zmk_position_state_changed(ev);
            return ZMK_EV_EVENT_CAPTURED;
        }
        return ZMK_EV_EVENT_BUBBLE;
    }
    if (ev->state && litomnoa_he_deep_decide_light()) {
        held[held_n++] = copy_raised_zmk_position_state_changed(ev);
        /* queued after the kscan message work the light press just submitted */
        k_work_submit(&release_work);
        return ZMK_EV_EVENT_CAPTURED;
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(he_deep_order, on_position);
ZMK_SUBSCRIPTION(he_deep_order, zmk_position_state_changed);
