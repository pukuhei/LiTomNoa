/* SPDX-License-Identifier: MIT
 * Live key depth for the browser meter (decision 215).
 */
#pragma once
#include <stdint.h>

#define LITOMNOA_HE_DEPTH_MAX_KEYS 32

/* Copies the current depth (0..255, same scale as the thresholds) of up to `max` keys and
 * the pressed state as a bitmask. Returns the number of keys, or a negative errno. */
int litomnoa_he_depth_snapshot(uint8_t *depth, uint8_t max, uint32_t *pressed);

/* Keep the key scan at the active rate (not the idle rate) for `ms` from now, so the meter
 * moves smoothly even while no key crosses a threshold. */
void litomnoa_he_depth_keep_fast(uint32_t ms);

/* Decision 220: keep the scan at the active rate for at least `ms` from now (only extends), and
 * scan at once if it was at the idle rate. Used when the other half or the trackball is in use. */
void litomnoa_he_keep_fast_at_least(uint32_t ms);

/* Decision 245: the other half is in use ("hwk"): for at least `ms`, scan at peer-scan-period-ms instead of
 * the idle rate (scan at once if it was at the idle rate). This half's own keys still switch to the active rate. */
void litomnoa_he_keep_peer_rate_at_least(uint32_t ms);

/* Decision 229: decide any undecided deep-press key of this half as a light press now (it is sent through
 * the kscan callback). Returns true if one was sent. */
#include <stdbool.h>
bool litomnoa_he_deep_decide_light(void);

/* Debug only (CONFIG_LITOMNOA_HE_TRACE): timing trace, src/he_trace.c. */
void litomnoa_he_trace_key(char what, uint8_t key, bool pressed, uint8_t distance, int64_t since, bool idle);
void litomnoa_he_trace_wake(bool sent);
