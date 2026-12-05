/*
 * Copyright (c) 2026 gohanda11
 * LiTomNoa adaptation: SC4823 pulsed SLEEP, complete-frame ADC reads,
 * fixed two-point calibration, error cleanup and System OFF wake.
 * v0.9: gamepad buttons on spare GPIOs and resistor-coded MUX inputs.
 * SPDX-License-Identifier: MIT
 */
#define DT_DRV_COMPAT zmk_kscan_adc_mux
#include <errno.h>
#include <string.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/kscan.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <hal/nrf_gpio.h>
#include "he_key_state.h"
#include "gamepad_state.h"
#include "litomnoa_adc.h"
#include "litomnoa_he_thresholds.h"
#include "litomnoa_he_depth.h"
#include "he_scan_rate.h"
#include "litomnoa_he_rest.h"
#include "he_deep_calc.h"
#include "litomnoa_he_deep.h"
LOG_MODULE_REGISTER(litomnoa_he, CONFIG_ZMK_LOG_LEVEL);
#define N DT_INST_PROP(0, num_keys)
#define ADC_SPEC(node, prop, idx) ADC_DT_SPEC_GET_BY_IDX(node, idx),
#define GPIO_SPEC(node, prop, idx) GPIO_DT_SPEC_GET_BY_IDX(node, prop, idx),
static const struct gpio_dt_spec select_pins[] = {
    DT_INST_FOREACH_PROP_ELEM(0, select_gpios, GPIO_SPEC)};
static const struct adc_dt_spec inputs[] = {
    DT_INST_FOREACH_PROP_ELEM(0, io_channels, ADC_SPEC)};
static const struct gpio_dt_spec sleep_pin = GPIO_DT_SPEC_INST_GET(0, sleep_gpios);
static const struct gpio_dt_spec awake_pin = GPIO_DT_SPEC_INST_GET(0, wakeup_gpios);
static const uint8_t mux_map[] = DT_INST_PROP(0, mux_key_indices);
static const uint16_t rest_builtin[] = DT_INST_PROP(0, rest_mv);
static const uint16_t bottom_mv[] = DT_INST_PROP(0, bottom_mv);
/* Decision 237: the rest in use. Starts as the devicetree value; Initialize (src/he_rest.c) may replace it. */
static uint16_t rest_mv[ARRAY_SIZE(rest_builtin)];
/* Gamepad keys follow the HE keys: N.. direct GPIOs, then 2 per MUX pair
 * (47k button, 100k button). A pair is selected by mux-key-indices = N + j. */
#define GPG DT_INST_PROP_LEN_OR(0, gamepad_gpios, 0)
#define GPA DT_INST_PROP(0, gamepad_adc_count)
#define GP_KEYS (GPG + 2 * GPA)
#if GPG > 0
static const struct gpio_dt_spec gp_pins[] = {
    DT_INST_FOREACH_PROP_ELEM(0, gamepad_gpios, GPIO_SPEC)};
#endif
static const uint16_t gp_permille[] = DT_INST_PROP(0, gamepad_adc_permille);
BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1, "One scanner per MCU");
BUILD_ASSERT(ARRAY_SIZE(select_pins) == 3 && ARRAY_SIZE(inputs) == 3);
BUILD_ASSERT(ARRAY_SIZE(mux_map) == 24);
BUILD_ASSERT(ARRAY_SIZE(rest_builtin) == N && ARRAY_SIZE(bottom_mv) == N);
BUILD_ASSERT(N <= LITOMNOA_HE_REST_MAX_KEYS, "Initialize carries at most 22 keys per half");
BUILD_ASSERT(DT_INST_PROP(0, sensor_wake_us) >= 5);
BUILD_ASSERT(DT_INST_PROP(0, scan_period_ms) > 0);
BUILD_ASSERT(DT_INST_PROP(0, idle_scan_period_ms) >= DT_INST_PROP(0, scan_period_ms));
BUILD_ASSERT(DT_INST_PROP(0, release_threshold) < DT_INST_PROP(0, press_threshold));
BUILD_ASSERT(DT_INST_PROP(0, press_threshold) <= 255);
BUILD_ASSERT(DT_INST_PROP(0, deep_threshold) <= 255 && DT_INST_PROP(0, deep_hold_ms) <= 65535);
BUILD_ASSERT(N + GP_KEYS <= 254);
/* Runtime actuation point (decision 208). Defaults are the devicetree values; the custom
 * settings module (he_settings.c) may change them. Packed press<<8 | release so the scan reads
 * one consistent pair per frame. */
static atomic_t thresholds = ATOMIC_INIT((DT_INST_PROP(0, press_threshold) << 8) |
                                         DT_INST_PROP(0, release_threshold));
int litomnoa_he_set_thresholds(uint8_t press, uint8_t release) {
    if (press < LITOMNOA_HE_PRESS_MIN || press > LITOMNOA_HE_PRESS_MAX ||
        release < LITOMNOA_HE_RELEASE_MIN || release + LITOMNOA_HE_MIN_HYSTERESIS > press)
        return -EINVAL;
    atomic_set(&thresholds, ((atomic_val_t)press << 8) | release);
    LOG_INF("HE thresholds press=%u release=%u", press, release);
    return 0;
}
void litomnoa_he_get_thresholds(uint8_t *press, uint8_t *release) {
    atomic_val_t v = atomic_get(&thresholds);
    *press = (v >> 8) & 0xff;
    *release = v & 0xff;
}
BUILD_ASSERT(DT_INST_PROP_LEN(0, gamepad_adc_permille) == 3);
BUILD_ASSERT(DT_INST_PROP(0, gamepad_floor_permille) < DT_INST_PROP_BY_IDX(0, gamepad_adc_permille, 0) &&
             DT_INST_PROP_BY_IDX(0, gamepad_adc_permille, 0) < DT_INST_PROP_BY_IDX(0, gamepad_adc_permille, 1) &&
             DT_INST_PROP_BY_IDX(0, gamepad_adc_permille, 1) < DT_INST_PROP_BY_IDX(0, gamepad_adc_permille, 2) &&
             DT_INST_PROP_BY_IDX(0, gamepad_adc_permille, 2) < 1000);

struct he_data {
    const struct device *dev;
    kscan_callback_t callback;
    struct k_work_delayable work;
    struct he_key_state keys[N];
    struct gp_key_state gp[GP_KEYS > 0 ? GP_KEYS : 1];
    uint16_t gp_open_mv;
    bool enabled, suspended;
    uint8_t failures;
    uint32_t last_scan_us;
    int64_t last_activity, last_log;
};
static struct he_data data;
K_MUTEX_DEFINE(he_lock);

/* Decision 215: live key depth for the browser meter. While a meter is open the scan stays at
 * the active rate until this uptime (ms, 32-bit, compared as a signed difference). */
static atomic_t depth_fast_until;
void litomnoa_he_depth_keep_fast(uint32_t ms) {
    atomic_set(&depth_fast_until, (atomic_val_t)(k_uptime_get_32() + ms));
}
static bool depth_fast(void) {
    return (int32_t)((uint32_t)atomic_get(&depth_fast_until) - k_uptime_get_32()) > 0;
}
/* Decision 220: activity on the other half (or a non-key input such as the trackball) keeps this
 * half at the active rate. Unlike keep_fast() this only extends the deadline, and when the scan
 * was at the idle rate it scans right away instead of waiting out the idle period. */
void litomnoa_he_keep_fast_at_least(uint32_t ms) {
    uint32_t until = k_uptime_get_32() + ms;
    bool was_fast = depth_fast();
    bool was_idle = !was_fast && k_uptime_get() - data.last_activity >= DT_INST_PROP(0, idle_enter_ms);
    if (!was_fast || (int32_t)(until - (uint32_t)atomic_get(&depth_fast_until)) > 0) {
        atomic_set(&depth_fast_until, (atomic_val_t)until);
    }
    if (was_idle && data.enabled && !data.suspended) k_work_reschedule(&data.work, K_NO_WAIT);
}
/* Decision 245: while only the other half is in use ("hwk"), scan at peer-scan-period-ms (16 ms) instead of
 * the active rate (8 ms): half the key-sensor current of that time (the largest part of the left cell's day).
 * Like the idle rate, the samples are taken raw and a candidate key is confirmed at the active rate, so the
 * first key after using only the other half is late by at most one peer period. */
BUILD_ASSERT(DT_INST_PROP(0, peer_scan_period_ms) >= DT_INST_PROP(0, scan_period_ms) &&
             DT_INST_PROP(0, peer_scan_period_ms) <= DT_INST_PROP(0, idle_scan_period_ms));
static atomic_t peer_until;
static bool peer_active(void) {
    return (int32_t)((uint32_t)atomic_get(&peer_until) - k_uptime_get_32()) > 0;
}
void litomnoa_he_keep_peer_rate_at_least(uint32_t ms) {
    uint32_t until = k_uptime_get_32() + ms;
    bool was_peer = peer_active();
    bool was_idle = !was_peer && !depth_fast() &&
                    k_uptime_get() - data.last_activity >= DT_INST_PROP(0, idle_enter_ms);
    if (!was_peer || (int32_t)(until - (uint32_t)atomic_get(&peer_until)) > 0) {
        atomic_set(&peer_until, (atomic_val_t)until);
    }
    if (was_idle && data.enabled && !data.suspended) k_work_reschedule(&data.work, K_NO_WAIT);
}
int litomnoa_he_depth_snapshot(uint8_t *depth, uint8_t max, uint32_t *pressed) {
    /* The scan holds he_lock for one frame (about 1 ms); do not wait longer than that. */
    if (k_mutex_lock(&he_lock, K_MSEC(5))) return -EBUSY;
    uint8_t n = MIN((uint8_t)N, max);
    uint32_t bits = 0;
    for (uint8_t k = 0; k < n; k++) {
        depth[k] = data.keys[k].distance;
        if (data.keys[k].pressed && k < 32) bits |= BIT(k);
    }
    k_mutex_unlock(&he_lock);
    *pressed = bits;
    return n;
}

/* ---- Decision 237: Initialize (re-measure the rest of every key) ----
 * The scan adds every good frame's raw voltages while a collection runs; src/he_rest.c decides and saves. */
static struct he_rest_acc rest_acc[N];
static uint16_t rest_frames_want; /* 0 = not collecting */
static bool rest_done;
uint8_t litomnoa_he_rest_keys(void) { return N; }
void litomnoa_he_rest_get(uint16_t *rest, uint16_t *bottom, uint16_t *builtin, uint8_t max) {
    k_mutex_lock(&he_lock, K_FOREVER);
    for (uint8_t k = 0; k < N && k < max; k++) {
        if (rest) rest[k] = rest_mv[k];
        if (bottom) bottom[k] = bottom_mv[k];
        if (builtin) builtin[k] = rest_builtin[k];
    }
    k_mutex_unlock(&he_lock);
}
int litomnoa_he_rest_set(const uint16_t *rest, uint8_t n) {
    int differ = 0;
    k_mutex_lock(&he_lock, K_FOREVER);
    for (uint8_t k = 0; k < N; k++) {
        uint16_t v = k < n && he_rest_valid(rest[k], bottom_mv[k]) ? rest[k] : rest_builtin[k];
        rest_mv[k] = v;
        differ += v != rest_builtin[k];
    }
    k_mutex_unlock(&he_lock);
    LOG_INF("HE rest set: %d of %u keys differ from the built-in calibration", differ, N);
    return differ;
}
uint32_t litomnoa_he_rest_builtin_hash(void) { return he_rest_hash(rest_builtin, bottom_mv, N); }
int litomnoa_he_rest_sample_begin(uint16_t frames) {
    if (frames == 0) return -EINVAL;
    int err = 0;
    k_mutex_lock(&he_lock, K_FOREVER);
    if (rest_frames_want) {
        err = -EBUSY;
    } else {
        memset(rest_acc, 0, sizeof(rest_acc));
        rest_done = false;
        rest_frames_want = frames;
    }
    k_mutex_unlock(&he_lock);
    return err;
}
int litomnoa_he_rest_sample_take(struct he_rest_acc *acc, uint8_t max) {
    int ret;
    k_mutex_lock(&he_lock, K_FOREVER);
    if (!rest_frames_want) {
        ret = -EAGAIN;
    } else if (!rest_done) {
        ret = 0;
    } else {
        memcpy(acc, rest_acc, sizeof(rest_acc[0]) * MIN((uint8_t)N, max));
        rest_frames_want = 0;
        rest_done = false;
        ret = 1;
    }
    k_mutex_unlock(&he_lock);
    return ret;
}
uint16_t litomnoa_he_rest_sample_cancel(void) {
    k_mutex_lock(&he_lock, K_FOREVER);
    uint16_t got = rest_frames_want ? rest_acc[0].count : 0;
    rest_frames_want = 0;
    rest_done = false;
    k_mutex_unlock(&he_lock);
    return got;
}
static void rest_collect(const uint16_t mv[N]) {
    if (!rest_frames_want || rest_done) return;
    for (uint8_t k = 0; k < N; k++) he_rest_acc_add(&rest_acc[k], mv[k]);
    if (rest_acc[0].count >= rest_frames_want) rest_done = true;
}
static uint32_t awake_number(void) {
    return awake_pin.pin + (awake_pin.port == DEVICE_DT_GET(DT_NODELABEL(gpio1)) ? 32 : 0);
}

/* ---- Decision 218: deep press (up to DEEP_SLOTS keys per half, each with its own keymap position) ----
 * Slot i reports matrix column DEEP_COL_BASE + i when its key is pressed past the deep point. Which key is
 * in each slot is a runtime setting (deep_key_0..3, -1 = none); the deep point and the hold time are shared. */
#define DEEP_SLOTS DT_INST_PROP_LEN_OR(0, deep_keys, 0)
#define DEEP_COL_BASE DT_INST_PROP_OR(0, deep_column_base, 255)
#define HAS_DEEP (DEEP_SLOTS > 0 && DEEP_COL_BASE != 255)
BUILD_ASSERT(DEEP_SLOTS <= LITOMNOA_HE_DEEP_SLOTS_MAX, "at most 4 deep slots");
static atomic_t deep_cfg = ATOMIC_INIT((DT_INST_PROP(0, deep_threshold) << 16) | DT_INST_PROP(0, deep_hold_ms));
void litomnoa_he_set_deep(uint8_t threshold, uint16_t hold_ms) {
    atomic_set(&deep_cfg, ((atomic_val_t)threshold << 16) | hold_ms);
    LOG_INF("HE deep threshold=%u hold_ms=%u", threshold, hold_ms);
}
void litomnoa_he_get_deep(uint8_t *threshold, uint16_t *hold_ms) {
    atomic_val_t v = atomic_get(&deep_cfg);
    *threshold = (uint8_t)(v >> 16);
    *hold_ms = (uint16_t)v;
}
/* deferred: pressed past the press point, not decided yet; deep_sent / normal_sent: what ZMK has. */
struct deep_state {
    bool deferred, deep_sent, normal_sent;
    int64_t t0;
};
static struct deep_state deep[LITOMNOA_HE_DEEP_SLOTS_MAX];
static uint8_t deep_key_of[LITOMNOA_HE_DEEP_SLOTS_MAX] = {255, 255, 255, 255};
static int8_t deep_slot_of[N]; /* -1 = the key has no deep press; filled by deep_init/litomnoa_he_set_deep_keys */
/* Decision 246: normal bottom (mV) of each measured key, 0 = not measured (see he_deep_calc.h). */
static uint16_t deep_normal_mv[N];
/* Decision 246: measuring one key's keystrokes for the settings page. While a key is measured it sends
 * nothing to the host (normal taps and hard presses would otherwise type into the page); every keystroke's
 * lowest filtered voltage is kept. */
static uint8_t peak_key = 255;
static uint16_t peak_buf[HE_DEEP_PEAKS_MAX];
static uint8_t peak_n;
static uint16_t peak_cur;
static void peak_track(const struct he_key_state *s, bool changed) {
    if (s->pressed) {
        peak_cur = (changed || peak_cur == 0 || s->filtered_mv < peak_cur) ? s->filtered_mv : peak_cur;
    } else if (changed && peak_cur) {
        if (peak_n < HE_DEEP_PEAKS_MAX) peak_buf[peak_n++] = peak_cur;
        peak_cur = 0;
    }
}
static void report(uint32_t col, bool pressed) {
    if (data.callback && !IS_ENABLED(CONFIG_LITOMNOA_HE_DIAGNOSTICS)) data.callback(data.dev, 0, col, pressed);
}
/* Release whatever slot i has sent and forget it (used when the key list changes or keys are released). */
static void deep_release_slot(uint8_t i) {
    if (deep[i].deep_sent) report(DEEP_COL_BASE + i, false);
    if (deep[i].normal_sent && deep_key_of[i] < N) report(deep_key_of[i], false);
    deep[i] = (struct deep_state){0};
}
static void deep_map(const int8_t keys[LITOMNOA_HE_DEEP_SLOTS_MAX]) {
    for (uint8_t k = 0; k < N; k++) deep_slot_of[k] = -1;
    for (uint8_t i = 0; i < LITOMNOA_HE_DEEP_SLOTS_MAX; i++) {
        int8_t k = i < DEEP_SLOTS ? keys[i] : -1;
        /* A key can be in one slot only; the first slot wins. */
        if (k >= 0 && k < N && deep_slot_of[k] < 0) {
            deep_key_of[i] = (uint8_t)k;
            deep_slot_of[k] = (int8_t)i;
        } else {
            deep_key_of[i] = 255;
        }
    }
}
/* Decision 223: another key pressed while a deep-press key is still undecided means typing, not a deep
 * press: send the undecided key as a light press now, before the other key, so fast rolls keep their order
 * (user: "kou" typed fast came out "くお"). `except` is the slot of the key that was just pressed (or -1). */
static void deep_interrupt(int except) {
    for (uint8_t i = 0; i < LITOMNOA_HE_DEEP_SLOTS_MAX; i++) {
        if ((int)i == except || !deep[i].deferred || deep_key_of[i] >= N) continue;
        report(deep_key_of[i], true);
        deep[i].normal_sent = true;
        deep[i].deferred = false;
    }
}
static void deep_step(uint8_t i, uint8_t k, const struct he_key_state *s, bool changed, int64_t now, uint8_t press_th) {
    struct deep_state *d = &deep[i];
    uint8_t deep_th;
    uint16_t hold_ms;
    litomnoa_he_get_deep(&deep_th, &hold_ms);
    if (changed && s->pressed) {
        deep_interrupt(i);
        *d = (struct deep_state){.deferred = true, .t0 = now};
    }
    if (d->deferred && s->pressed) {
        /* decision 246: measured keys on their deep scale; press + 10 on the calibrated scale either way */
        if (he_deep_reached(s->filtered_mv, s->distance, rest_mv[k], deep_normal_mv[k], deep_th, press_th)) {
            report(DEEP_COL_BASE + i, true);
            d->deep_sent = true;
            d->deferred = false;
        } else if (now - d->t0 >= hold_ms) {
            report(k, true);
            d->normal_sent = true;
            d->deferred = false;
        }
    }
    if (changed && !s->pressed) {
        if (d->deep_sent) {
            report(DEEP_COL_BASE + i, false);
        } else if (d->normal_sent) {
            report(k, false);
        } else if (d->deferred) {
            report(k, true); /* released before the deep point: a tap of the key */
            report(k, false);
        }
        *d = (struct deep_state){0};
    }
}
/* Decision 232: keys that went down in the same scan are sent deepest first. Inside one frame they used to
 * go out in key order, so Cmd (key 32) and C (key 22) pressed within one frame came out C, Cmd and the copy
 * was lost (user 2026-11-24). The key pressed first has gone further down. A deep-press key that went down
 * in this same frame but is shallower than the key being sent was pressed after it: it stays undecided
 * instead of being sent first (decision 223 still applies to keys pressed before). */
static void report_presses(uint8_t *keys, uint8_t n, int64_t now) {
    for (uint8_t i = 1; i < n; i++) {
        uint8_t x = keys[i], j = i;
        while (j > 0 && data.keys[keys[j - 1]].distance < data.keys[x].distance) {
            keys[j] = keys[j - 1];
            j--;
        }
        keys[j] = x;
    }
    for (uint8_t a = 0; a < n; a++) {
        uint8_t d = data.keys[keys[a]].distance;
        for (uint8_t i = 0; HAS_DEEP && i < LITOMNOA_HE_DEEP_SLOTS_MAX; i++) {
            if (!deep[i].deferred || deep_key_of[i] >= N) continue;
            if (deep[i].t0 == now && data.keys[deep_key_of[i]].distance < d) continue;
            report(deep_key_of[i], true);
            deep[i].normal_sent = true;
            deep[i].deferred = false;
        }
        report(keys[a], true);
    }
}
/* Called by the settings (any thread). A key that is held while the list changes is released at once, and
 * keeps its new behaviour from its next press. */
void litomnoa_he_set_deep_keys(const int8_t keys[LITOMNOA_HE_DEEP_SLOTS_MAX]) {
    if (!HAS_DEEP) return;
    k_mutex_lock(&he_lock, K_FOREVER);
    bool was_deep[N];
    for (uint8_t k = 0; k < N; k++) was_deep[k] = deep_slot_of[k] >= 0;
    for (uint8_t i = 0; i < LITOMNOA_HE_DEEP_SLOTS_MAX; i++) deep_release_slot(i);
    deep_map(keys);
    /* Keys that join or leave a slot while held are released; if still held they press again through the
     * new path on the next scans. */
    for (uint8_t k = 0; k < N; k++) {
        if (!was_deep[k] && deep_slot_of[k] < 0) continue;
        if (data.keys[k].pressed && !was_deep[k]) report(k, false);
        data.keys[k].pressed = data.keys[k].candidate = false;
    }
    k_mutex_unlock(&he_lock);
    LOG_INF("HE deep keys %d %d %d %d", keys[0], keys[1], keys[2], keys[3]);
}

static int set_mux_address(uint8_t addr) {
    int first_error = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(select_pins); i++) {
        int err = gpio_pin_set_dt(&select_pins[i], (addr >> i) & 1);
        if (err < 0 && first_error == 0) first_error = err;
    }
    return first_error;
}
/* Always attempt BOTH operations, even when the first GPIO write fails. */
static int park(void) {
    int mux_err = set_mux_address(0);
    int sleep_err = gpio_pin_set_dt(&sleep_pin, 1);
    return mux_err < 0 ? mux_err : sleep_err;
}
/* The shared open-drain bus is never driven high. Active=LOW. */
static int awake_valid(void) {
    int active = gpio_pin_get_dt(&awake_pin);
    return active < 0 ? active : active ? -EAGAIN : 0;
}
/* Decision 242: total key-sensor on time (us, wraps), for counting the cell's use (battery_count.c). */
static atomic_t scan_us_total;
uint32_t litomnoa_he_scan_us_total(void) { return (uint32_t)atomic_get(&scan_us_total); }

static int read_frame(uint16_t mv[N]) {
    /* Do not wake the sensors while another ADC user owns the peripheral. */
    int err = k_mutex_lock(&litomnoa_adc_lock, K_NO_WAIT);
    if (err) return -EBUSY;
    uint32_t started = k_cycle_get_32();
    err = gpio_pin_set_dt(&sleep_pin, 0);
    if (err < 0) goto done;
    k_busy_wait(DT_INST_PROP(0, sensor_wake_us));
    err = awake_valid();
    if (err < 0) goto done;
    for (uint8_t addr = 1; addr < 8; addr++) {
        err = set_mux_address(addr);
        if (err < 0) goto done;
        k_busy_wait(DT_INST_PROP(0, settle_us));
        int16_t raw[3];
        struct adc_sequence seq = {
            .channels = BIT(inputs[0].channel_id) | BIT(inputs[1].channel_id) |
                        BIT(inputs[2].channel_id),
            .resolution = 12, .oversampling = 0, .calibrate = false,
            .buffer = raw, .buffer_size = sizeof(raw),
        };
        err = awake_valid();
        if (err < 0) goto done;
        err = adc_read(inputs[0].dev, &seq);
        if (err < 0) goto done;
        /* Reject this whole frame if the sensor output became high impedance. */
        err = awake_valid();
        if (err < 0) goto done;
        for (uint8_t ai = 0; ai < 3; ai++) {
            uint8_t key = mux_map[addr * 3 + ai];
            if (key == 255) continue;
            int32_t value = MAX(raw[ai], 0);
            err = adc_raw_to_millivolts_dt(&inputs[ai], &value);
            if (err < 0) goto done;
            mv[key] = value;
        }
    }
done:;
    int park_err = park();
    data.last_scan_us = k_cyc_to_us_floor32(k_cycle_get_32() - started);
    atomic_add(&scan_us_total, (atomic_val_t)data.last_scan_us);
    k_mutex_unlock(&litomnoa_adc_lock);
    return err < 0 ? err : park_err;
}
static void release_all(void) {
    if (HAS_DEEP) {
        for (uint8_t i = 0; i < LITOMNOA_HE_DEEP_SLOTS_MAX; i++) deep_release_slot(i);
    }
    for (uint8_t k = 0; k < N; k++) {
        if (data.keys[k].pressed && !(HAS_DEEP && deep_slot_of[k] >= 0) && data.callback &&
            !IS_ENABLED(CONFIG_LITOMNOA_HE_DIAGNOSTICS))
            data.callback(data.dev, 0, k, false);
        memset(&data.keys[k], 0, sizeof(data.keys[k]));
    }
    for (uint8_t i = 0; i < GP_KEYS; i++) {
        if (data.gp[i].pressed && data.callback && !IS_ENABLED(CONFIG_LITOMNOA_HE_DIAGNOSTICS))
            data.callback(data.dev, 0, N + i, false);
        memset(&data.gp[i], 0, sizeof(data.gp[i]));
    }
}
static void report_gp(uint8_t i, bool raw, bool *active) {
    struct gp_key_state *g = &data.gp[i];
    bool changed = gp_update(g, raw);
    *active |= changed || g->pressed || g->pending;
    if (!changed) return;
    if (HAS_DEEP && g->pressed) deep_interrupt(-1); /* decision 223: a button press also decides a light press */
    if (IS_ENABLED(CONFIG_LITOMNOA_HE_DIAGNOSTICS))
        LOG_INF("GP key=%u pressed=%u", N + i, g->pressed);
    else if (data.callback)
        data.callback(data.dev, 0, N + i, g->pressed);
}
/* Polled once per good frame; the buttons cannot wake System OFF (other keys do). */
static bool scan_gamepad(const uint16_t mv[], bool log_frame) {
    bool active = false;
#if GPG > 0
    for (uint8_t i = 0; i < GPG; i++) {
        int v = gpio_pin_get_dt(&gp_pins[i]);
        if (v >= 0) report_gp(i, v, &active);
    }
#endif
    for (uint8_t j = 0; j < GPA; j++) {
        uint16_t v = mv[N + j];
        if (v >= DT_INST_PROP(0, gamepad_open_min_mv)) data.gp_open_mv = v;
        int code = gp_decode_pair(v, data.gp_open_mv, gp_permille,
                                  DT_INST_PROP(0, gamepad_floor_permille));
        if (log_frame)
            LOG_INF("GP pair=%u mv=%u open_mv=%u code=%d", j, v, data.gp_open_mv, code);
        if (code < 0) continue;
        report_gp(GPG + 2 * j, code & 1, &active);
        report_gp(GPG + 2 * j + 1, code & 2, &active);
    }
    return active;
}
/* Decision 229: a key of the other half arrived at the central while a deep-press key here is undecided.
 * Decide it as a light press now (same rule as decision 223 inside one half). Returns true when a key was
 * sent, so the caller can hold the other half's key until this one has gone through. */
bool litomnoa_he_deep_decide_light(void) {
    if (!HAS_DEEP) return false;
    if (k_mutex_lock(&he_lock, K_MSEC(20))) return false;
    bool any = false;
    for (uint8_t i = 0; i < LITOMNOA_HE_DEEP_SLOTS_MAX; i++) any |= deep[i].deferred && deep_key_of[i] < N;
    if (any) deep_interrupt(-1);
    k_mutex_unlock(&he_lock);
    return any;
}
/* ---- Decision 246: deep scale per key (normal bottom) and the keystroke measurement ---- */
static int64_t peak_until;
void litomnoa_he_deep_normal_get(uint16_t *normal, uint8_t max) {
    k_mutex_lock(&he_lock, K_FOREVER);
    for (uint8_t k = 0; k < MIN((uint8_t)N, max); k++) normal[k] = deep_normal_mv[k];
    k_mutex_unlock(&he_lock);
}
int litomnoa_he_deep_normal_set(const uint16_t *normal, uint8_t n) {
    int set = 0;
    k_mutex_lock(&he_lock, K_FOREVER);
    for (uint8_t k = 0; k < N; k++) {
        uint16_t v = normal && k < n ? normal[k] : 0;
        /* checked against the rest in use when judged (he_deep_pos), so a later Initialize is fine */
        deep_normal_mv[k] = v >= HE_DEEP_LOW_MV && v < HE_REST_MAX_MV ? v : 0;
        set += deep_normal_mv[k] != 0;
    }
    k_mutex_unlock(&he_lock);
    LOG_INF("HE deep scale: %d measured keys", set);
    return set;
}
int litomnoa_he_peak_begin(uint8_t key, uint32_t ttl_ms) {
    if (key >= N) return -EINVAL;
    k_mutex_lock(&he_lock, K_FOREVER);
    /* Take back what the host has for this key, then measure it silently. */
    if (HAS_DEEP && deep_slot_of[key] >= 0) {
        deep_release_slot((uint8_t)deep_slot_of[key]);
    } else if (data.keys[key].pressed) {
        report(key, false);
    }
    peak_key = key;
    peak_n = 0;
    peak_cur = 0;
    peak_until = k_uptime_get() + ttl_ms;
    k_mutex_unlock(&he_lock);
    return 0;
}
int litomnoa_he_peak_take(uint16_t *peaks, uint8_t max, uint8_t *key, bool stop, uint32_t ttl_ms) {
    k_mutex_lock(&he_lock, K_FOREVER);
    int n = -EAGAIN;
    if (peak_key != 255) {
        n = MIN(peak_n, max);
        memcpy(peaks, peak_buf, n * sizeof(peaks[0]));
        *key = peak_key;
        if (stop) {
            peak_key = 255;
        } else {
            peak_until = k_uptime_get() + ttl_ms;
        }
    }
    k_mutex_unlock(&he_lock);
    return n;
}
static void scan(struct k_work *work) {
    k_mutex_lock(&he_lock, K_FOREVER);
    if (!data.enabled || data.suspended) goto out;
    int64_t now = k_uptime_get();
    uint16_t mv[N + GPA];
    bool active = false;
    int err = read_frame(mv);
    if (err) {
        if (IS_ENABLED(CONFIG_LITOMNOA_HE_TRACE)) litomnoa_he_trace_key('E', (uint8_t)(int8_t)err, false, 0, now, false);
        /* Preserve state briefly, then release to avoid a stuck host key.
         * No calibration or pressed state is ever derived from a bad frame. */
        if (data.failures < 255) data.failures++;
        if (data.failures == 3) {
            release_all();
            LOG_WRN("HE frame rejected: %d; keys released, parked", err);
        }
    } else {
        data.failures = 0;
        rest_collect(mv); /* decision 237: raw voltages, only while Initialize collects */
        bool log_frame = IS_ENABLED(CONFIG_LITOMNOA_HE_DIAGNOSTICS) &&
                         now - data.last_log >= 500;
        uint8_t press_th, release_th;
        litomnoa_he_get_thresholds(&press_th, &release_th);
        /* 2026-11-21: first key after a pause was slow (user). At the idle rate (100 ms) the 1/2 EMA showed a
         * fast press at only half depth, so it crossed the press point one idle period later (up to ~300 ms).
         * At the idle rate, take the raw sample; the debounce then re-checks at the active rate (8 ms), so a
         * single noisy sample still cannot press a key. */
        bool idle_rate = he_scan_raw(now - data.last_activity >= DT_INST_PROP(0, idle_enter_ms), depth_fast());
        uint8_t down[N], n_down = 0; /* decision 232: presses go out after the loop, deepest first */
        if (peak_key != 255 && now > peak_until) peak_key = 255; /* decision 246: the page went away */
        for (uint8_t k = 0; k < N; k++) {
            struct he_key_state *s = &data.keys[k];
            if (idle_rate && s->initialized) s->filtered_mv = mv[k];
            bool was_candidate = s->candidate;
            bool changed = he_update(s, mv[k], rest_mv[k], bottom_mv[k],
                press_th, release_th, DT_INST_PROP(0, debounce_ms), now);
            if (IS_ENABLED(CONFIG_LITOMNOA_HE_TRACE)) {
                if (s->candidate && !was_candidate && !s->pressed)
                    litomnoa_he_trace_key('C', k, true, s->distance, now, idle_rate);
                if (changed) litomnoa_he_trace_key('K', k, s->pressed, s->distance, s->candidate_since, idle_rate);
            }
            active |= changed || s->pressed || s->candidate;
            if (k == peak_key)
                peak_track(s, changed); /* decision 246: measured key, nothing to the host */
            else if (HAS_DEEP && deep_slot_of[k] >= 0)
                deep_step((uint8_t)deep_slot_of[k], k, s, changed, now, press_th);
            else if (changed) {
                if (s->pressed) down[n_down++] = k; /* decision 223 (deep keys first) in report_presses */
                else report(k, false);
            }
            if (log_frame)
                LOG_INF("HE key=%u vout_mv=%u filtered_mv=%u rest_mv=%u bottom_mv=%u pos=%u pressed=%u",
                    k, mv[k], s->filtered_mv, rest_mv[k], bottom_mv[k], s->distance, s->pressed);
        }
        report_presses(down, n_down, now);
        active |= scan_gamepad(mv, log_frame);
        if (log_frame) {
            LOG_INF("HE scan_us=%u sensor_wake_us=%u settle_us=%u", data.last_scan_us,
                    DT_INST_PROP(0, sensor_wake_us), DT_INST_PROP(0, settle_us));
            data.last_log = now;
        }
    }
    if (active) data.last_activity = now;
    uint32_t period = he_scan_period(now - data.last_activity >= DT_INST_PROP(0, idle_enter_ms), depth_fast(),
                                     peer_active(), DT_INST_PROP(0, scan_period_ms),
                                     DT_INST_PROP(0, peer_scan_period_ms), DT_INST_PROP(0, idle_scan_period_ms));
    /* Start-to-start scheduling, not scan duration + 8 ms. */
    int64_t next = MAX(now + period, k_uptime_get() + 1);
    k_work_reschedule(&data.work, K_TIMEOUT_ABS_MS(next));
out:
    k_mutex_unlock(&he_lock);
}
static int configure(const struct device *dev, kscan_callback_t callback) {
    if (!callback) return -EINVAL;
    data.callback = callback;
    return 0;
}
static int enable(const struct device *dev) {
    k_mutex_lock(&he_lock, K_FOREVER);
    data.enabled = true;
    data.last_activity = k_uptime_get();
    if (!data.suspended) k_work_reschedule(&data.work, K_NO_WAIT);
    k_mutex_unlock(&he_lock);
    return 0;
}
static int disable(const struct device *dev) {
    k_mutex_lock(&he_lock, K_FOREVER);
    data.enabled = false;
    k_work_cancel_delayable(&data.work);
    release_all();
    int err = park();
    k_mutex_unlock(&he_lock);
    return err;
}
static int pm_action(const struct device *dev, enum pm_device_action action) {
    k_mutex_lock(&he_lock, K_FOREVER);
    int err = 0;
    if (action == PM_DEVICE_ACTION_SUSPEND) {
        for (uint8_t k = 0; k < N; k++) {
            if (data.keys[k].pressed || data.keys[k].candidate) {
                err = -EBUSY; goto out;
            }
        }
        for (uint8_t i = 0; i < GP_KEYS; i++) {
            if (data.gp[i].pressed || data.gp[i].pending) {
                err = -EBUSY; goto out;
            }
        }
        data.suspended = true;
        k_work_cancel_delayable(&data.work);
        err = park();
        if (!err) {
            nrf_gpio_pin_latch_clear(awake_number());
            nrf_gpio_cfg_sense_set(awake_number(), NRF_GPIO_PIN_SENSE_LOW);
        }
        /* The nRF GPIO SENSE register must stay armed through System OFF. */
        if (!err && gpio_pin_get_dt(&awake_pin) != 0) err = -EBUSY;
        if (err) {
            nrf_gpio_cfg_sense_set(awake_number(), NRF_GPIO_PIN_NOSENSE);
            nrf_gpio_pin_latch_clear(awake_number());
            data.suspended = false;
            if (data.enabled) k_work_reschedule(&data.work, K_NO_WAIT);
        }
    } else if (action == PM_DEVICE_ACTION_RESUME) {
        nrf_gpio_cfg_sense_set(awake_number(), NRF_GPIO_PIN_NOSENSE);
        nrf_gpio_pin_latch_clear(awake_number());
        data.suspended = false;
        data.last_activity = k_uptime_get();
        if (data.enabled) k_work_reschedule(&data.work, K_NO_WAIT);
    } else err = -ENOTSUP;
out:
    k_mutex_unlock(&he_lock);
    return err;
}
static int init(const struct device *dev) {
    data.dev = dev;
    data.gp_open_mv = 3300;
    {
        /* Decision 218: devicetree defaults until the settings load (255 = none). */
        int8_t keys[LITOMNOA_HE_DEEP_SLOTS_MAX] = {-1, -1, -1, -1};
#if DT_INST_NODE_HAS_PROP(0, deep_keys)
        static const uint8_t dt_keys[] = DT_INST_PROP(0, deep_keys);
        for (unsigned j = 0; j < ARRAY_SIZE(dt_keys) && j < LITOMNOA_HE_DEEP_SLOTS_MAX; j++)
            keys[j] = dt_keys[j] < N ? (int8_t)dt_keys[j] : -1;
#endif
        deep_map(keys);
    }
    k_work_init_delayable(&data.work, scan);
    if (!gpio_is_ready_dt(&sleep_pin) || !gpio_is_ready_dt(&awake_pin)) return -ENODEV;
    int err = gpio_pin_configure_dt(&sleep_pin, GPIO_OUTPUT_ACTIVE);
    if (err) return err;
    err = gpio_pin_configure_dt(&awake_pin, GPIO_INPUT);
    if (err) return err;
    nrf_gpio_cfg_sense_set(awake_number(), NRF_GPIO_PIN_NOSENSE);
    nrf_gpio_pin_latch_clear(awake_number());
    for (unsigned i = 0; i < 3; i++) {
        if (!gpio_is_ready_dt(&select_pins[i]) || !adc_is_ready_dt(&inputs[i])) return -ENODEV;
        err = gpio_pin_configure_dt(&select_pins[i], GPIO_OUTPUT_INACTIVE);
        if (err) return err;
        /* ADC buffer is sorted by channel ID; avoid silent reordered mappings. */
        /* Decision 245 set the acquisition to 10 us (was 40); this check still required 40 and the scanner
         * failed to start (found 2026-12-02 on the left diagnostic: "Channel 1 not configured", no keys).
         * Accept any explicit SAADC time in microseconds up to 40 (3, 5, 10, 15, 20, 40). */
        uint16_t acq = inputs[i].channel_cfg.acquisition_time;
        if (ADC_ACQ_TIME_UNIT(acq) != ADC_ACQ_TIME_MICROSECONDS || ADC_ACQ_TIME_VALUE(acq) < 3 ||
            ADC_ACQ_TIME_VALUE(acq) > 40 ||
            inputs[i].oversampling != 0 || inputs[i].resolution != 12 ||
            (i && (inputs[i].dev != inputs[0].dev || inputs[i].channel_id <= inputs[i-1].channel_id)))
            return -EINVAL;
        err = adc_channel_setup_dt(&inputs[i]);
        if (err) return err;
    }
#if GPG > 0
    for (unsigned i = 0; i < GPG; i++) {
        /* External 47k pull-ups (INPUT-DESIGN.md); keep the internal pulls off. */
        if (!gpio_is_ready_dt(&gp_pins[i])) return -ENODEV;
        err = gpio_pin_configure_dt(&gp_pins[i], GPIO_INPUT);
        if (err) return err;
    }
#endif
    bool seen[N + GPA];
    memset(seen, 0, sizeof(seen));
    for (unsigned slot = 0; slot < ARRAY_SIZE(mux_map); slot++) {
        uint8_t k = mux_map[slot];
        if (slot < 3 && k != 255) return -EINVAL;
        if (k == 255) continue;
        if (k >= N + GPA || seen[k]) return -EINVAL;
        seen[k] = true;
    }
    for (uint8_t j = 0; j < GPA; j++)
        if (!seen[N + j]) return -EINVAL;
    for (uint8_t k = 0; k < N; k++) {
        if (!seen[k] || rest_builtin[k] > 3300 || rest_builtin[k] <= bottom_mv[k] + 200) return -EINVAL;
        rest_mv[k] = rest_builtin[k]; /* decision 237: a saved Initialize result replaces it once settings load */
    }
    LOG_INF("HE %u keys + %u gamepad, 125/10 Hz, calibration=%s", N, GP_KEYS,
        DT_INST_PROP(0, calibration_provisional) ? "PROVISIONAL" : "measured");
    return park();
}
static const struct kscan_driver_api api = {
    .config = configure, .enable_callback = enable, .disable_callback = disable};
PM_DEVICE_DT_INST_DEFINE(0, pm_action);
DEVICE_DT_INST_DEFINE(0, init, PM_DEVICE_DT_INST_GET(0), &data, NULL,
                      POST_KERNEL, CONFIG_KSCAN_INIT_PRIORITY, &api);
