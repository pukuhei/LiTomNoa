/* SPDX-License-Identifier: MIT
 * Decision 242: count the cell's use from time and current (litomnoa_battery_count.h has the arithmetic).
 *
 * - Every COUNT_TICK_MS while the CPU runs (also when ZMK is IDLE, unlike ZMK's battery timer), adds:
 *   awake time x base, key-sensor on time (kscan_adc_mux.c measures every frame) x scan current,
 *   OLED on time (ZMK ACTIVE, the display blanks on IDLE) x OLED current. Nothing while USB powers the
 *   half (the boost output is cut then, decision 003).
 * - A wake from System OFF adds a fixed amount (its length is unknown).
 * - Kept in settings `noa_cnt/c`, saved every 1 % of use and when the half goes to sleep, so it survives
 *   the reboot that every wake from System OFF is.
 * - Starting over (a full cell): on a power-on boot (power switch, cell out / in), when the devicetree has
 *   `count-reset-on-power-on`; and from the settings page (custom setting litomnoa__bat/set_remaining).
 *   A power-on is told from the reset cause (no wake / software / pin / watchdog / lockup / debug bit) AND
 *   a mark in GPREGRET2 that survives System OFF and soft resets but not a power loss. Both must agree, so
 *   a bootloader that clears RESETREAS cannot make every wake look like a new cell.
 */
#define DT_DRV_COMPAT litomnoa_battery_voltage_divider

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <hal/nrf_power.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/activity.h>
#include <zmk/workqueue.h>
#if IS_ENABLED(CONFIG_ZMK_USB)
#include <zmk/usb.h>
#endif

#include "litomnoa_battery.h"
#include "litomnoa_battery_count.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define COUNT_TICK_MS 60000
#define COUNT_MARK 0xB5 /* GPREGRET2: "this chip has run since the power came on" */

static const uint8_t edges[] = DT_INST_PROP(0, count_stage_pct);
BUILD_ASSERT(ARRAY_SIZE(edges) + 1 == DT_INST_PROP_LEN(0, stage_level),
             "count-stage-pct needs one entry less than stage-level (decision 242)");
BUILD_ASSERT(ARRAY_SIZE(edges) <= LITOMNOA_COUNT_STAGES_MAX);

K_MUTEX_DEFINE(count_lock);
static struct litomnoa_count_cfg cfg = {
    .base_ua = DT_INST_PROP(0, count_base_ua),
    .scan_ua = DT_INST_PROP(0, count_scan_ua),
    .oled_ua = DT_INST_PROP(0, count_oled_ua),
    .off_uah = DT_INST_PROP(0, count_off_uah),
    .edges = edges,
    .n_edges = ARRAY_SIZE(edges),
};
static struct litomnoa_count count;
static uint32_t saved_uah = LITOMNOA_COUNT_NONE;
static uint8_t chemistry = DT_INST_PROP(0, chemistry);
static bool power_on, low_power_wake;
static atomic_t loaded;

#if IS_ENABLED(CONFIG_ZMK_KSCAN_ADC_MUX)
uint32_t litomnoa_he_scan_us_total(void); /* kscan_adc_mux.c: total key-sensor on time (us, wraps) */
#else
static inline uint32_t litomnoa_he_scan_us_total(void) { return 0; }
#endif

static void set_capacity_locked(uint32_t mah) {
    cfg.usable_uah = litomnoa_count_usable_uah(mah, DT_INST_PROP(0, count_cell_mv),
                                               DT_INST_PROP(0, count_efficiency_pct));
}

bool litomnoa_battery_counting(void) { return chemistry == LITOMNOA_CHEMISTRY_LITHIUM_1V5; }

void litomnoa_battery_set_chemistry(uint8_t value) {
    if (value <= LITOMNOA_CHEMISTRY_NIMH) chemistry = value;
}

void litomnoa_battery_set_capacity_mah(uint32_t mah) {
    k_mutex_lock(&count_lock, K_FOREVER);
    set_capacity_locked(mah);
    k_mutex_unlock(&count_lock);
}

static void save_locked(void) {
#if IS_ENABLED(CONFIG_SETTINGS)
    int rc = settings_save_one("noa_cnt/c", &count.used_uah, sizeof(count.used_uah));
    if (rc) {
        LOG_WRN("Battery count save failed: %d", rc);
        return;
    }
#endif
    saved_uah = count.used_uah;
}

static void save_work_fn(struct k_work *work) {
    ARG_UNUSED(work);
    k_mutex_lock(&count_lock, K_FOREVER);
    save_locked();
    k_mutex_unlock(&count_lock);
}
static K_WORK_DEFINE(save_work, save_work_fn);

void litomnoa_battery_set_remaining(uint8_t pct) {
    k_mutex_lock(&count_lock, K_FOREVER);
    litomnoa_count_set_remaining(&count, &cfg, pct);
    k_mutex_unlock(&count_lock);
    LOG_INF("Battery count set to %u %% left", pct);
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &save_work);
}

/* ---- the clock ---- */

static uint32_t last_tick_ms, last_scan_us;
static int64_t active_since = -1; /* uptime when ZMK went ACTIVE, -1 = not active */
static uint32_t oled_ms_pending;

static bool usb_powered(void) {
#if IS_ENABLED(CONFIG_ZMK_USB)
    return zmk_usb_is_powered();
#else
    return false;
#endif
}

static void tick_locked(void) {
    uint32_t now = k_uptime_get_32();
    uint32_t scan = litomnoa_he_scan_us_total();
    uint32_t awake = now - last_tick_ms;
    uint32_t scan_us = scan - last_scan_us;
    uint32_t oled = oled_ms_pending;
    if (active_since >= 0) {
        oled += (uint32_t)(k_uptime_get() - active_since);
        active_since = k_uptime_get();
    }
    last_tick_ms = now;
    last_scan_us = scan;
    oled_ms_pending = 0;
    if (!atomic_get(&loaded) || usb_powered()) return;
    litomnoa_count_add(&count, &cfg, awake, scan_us, oled);
}

static void tick_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(tick_work, tick_work_fn);
static void tick_work_fn(struct k_work *work) {
    ARG_UNUSED(work);
    k_mutex_lock(&count_lock, K_FOREVER);
    tick_locked();
    if (atomic_get(&loaded) && litomnoa_count_should_save(count.used_uah, saved_uah, cfg.usable_uah)) save_locked();
    k_mutex_unlock(&count_lock);
    k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &tick_work, K_MSEC(COUNT_TICK_MS));
}

uint8_t litomnoa_battery_count_get(uint8_t *pct_out) {
    k_mutex_lock(&count_lock, K_FOREVER);
    tick_locked();
    uint8_t pct = litomnoa_count_remaining_pct(&count, &cfg);
    k_mutex_unlock(&count_lock);
    if (pct_out) *pct_out = pct;
    return litomnoa_count_stage(pct, &cfg);
}

bool litomnoa_battery_count_ready(void) { return atomic_get(&loaded); }

static int on_activity(const zmk_event_t *eh) {
    const struct zmk_activity_state_changed *ev = as_zmk_activity_state_changed(eh);
    if (!ev) return ZMK_EV_EVENT_BUBBLE;
    k_mutex_lock(&count_lock, K_FOREVER);
    if (ev->state == ZMK_ACTIVITY_ACTIVE) {
        if (active_since < 0) active_since = k_uptime_get();
    } else if (active_since >= 0) {
        oled_ms_pending += (uint32_t)(k_uptime_get() - active_since);
        active_since = -1;
    }
    if (ev->state == ZMK_ACTIVITY_SLEEP && atomic_get(&loaded)) {
        /* System OFF follows in this same work item: count up to now and save. */
        tick_locked();
        if (count.used_uah != saved_uah) save_locked();
    }
    k_mutex_unlock(&count_lock);
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(litomnoa_battery_count, on_activity);
ZMK_SUBSCRIPTION(litomnoa_battery_count, zmk_activity_state_changed);

/* ---- settings ---- */

#if IS_ENABLED(CONFIG_SETTINGS)
static uint32_t flash_uah = LITOMNOA_COUNT_NONE;
static int count_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    if (strcmp(name, "c") != 0 || len != sizeof(uint32_t)) return -ENOENT;
    uint32_t v;
    int rc = read_cb(cb_arg, &v, sizeof(v));
    if (rc < 0) return rc;
    flash_uah = v;
    return 0;
}
#endif

/* After settings_load (or at once without settings): where this boot starts. */
static int count_start(void) {
    if (atomic_get(&loaded)) return 0; /* a later settings_load / subtree load */
    k_mutex_lock(&count_lock, K_FOREVER);
#if IS_ENABLED(CONFIG_SETTINGS)
    uint32_t from_flash = flash_uah;
#else
    uint32_t from_flash = LITOMNOA_COUNT_NONE;
#endif
    bool reset = litomnoa_count_boot(&count, &cfg, from_flash, power_on,
                                     DT_INST_PROP(0, count_reset_on_power_on), low_power_wake);
    if (!reset) saved_uah = from_flash;
    last_tick_ms = k_uptime_get_32();
    last_scan_us = litomnoa_he_scan_us_total();
    atomic_set(&loaded, 1);
    k_mutex_unlock(&count_lock);
    LOG_INF("Battery count start: %s, used %u of %u uAh (power-on %d, wake %d)",
            reset ? "full" : "kept", count.used_uah, cfg.usable_uah, power_on, low_power_wake);
    if (reset) k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &save_work);
    k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &tick_work, K_MSEC(COUNT_TICK_MS));
    return 0;
}

#if IS_ENABLED(CONFIG_SETTINGS)
SETTINGS_STATIC_HANDLER_DEFINE(noa_cnt, "noa_cnt", NULL, count_settings_set, count_start, NULL);
#endif

static int count_init(void) {
    uint32_t cause = 0;
    (void)hwinfo_get_reset_cause(&cause);
    (void)hwinfo_clear_reset_cause();
    bool mark = nrf_power_gpregret_get(NRF_POWER, 1) == COUNT_MARK;
    nrf_power_gpregret_set(NRF_POWER, 1, COUNT_MARK);
    low_power_wake = cause & RESET_LOW_POWER_WAKE;
    power_on = !mark && litomnoa_count_is_power_on(low_power_wake, cause & RESET_SOFTWARE, cause & RESET_PIN,
                                                   cause & RESET_WATCHDOG, cause & RESET_CPU_LOCKUP,
                                                   cause & RESET_DEBUG);
    set_capacity_locked(DT_INST_PROP(0, count_capacity_mah));
#if !IS_ENABLED(CONFIG_SETTINGS)
    count_start();
#endif
    return 0;
}
SYS_INIT(count_init, POST_KERNEL, CONFIG_APPLICATION_INIT_PRIORITY);
