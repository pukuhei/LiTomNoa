/* SPDX-License-Identifier: MIT
 * Decision 237: the rest (released voltage, position 0) of every key can be re-measured at run time
 * ("Initialize" on the settings page). The devicetree rest-mv stays the built-in value; src/he_rest.c
 * measures, saves and restores the run-time values through these calls.
 */
#pragma once
#include <stdint.h>
#include "he_rest_calc.h"

/* Largest half that can be initialized (the split relay result carries this many keys in 240 bytes). */
#define LITOMNOA_HE_REST_MAX_KEYS 22

/* Number of HE keys on this half. */
uint8_t litomnoa_he_rest_keys(void);

/* Copies the rest in use, the bottom and the built-in (devicetree) rest of up to `max` keys (any may be NULL). */
void litomnoa_he_rest_get(uint16_t *rest, uint16_t *bottom, uint16_t *builtin, uint8_t max);

/* Uses `rest` for the first `n` keys. A value the driver would not accept (see he_rest_valid) falls back to
 * the built-in value of that key. Returns how many keys now differ from the built-in values. */
int litomnoa_he_rest_set(const uint16_t *rest, uint8_t n);

/* he_rest_hash() of the built-in calibration of this half. */
uint32_t litomnoa_he_rest_builtin_hash(void);

/* Collects the raw voltage of every key over the next `frames` good scan frames (the scan is kept at its
 * active rate meanwhile). -EBUSY if a collection is already running. */
int litomnoa_he_rest_sample_begin(uint16_t frames);

/* 1 = done, the samples are copied to acc[0..max-1] and the collection is over; 0 = still running;
 * -EAGAIN = nothing is running. */
int litomnoa_he_rest_sample_take(struct he_rest_acc *acc, uint8_t max);

/* Stops a collection without results (timeout). Returns the frames it had collected. */
uint16_t litomnoa_he_rest_sample_cancel(void);
