/* SPDX-License-Identifier: MIT
 * Decisions 220 / 245: which scan period, and whether a sample is taken raw (no EMA).
 * Pure C so the host test runs the same code.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* own_idle: this half's keys quiet for idle-enter-ms; fast: a meter / Initialize keeps the active rate;
 * peer: the other half is in use ("hwk"). */
static inline uint32_t he_scan_period(bool own_idle, bool fast, bool peer, uint32_t active_ms, uint32_t peer_ms,
                                      uint32_t idle_ms) {
    if (!own_idle || fast) return active_ms;
    return peer ? peer_ms : idle_ms;
}

/* Below the active rate the samples are taken raw, so a fast press is not halved by the EMA (2026-11-21);
 * a candidate key makes the half active, and the debounce confirms it at the active rate. */
static inline bool he_scan_raw(bool own_idle, bool fast) { return own_idle && !fast; }
