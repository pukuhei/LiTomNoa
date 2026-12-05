/*
 * Copyright (c) 2020 The ZMK Contributors
 *
 * LiTomNoa: no BURST, 40 us acquisition, eight-sample software average.
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT litomnoa_battery_voltage_divider

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

#include "battery_common.h"
#include "litomnoa_adc.h"
#include "litomnoa_battery.h"
#include "litomnoa_battery_count.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

struct io_channel_config {
    uint8_t channel;
};

struct bvd_config {
    struct io_channel_config io_channel;
    struct gpio_dt_spec power;
    uint32_t output_ohm;
    uint32_t full_ohm;
    const int16_t *stage_mv;    /* lower edges of FULL, HALF, LOW (descending) */
    uint8_t stage_mv_size;
    const uint8_t *stage_level; /* level sent for FULL, HALF, LOW, SWAP */
};

struct bvd_data {
    const struct device *adc;
    struct adc_channel_cfg acc;
    struct adc_sequence as;
    struct battery_value value;
};

/* Decision 231: Ni-MH cells sit on a flat 1.2-1.3 V for most of their charge, and the cell voltage dips with
 * the radio and OLED load, so a single reading jumped around. The reading is smoothed (about 1/4 of each new
 * 60 s sample) and the gauge only goes down; it goes up again only when the smoothed voltage rises clearly
 * (a fresh or recharged cell).
 * Decision 236: the gauge is a stage (FULL / HALF / LOW / SWAP, edges in the devicetree `stage-mv`), not a
 * percentage; the battery level sent is that stage's `stage-level`. */
#define GAUGE_RISE_MV 80
/* Decision 235: the left stayed at 100 % for a whole cell (2026-11-28). A reading outside this range is not
 * a cell (open input, no battery), and is handled like a failed reading. */
#define GAUGE_VALID_MIN_MV 500
#define GAUGE_VALID_MAX_MV 2500
/* After this many failed readings in a row, report 0 instead of the last value (so a dead gauge cannot
 * look like a full cell). Before the first good reading, a failure reports 0 at once. */
#define GAUGE_FAIL_REPORT 5
#define GAUGE_NONE 255
K_MUTEX_DEFINE(gauge_lock);
static int32_t gauge_mv_x4; /* smoothed cell voltage x4 (0 = no reading yet) */
static uint16_t gauge_low_mv; /* smoothed voltage when the shown stage last went down */
static uint8_t gauge_stage = GAUGE_NONE; /* 0 = FULL .. n = SWAP */
static bool gauge_good; /* at least one good reading since boot */
static uint8_t gauge_failures;

/* Decision 236: what the left OLED shows (litomnoa_battery.h). mv | stage << 16 | state << 24. */
static atomic_t gauge_status;
static void publish(uint16_t mv, uint8_t stage, uint8_t state) {
    atomic_set(&gauge_status, (atomic_val_t)((uint32_t)mv | (uint32_t)stage << 16 | (uint32_t)state << 24));
}
struct litomnoa_battery_status litomnoa_battery_status_get(void) {
    uint32_t v = (uint32_t)atomic_get(&gauge_status);
    return (struct litomnoa_battery_status){
        .mv = v & 0xffff, .stage = (v >> 16) & 0xff, .state = (v >> 24) & 0xff};
}

/* Decision 242: the counted remaining % for the left OLED, 255 = not counting (voltage stages). */
static atomic_t count_pct_shown = ATOMIC_INIT(255);
uint8_t litomnoa_battery_count_pct_shown(void) { return (uint8_t)atomic_get(&count_pct_shown); }

static uint8_t stage_of(uint16_t mv, const int16_t *edges, uint8_t n) {
    for (uint8_t i = 0; i < n; i++) {
        if (mv >= edges[i]) return i;
    }
    return n;
}

/* Decision 235 (d): the shown stage survives a reboot (every wake from System OFF is a reboot), so a rested
 * cell does not start over at FULL each morning. Saved when the shown stage changes. Key "s" (decision 236);
 * the old percentage key "g" is ignored. */
struct gauge_saved {
    uint8_t stage;
    uint16_t low_mv;
} __packed;
static struct gauge_saved saved_pending = {.stage = GAUGE_NONE};

static void gauge_save(uint8_t stage, uint16_t low_mv) {
#if IS_ENABLED(CONFIG_SETTINGS)
    struct gauge_saved s = {.stage = stage, .low_mv = low_mv};
    int rc = settings_save_one("noa_bat/s", &s, sizeof(s));
    if (rc) LOG_WRN("Battery gauge save failed: %d", rc);
#endif
}

#if IS_ENABLED(CONFIG_SETTINGS)
static int gauge_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    if (strcmp(name, "s") != 0 || len != sizeof(struct gauge_saved)) return -ENOENT;
    struct gauge_saved s;
    int rc = read_cb(cb_arg, &s, sizeof(s));
    if (rc < 0) return rc;
    if (s.stage == GAUGE_NONE) return 0;
    k_mutex_lock(&gauge_lock, K_FOREVER);
    saved_pending = s; /* merged at the next reading (it may come before or after settings_load) */
    k_mutex_unlock(&gauge_lock);
    return 0;
}
static atomic_t gauge_settings_loaded;
static int gauge_settings_commit(void) {
    atomic_set(&gauge_settings_loaded, 1);
    return 0;
}
SETTINGS_STATIC_HANDLER_DEFINE(noa_bat, "noa_bat", NULL, gauge_settings_set, gauge_settings_commit, NULL);

/* The first reading (battery.c starts it at boot) may come before main() has run settings_load(). Wait for
 * it shortly, so a reboot does not show the rested cell's fresh value (often FULL) for the first minute. */
static void gauge_wait_settings(void) {
    for (int i = 0; i < 100 && !atomic_get(&gauge_settings_loaded); i++) k_sleep(K_MSEC(10));
}
#else
static void gauge_wait_settings(void) {}
#endif

/* Returns the stage (0 = FULL .. n = SWAP); *smooth_out is the smoothed voltage. */
static uint8_t gauge_update(uint16_t mv, const int16_t *edges, uint8_t n, uint16_t *smooth_out) {
    bool save = false;
    if (gauge_stage == GAUGE_NONE) gauge_wait_settings();
    k_mutex_lock(&gauge_lock, K_FOREVER);
    if (gauge_mv_x4 == 0) gauge_mv_x4 = (int32_t)mv * 4;
    else gauge_mv_x4 += (int32_t)mv - gauge_mv_x4 / 4;
    uint16_t smooth = (uint16_t)(gauge_mv_x4 / 4);
    uint8_t stage = stage_of(smooth, edges, n);
    if (saved_pending.stage <= n) {
        /* the stage from before the reboot wins if it is lower; a new cell is caught just below */
        if (gauge_stage == GAUGE_NONE || saved_pending.stage > gauge_stage) {
            gauge_stage = saved_pending.stage;
            gauge_low_mv = saved_pending.low_mv;
        }
        saved_pending.stage = GAUGE_NONE;
    }
    if (gauge_stage == GAUGE_NONE || (smooth > gauge_low_mv + GAUGE_RISE_MV && stage < gauge_stage)) {
        /* first reading, or a new / recharged cell: start over from this reading */
        gauge_mv_x4 = (int32_t)mv * 4;
        smooth = mv;
        gauge_stage = stage_of(smooth, edges, n);
        gauge_low_mv = smooth;
        save = true;
    } else if (stage > gauge_stage) {
        gauge_stage = stage;
        gauge_low_mv = smooth;
        save = true;
    } else if (smooth < gauge_low_mv) {
        gauge_low_mv = smooth;
    }
    uint8_t shown = gauge_stage;
    uint16_t low = gauge_low_mv;
    k_mutex_unlock(&gauge_lock);
    if (save) gauge_save(shown, low);
    *smooth_out = smooth;
    return shown;
}

static int bvd_sample_fetch(const struct device *dev, enum sensor_channel chan) {
    struct bvd_data *drv_data = dev->data;
    const struct bvd_config *drv_cfg = dev->config;
    struct adc_sequence *as = &drv_data->as;

    // Make sure selected channel is supported
    if (chan != SENSOR_CHAN_GAUGE_VOLTAGE && chan != SENSOR_CHAN_GAUGE_STATE_OF_CHARGE &&
        chan != SENSOR_CHAN_ALL) {
        LOG_DBG("Selected channel is not supported: %d.", chan);
        return -ENOTSUP;
    }

    int rc = 0;

#if DT_INST_NODE_HAS_PROP(0, power_gpios)
    // Enable power before sampling
    rc = gpio_pin_set_dt(&drv_cfg->power, 1);

    if (rc != 0) {
        LOG_DBG("Failed to enable ADC power GPIO: %d", rc);
        return rc;
    }

    // wait for any capacitance to charge up
    k_sleep(K_MSEC(10));
#endif // DT_INST_NODE_HAS_PROP(0, power_gpios)

    // Erratum 212: NEVER enable hardware oversampling/BURST. Average in software.
    k_mutex_lock(&litomnoa_adc_lock, K_FOREVER);
    uint32_t sum = 0;
    for (unsigned i = 0; i < 8; i++) {
        rc = adc_read(drv_data->adc, as);
        as->calibrate = false;
        if (rc) break;
        sum += drv_data->value.adc_raw;
    }
    if (!rc) drv_data->value.adc_raw = (sum + 4) / 8;
    k_mutex_unlock(&litomnoa_adc_lock);

    uint16_t millivolts = 0;
    if (rc == 0) {
        int32_t val = MAX(drv_data->value.adc_raw, 0);

        adc_raw_to_millivolts(adc_ref_internal(drv_data->adc), drv_data->acc.gain, as->resolution,
                              &val);

        millivolts = val * (uint64_t)drv_cfg->full_ohm / drv_cfg->output_ohm;
        LOG_DBG("ADC raw %d ~ %d mV => %d mV", drv_data->value.adc_raw, val, millivolts);
        if (millivolts < GAUGE_VALID_MIN_MV || millivolts > GAUGE_VALID_MAX_MV) rc = -ERANGE;
    }

#if IS_ENABLED(CONFIG_LITOMNOA_BATTERY_COUNT)
    if (litomnoa_battery_counting()) {
        /* Decision 242: a 1.5 V lithium cell stays at 1.5 V until it is empty, so the level comes from the
         * count of its use (battery_count.c), not from this reading. The reading is only shown on the OLED. */
        for (int i = 0; i < 100 && !litomnoa_battery_count_ready(); i++) k_sleep(K_MSEC(10));
        uint8_t pct;
        uint8_t stage = litomnoa_battery_count_get(&pct);
        /* Decision 242 (2026-12-02): send the counted percentage itself (not the stage's level), the same number the left
         * OLED shows. */
        uint8_t level = litomnoa_count_level(pct);
        LOG_INF("Battery %u mV (rc %d), counted %u %% left => stage %u, level %u", millivolts, rc, pct, stage,
                level);
        atomic_set(&count_pct_shown, level);
        publish(rc == 0 ? millivolts : 0, stage, LITOMNOA_BATTERY_OK);
        drv_data->value.millivolts = rc == 0 ? millivolts : 0;
        drv_data->value.state_of_charge = level;
        rc = 0;
        goto out;
    }
#endif
    atomic_set(&count_pct_shown, 255);

    if (rc == 0) {
        uint16_t smooth;
        uint8_t stage = gauge_update(millivolts, drv_cfg->stage_mv, drv_cfg->stage_mv_size, &smooth);
        uint8_t level = drv_cfg->stage_level[stage];
        LOG_INF("Battery %u mV (smoothed %u) => stage %u, level %u", millivolts, smooth, stage, level);
        gauge_good = true;
        gauge_failures = 0;
        publish(smooth, stage, LITOMNOA_BATTERY_OK);
        drv_data->value.millivolts = millivolts;
        drv_data->value.state_of_charge = level;
    } else {
        /* Decision 235 (e): a failure used to leave the BAS at Zephyr's initial 100 %. */
        if (gauge_failures < 255) gauge_failures++;
        LOG_WRN("Battery read failed: %d (%u mV, %u in a row)", rc, millivolts, gauge_failures);
        publish(millivolts, GAUGE_NONE, LITOMNOA_BATTERY_ERROR); /* decision 236: the left OLED shows BATERR */
        if (!gauge_good || gauge_failures >= GAUGE_FAIL_REPORT) {
            drv_data->value.millivolts = 0;
            drv_data->value.state_of_charge = 0; /* 0: the central's OLED hides the row */
            rc = 0;
        }
    }

#if IS_ENABLED(CONFIG_LITOMNOA_BATTERY_COUNT)
out:
#endif
#if DT_INST_NODE_HAS_PROP(0, power_gpios)
    // Disable power GPIO if present
    int rc2 = gpio_pin_set_dt(&drv_cfg->power, 0);

    if (rc2 != 0) {
        LOG_DBG("Failed to disable ADC power GPIO: %d", rc2);
        return rc2;
    }
#endif // DT_INST_NODE_HAS_PROP(0, power_gpios)

    return rc;
}

static int bvd_channel_get(const struct device *dev, enum sensor_channel chan,
                           struct sensor_value *val) {
    struct bvd_data *drv_data = dev->data;
    return battery_channel_get(&drv_data->value, chan, val);
}

static const struct sensor_driver_api bvd_api = {
    .sample_fetch = bvd_sample_fetch,
    .channel_get = bvd_channel_get,
};

static int bvd_init(const struct device *dev) {
    struct bvd_data *drv_data = dev->data;
    const struct bvd_config *drv_cfg = dev->config;

    if (!device_is_ready(drv_data->adc)) {
        LOG_ERR("ADC failed to retrieve ADC driver");
        return -ENODEV;
    }

    int rc = 0;

#if DT_INST_NODE_HAS_PROP(0, power_gpios)
    if (!device_is_ready(drv_cfg->power.port)) {
        LOG_ERR("GPIO port for power control is not ready");
        return -ENODEV;
    }
    rc = gpio_pin_configure_dt(&drv_cfg->power, GPIO_OUTPUT_INACTIVE);
    if (rc != 0) {
        LOG_ERR("Failed to control feed %u: %d", drv_cfg->power.pin, rc);
        return rc;
    }
#endif // DT_INST_NODE_HAS_PROP(0, power_gpios)

    drv_data->as = (struct adc_sequence){
        .channels = BIT(drv_cfg->io_channel.channel),
        .buffer = &drv_data->value.adc_raw,
        .buffer_size = sizeof(drv_data->value.adc_raw),
        .oversampling = 0,
        /* Decision 235 (a): calibrate the SAADC offset once, on the first reading (as ZMK's own divider
         * driver does). The fetch loop clears it after the first conversion. */
        .calibrate = true,
    };

#ifdef CONFIG_ADC_NRFX_SAADC
    drv_data->acc = (struct adc_channel_cfg){
        .channel_id = drv_cfg->io_channel.channel,
        .gain = ADC_GAIN_1_6,
        .reference = ADC_REF_INTERNAL,
        .acquisition_time = ADC_ACQ_TIME(ADC_ACQ_TIME_MICROSECONDS, 40),
        .input_positive = SAADC_CH_PSELP_PSELP_AnalogInput0 + drv_cfg->io_channel.channel,
    };

    drv_data->as.resolution = 12;
#else
#error Unsupported ADC
#endif

    rc = adc_channel_setup(drv_data->adc, &drv_data->acc);
    LOG_DBG("AIN%u setup returned %d", drv_cfg->io_channel.channel, rc);

    return rc;
}

static struct bvd_data bvd_data = {.adc = DEVICE_DT_GET(DT_IO_CHANNELS_CTLR(DT_DRV_INST(0)))};
static const int16_t stage_mv[] = DT_INST_PROP(0, stage_mv);
static const uint8_t stage_level[] = DT_INST_PROP(0, stage_level);
BUILD_ASSERT(ARRAY_SIZE(stage_level) == ARRAY_SIZE(stage_mv) + 1,
             "stage-level needs one entry more than stage-mv (decision 236)");
static const struct bvd_config bvd_cfg = {
    .io_channel =
        {
            DT_IO_CHANNELS_INPUT(DT_DRV_INST(0)),
        },
#if DT_INST_NODE_HAS_PROP(0, power_gpios)
    .power = GPIO_DT_SPEC_INST_GET(0, power_gpios),
#endif
    .output_ohm = DT_INST_PROP(0, output_ohms),
    .full_ohm = DT_INST_PROP(0, full_ohms),
    .stage_mv = stage_mv,
    .stage_mv_size = ARRAY_SIZE(stage_mv),
    .stage_level = stage_level,
};

DEVICE_DT_INST_DEFINE(0, &bvd_init, NULL, &bvd_data, &bvd_cfg, POST_KERNEL,
                      CONFIG_SENSOR_INIT_PRIORITY, &bvd_api);
