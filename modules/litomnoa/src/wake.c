/* SPDX-License-Identifier: MIT
 * EC12 A/B: arm the opposite physical level at sleep entry (decision 023).
 * PMW3610 has no PM hook in the pinned driver; keep it powered in rest mode.
 * Disable run-time GPIOTE triggers and program System OFF SENSE directly so
 * an ISR cannot consume/disable the wake source before sys_poweroff().
 */
#define DT_DRV_COMPAT litomnoa_wake
#include <errno.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/pm/device.h>
#include <hal/nrf_gpio.h>
#define SPEC(node, prop, idx) GPIO_DT_SPEC_GET_BY_IDX(node, prop, idx),
static const struct gpio_dt_spec enc[] = {
    DT_INST_FOREACH_PROP_ELEM(0, encoder_gpios, SPEC)};
#if DT_INST_NODE_HAS_PROP(0, motion_gpios)
static const struct gpio_dt_spec motion = GPIO_DT_SPEC_INST_GET(0, motion_gpios);
#endif
static uint32_t pin_number(const struct gpio_dt_spec *pin) {
    return pin->pin + (pin->port == DEVICE_DT_GET(DT_NODELABEL(gpio1)) ? 32 : 0);
}
static int restore(void) {
    int first = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(enc); i++) {
        nrf_gpio_cfg_sense_set(pin_number(&enc[i]), NRF_GPIO_PIN_NOSENSE);
        nrf_gpio_pin_latch_clear(pin_number(&enc[i]));
        int err = gpio_pin_interrupt_configure_dt(&enc[i], GPIO_INT_EDGE_BOTH);
        if (err && !first) first = err;
    }
#if DT_INST_NODE_HAS_PROP(0, motion_gpios)
    nrf_gpio_cfg_sense_set(pin_number(&motion), NRF_GPIO_PIN_NOSENSE);
    nrf_gpio_pin_latch_clear(pin_number(&motion));
    int err = gpio_pin_interrupt_configure_dt(&motion, GPIO_INT_LEVEL_ACTIVE);
    if (err && !first) first = err;
#endif
    return first;
}
static int action(const struct device *dev, enum pm_device_action action) {
    if (action == PM_DEVICE_ACTION_RESUME) return restore();
    if (action != PM_DEVICE_ACTION_SUSPEND) return -ENOTSUP;
    int err;
    for (unsigned i = 0; i < ARRAY_SIZE(enc); i++) {
        err = gpio_pin_interrupt_configure_dt(&enc[i], GPIO_INT_DISABLE);
        if (err) goto fail;
        int level = gpio_pin_get_raw(enc[i].port, enc[i].pin);
        if (level < 0) { err = level; goto fail; }
        nrf_gpio_pin_latch_clear(pin_number(&enc[i]));
        nrf_gpio_cfg_sense_set(pin_number(&enc[i]),
            level ? NRF_GPIO_PIN_SENSE_LOW : NRF_GPIO_PIN_SENSE_HIGH);
    }
#if DT_INST_NODE_HAS_PROP(0, motion_gpios)
    err = gpio_pin_interrupt_configure_dt(&motion, GPIO_INT_DISABLE);
    if (err) goto fail;
    nrf_gpio_pin_latch_clear(pin_number(&motion));
    nrf_gpio_cfg_sense_set(pin_number(&motion), NRF_GPIO_PIN_SENSE_LOW);
    if (gpio_pin_get_raw(motion.port, motion.pin) != 1) { err = -EBUSY; goto fail; }
#endif
    return 0;
fail:
    restore();
    return err;
}
static int init(const struct device *dev) {
    for (unsigned i = 0; i < ARRAY_SIZE(enc); i++)
        if (!gpio_is_ready_dt(&enc[i])) return -ENODEV;
#if DT_INST_NODE_HAS_PROP(0, motion_gpios)
    if (!gpio_is_ready_dt(&motion)) return -ENODEV;
#endif
    return 0;
}
PM_DEVICE_DT_INST_DEFINE(0, action);
/* Earlier init => later suspend: run after the input drivers when sleeping. */
DEVICE_DT_INST_DEFINE(0, init, PM_DEVICE_DT_INST_GET(0), NULL, NULL,
                      POST_KERNEL, 50, NULL);
