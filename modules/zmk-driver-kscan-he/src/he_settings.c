/* SPDX-License-Identifier: MIT
 * Decision 208: the HE actuation point (press / release thresholds) as custom settings
 * (cormoran/zmk-feature-custom-settings), editable from the generic web UI
 * https://cormoran.github.io/zmk-feature-custom-settings/ over Studio (USB, central = right).
 *
 * Both halves register the same two keys; the left half's values are reached through the
 * custom-settings split relay (CONFIG_ZMK_CUSTOM_SETTINGS_SPLIT_RPC_RELAY), shown as a separate
 * source in the web UI. Units are the normalized key position 0 (released) .. 255 (bottomed).
 * Defaults are the devicetree press-threshold / release-threshold, so nothing changes until a
 * value is written. "Save" in the web UI persists them; otherwise they reset on reboot.
 */
#define DT_DRV_COMPAT zmk_kscan_adc_mux
#include <string.h>
#include <zephyr/devicetree.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <cormoran/zmk/custom_settings.h>
#include <zmk/event_manager.h>
#include "litomnoa_he_thresholds.h"

LOG_MODULE_DECLARE(litomnoa_he, CONFIG_ZMK_LOG_LEVEL);

#define HE_SETTINGS_SUBSYSTEM_ID "litomnoa__he"

#if IS_ENABLED(CONFIG_ZMK_STUDIO_RPC)
#include <zmk/studio/custom.h>
/* The settings namespace must be a registered Studio custom subsystem so RPC clients can address
 * it; all get/set/save is handled by the custom-settings subsystem, so this handler does nothing. */
static struct zmk_rpc_custom_subsystem_meta litomnoa_he_meta = {
    ZMK_RPC_CUSTOM_SUBSYSTEM_UI_URLS("https://cormoran.github.io/zmk-feature-custom-settings/"),
    .security = ZMK_STUDIO_RPC_HANDLER_UNSECURED,
};
static bool litomnoa_he_handle_request(const zmk_custom_CallRequest *req, pb_callback_t *res) {
    ARG_UNUSED(req);
    ARG_UNUSED(res);
    return false;
}
ZMK_RPC_CUSTOM_SUBSYSTEM(litomnoa__he, &litomnoa_he_meta, litomnoa_he_handle_request);
#endif

ZMK_CUSTOM_SETTING_DEFINE(litomnoa_he_press_setting, HE_SETTINGS_SUBSYSTEM_ID, "press_threshold",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(DT_INST_PROP(0, press_threshold)),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_SECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(LITOMNOA_HE_PRESS_MIN,
                                                         LITOMNOA_HE_PRESS_MAX));

ZMK_CUSTOM_SETTING_DEFINE(litomnoa_he_release_setting, HE_SETTINGS_SUBSYSTEM_ID,
                          "release_threshold", ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(DT_INST_PROP(0, release_threshold)),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_SECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(LITOMNOA_HE_RELEASE_MIN,
                                                         LITOMNOA_HE_PRESS_MAX -
                                                             LITOMNOA_HE_MIN_HYSTERESIS));

/* Decision 218: the deep press (halves with deep-keys slots; both halves today). */
#define HE_HAS_DEEP DT_INST_NODE_HAS_PROP(0, deep_keys)
#if HE_HAS_DEEP
/* deep_key_<i>: local key index of slot i, -1 = none (devicetree 255 = none). */
#define HE_DEEP_KEY_DEFAULT(i) (DT_INST_PROP_BY_IDX(0, deep_keys, i) == 255 ? -1 : DT_INST_PROP_BY_IDX(0, deep_keys, i))
#define HE_DEEP_KEY_SETTING(i)                                                                     \
    ZMK_CUSTOM_SETTING_DEFINE(litomnoa_he_deep_key_##i, HE_SETTINGS_SUBSYSTEM_ID, "deep_key_" #i,    \
                              ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,                                   \
                              ZMK_CUSTOM_SETTING_VALUE_INT32(HE_DEEP_KEY_DEFAULT(i)),               \
                              ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,                         \
                              ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,                                \
                              ZMK_CUSTOM_SETTING_PERMISSION_SECURE,                                  \
                              ZMK_CUSTOM_SETTING_RANGE_INT32(-1, DT_INST_PROP(0, num_keys) - 1));
BUILD_ASSERT(DT_INST_PROP_LEN(0, deep_keys) == LITOMNOA_HE_DEEP_SLOTS_MAX, "deep-keys must list 4 slots");
HE_DEEP_KEY_SETTING(0)
HE_DEEP_KEY_SETTING(1)
HE_DEEP_KEY_SETTING(2)
HE_DEEP_KEY_SETTING(3)
ZMK_CUSTOM_SETTING_DEFINE(litomnoa_he_deep_setting, HE_SETTINGS_SUBSYSTEM_ID, "deep_threshold",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(DT_INST_PROP(0, deep_threshold)),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_SECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(LITOMNOA_HE_PRESS_MIN + LITOMNOA_HE_MIN_HYSTERESIS, 255));
ZMK_CUSTOM_SETTING_DEFINE(litomnoa_he_deep_hold_setting, HE_SETTINGS_SUBSYSTEM_ID, "deep_hold_ms",
                          ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32,
                          ZMK_CUSTOM_SETTING_VALUE_INT32(DT_INST_PROP(0, deep_hold_ms)),
                          ZMK_CUSTOM_SETTING_CONFIDENTIALITY_RPC_PUBLIC,
                          ZMK_CUSTOM_SETTING_PERMISSION_UNSECURE,
                          ZMK_CUSTOM_SETTING_PERMISSION_SECURE,
                          ZMK_CUSTOM_SETTING_RANGE_INT32(100, 2000));
#endif

static int32_t read_or(const char *key, int32_t fallback) {
    struct zmk_custom_setting_value v;
    if (zmk_custom_setting_read_by_key(HE_SETTINGS_SUBSYSTEM_ID, key, &v) != 0 ||
        v.type != ZMK_CUSTOM_SETTING_VALUE_TYPE_INT32) {
        return fallback;
    }
    return v.int32_value;
}

static void apply(void) {
    int32_t press = read_or("press_threshold", DT_INST_PROP(0, press_threshold));
    int32_t release = read_or("release_threshold", DT_INST_PROP(0, release_threshold));
    press = CLAMP(press, LITOMNOA_HE_PRESS_MIN, LITOMNOA_HE_PRESS_MAX);
    if (release + LITOMNOA_HE_MIN_HYSTERESIS > press) {
        /* Keep a usable hysteresis instead of ignoring the user's press value. */
        LOG_WRN("HE release %d too close to press %d; using %d", release, press,
                press - LITOMNOA_HE_MIN_HYSTERESIS);
        release = press - LITOMNOA_HE_MIN_HYSTERESIS;
    }
    release = MAX(release, LITOMNOA_HE_RELEASE_MIN);
    (void)litomnoa_he_set_thresholds((uint8_t)press, (uint8_t)release);
#if HE_HAS_DEEP
    int32_t deep = read_or("deep_threshold", DT_INST_PROP(0, deep_threshold));
    int32_t hold = read_or("deep_hold_ms", DT_INST_PROP(0, deep_hold_ms));
    /* The deep point must stay below the bottom and past the press point (the driver also keeps press + 10). */
    deep = CLAMP(deep, press + LITOMNOA_HE_MIN_HYSTERESIS, 255);
    hold = CLAMP(hold, 100, 2000);
    litomnoa_he_set_deep((uint8_t)deep, (uint16_t)hold);
    static const char *const names[LITOMNOA_HE_DEEP_SLOTS_MAX] = {"deep_key_0", "deep_key_1", "deep_key_2",
                                                                  "deep_key_3"};
    static const int8_t defaults[LITOMNOA_HE_DEEP_SLOTS_MAX] = {HE_DEEP_KEY_DEFAULT(0), HE_DEEP_KEY_DEFAULT(1),
                                                                HE_DEEP_KEY_DEFAULT(2), HE_DEEP_KEY_DEFAULT(3)};
    int8_t keys[LITOMNOA_HE_DEEP_SLOTS_MAX];
    for (int i = 0; i < LITOMNOA_HE_DEEP_SLOTS_MAX; i++) {
        int32_t k = read_or(names[i], defaults[i]);
        keys[i] = (int8_t)((k >= 0 && k < DT_INST_PROP(0, num_keys)) ? k : -1);
    }
    /* Only when the list changed: re-mapping releases held deep keys. */
    static int8_t last[LITOMNOA_HE_DEEP_SLOTS_MAX] = {-2, -2, -2, -2};
    if (memcmp(last, keys, sizeof(keys)) != 0) {
        memcpy(last, keys, sizeof(keys));
        litomnoa_he_set_deep_keys(keys);
    }
#endif
}

static int he_settings_listener(const zmk_event_t *eh) {
    if (as_zmk_custom_settings_initialized(eh) != NULL) {
        apply();
        return ZMK_EV_EVENT_BUBBLE;
    }
    const struct zmk_custom_setting_changed *ev = as_zmk_custom_setting_changed(eh);
    if (ev && ev->setting &&
        strncmp(ev->setting->custom_subsystem_id, HE_SETTINGS_SUBSYSTEM_ID,
                CONFIG_ZMK_CUSTOM_SETTINGS_CUSTOM_SUBSYSTEM_ID_MAX_LEN) == 0) {
        apply();
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(litomnoa_he_settings, he_settings_listener);
ZMK_SUBSCRIPTION(litomnoa_he_settings, zmk_custom_setting_changed);
ZMK_SUBSCRIPTION(litomnoa_he_settings, zmk_custom_settings_initialized);
