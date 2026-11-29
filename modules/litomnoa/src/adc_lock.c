/* SPDX-License-Identifier: MIT */
#include <zephyr/kernel.h>
/* Own the ADC for a whole frame, so a battery conversion cannot extend the
 * SLEEP=L interval. No channel configuration changes while sampling. */
K_MUTEX_DEFINE(litomnoa_adc_lock);
