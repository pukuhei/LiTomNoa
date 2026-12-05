/* SPDX-License-Identifier: MIT
 * Decision 242: the cell settings as custom settings (cormoran/zmk-feature-custom-settings, same as the actuation
 * point, decision 208), so they can be changed from the web UI over Studio (USB, right half); the left half's
 * values go through the custom-settings split relay.
 *
 * litomnoa__bat
 *   chemistry      0 = 1.5 V lithium (count use from time and current), 1 = Ni-MH (voltage stages, decision 236)
 *   capacity_mah   rated capacity of the cell (100..3000, default from the devicetree)
 *   set_remaining  write 100 after putting in a full cell (or 0..99 to correct the count); reads back -1
 * chemistry and capacity_mah need "Save" in the web UI to survive a reboot; set_remaining acts at once and the
 * count itself is kept by battery_count.c.
 */
#define DT_DRV_COMPAT litomnoa_battery_voltage_divider
#include <string.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <cormoran/zmk/custom_settings.h>
#include <zmk/event_manager.h>
#include <zmk/workqueue.h>

#include "litomnoa_battery.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define BAT_SUBSYSTEM_ID "litomnoa__bat"
#define CAPACITY_MIN 100
#define CAPACITY_MAX 3000

#if IS_ENABLED(CONFIG_ZMK_STUDIO_RPC)
#include <zmk/studio/custom.h>
static struct zmk_rpc_custom_subsystem_meta litomnoa_bat_meta = {
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS("https://cormoran.github.io/zmk-feature-custom-settings/"),
    .security = ZMK_STUDIO_RPC_HANDLER_UNSECURED,
};
static bool litomnoa_bat_handle_request(const zmk_custom_CallRequest *req, pb_callback_t *res) {
    ARG_UNUSED(req);
    ARG_UNUSED(res);
    return false;
}
ZMK_RPC_CUSTOM_SUBSYSTEM(litomnoa__bat, &litomnoa_bat_meta, litomnoa_bat_handle_request);
#endif

ZMK_CUSTOM_SETTING_DEFINE(litomnoa_bat_chemistry, BAT_SUBSYSTEM_ID, "chemistry",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(DT_INST_PROP(0, chemistry)),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC, ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_SECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(LITOMNOA_CHEMISTRY_LITHIUM_1V5, LITOMNOA_CHEMISTRY_NIMH));

ZMK_CUSTOM_SETTING_DEFINE(litomnoa_bat_capacity, BAT_SUBSYSTEM_ID, "capacity_mah",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(DT_INST_PROP(0, count_capacity_mah)),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC, ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_SECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(CAPACITY_MIN, CAPACITY_MAX));

ZMK_CUSTOM_SETTING_DEFINE(litomnoa_bat_set_remaining, BAT_SUBSYSTEM_ID, "set_remaining",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32, ZMK_CUSTOM_SETTING_VALUE_INT32(-1),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC, ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_SECURE, ZMK_CUSTOM_SETTING_RANGE_INT32(-1, 100));

static int32_t read_or(const struct zmk_custom_setting *setting, int32_t fallback) {
    int32_t v;
    return zmk_custom_setting_get_int32(setting, &v) == 0 ? v : fallback;
}

static void apply(void) {
    litomnoa_battery_set_chemistry(
        (uint8_t)CLAMP(read_or(&litomnoa_bat_chemistry, DT_INST_PROP(0, chemistry)), 0, 1));
    litomnoa_battery_set_capacity_mah((uint32_t)CLAMP(
        read_or(&litomnoa_bat_capacity, DT_INST_PROP(0, count_capacity_mah)), CAPACITY_MIN, CAPACITY_MAX));
}

/* set_remaining is a command: act on a write of 0..100, then put it back to -1 (not from the listener). */
static void clear_work_fn(struct k_work *work) {
    ARG_UNUSED(work);
    (void)zmk_custom_setting_set_int32(&litomnoa_bat_set_remaining, -1, ZMK_CUSTOM_SETTING_WRITE_MODE_MEMORY);
}
static K_WORK_DEFINE(clear_work, clear_work_fn);

static int bat_settings_listener(const zmk_event_t *eh) {
    if (as_zmk_custom_settings_initialized(eh) != NULL) {
        apply();
        return ZMK_EV_EVENT_BUBBLE;
    }
    const struct zmk_custom_setting_changed *ev = as_zmk_custom_setting_changed(eh);
    if (!ev || !ev->setting) return ZMK_EV_EVENT_BUBBLE;
    if (ev->setting == &litomnoa_bat_set_remaining) {
        int32_t pct = read_or(&litomnoa_bat_set_remaining, -1);
        if (ev->kind == ZMK_CUSTOM_SETTING_CHANGED_VALUE_UPDATED && pct >= 0 && pct <= 100) {
            litomnoa_battery_set_remaining((uint8_t)pct);
            k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &clear_work);
        }
    } else if (ev->setting == &litomnoa_bat_chemistry || ev->setting == &litomnoa_bat_capacity) {
        apply();
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(litomnoa_bat_settings, bat_settings_listener);
ZMK_SUBSCRIPTION(litomnoa_bat_settings, zmk_custom_setting_changed);
ZMK_SUBSCRIPTION(litomnoa_bat_settings, zmk_custom_settings_initialized);
