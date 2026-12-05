/* SPDX-License-Identifier: MIT
 * Decision 246: per-key deep scale ("normal bottom = 220") and the keystroke measurement behind it.
 * The driver (kscan_adc_mux.c) judges the deep press; src/he_rest.c measures, saves and restores through these.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "he_deep_calc.h"

/* Normal bottom (mV, 0 = not measured) of up to `max` keys. */
void litomnoa_he_deep_normal_get(uint16_t *normal, uint8_t max);
/* Uses `normal` for the first `n` keys (NULL = none measured). Returns the number of measured keys. */
int litomnoa_he_deep_normal_set(const uint16_t *normal, uint8_t n);
/* Starts measuring `key`: it stops sending to the host and every keystroke's lowest voltage is kept, until
 * litomnoa_he_peak_take(stop) or `ttl_ms` without a take. Restarting clears the keystrokes. */
int litomnoa_he_peak_begin(uint8_t key, uint32_t ttl_ms);
/* Copies the keystrokes so far; returns their number, or -EAGAIN when nothing is measured. `stop` ends the
 * measurement, otherwise it is kept alive for another `ttl_ms`. */
int litomnoa_he_peak_take(uint16_t *peaks, uint8_t max, uint8_t *key, bool stop, uint32_t ttl_ms);
