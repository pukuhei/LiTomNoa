/* SPDX-License-Identifier: MIT
 * Decision 242: count what the cell has given, from time and current, instead of reading it from the voltage.
 *
 * The left cell is a 1.5 V lithium AAA (600 mAh): its regulator keeps 1.5 V until it is empty and then cuts
 * off, so the voltage says nothing about what is left (2026-12-01: the left OLED read about 1488 mV until the
 * cell died). So the half counts its own use on the 3.3 V side:
 *   awake time x base current + key-sensor on time x scan current + OLED on time x OLED current
 *   + a fixed amount for each System OFF (the clock stops there, so its length is unknown),
 * and takes it from the usable charge (cell mAh x cell V x boost efficiency / 3.3 V).
 * The currents are estimates (decision 242, `count-*` in litomnoa.dtsi) to be tuned from measurements.
 *
 * Pure C (no Zephyr) so the host test runs this same code.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LITOMNOA_COUNT_STAGES_MAX 8

struct litomnoa_count_cfg {
    uint32_t usable_uah;    /* on the 3.3 V side */
    uint32_t base_ua;       /* always while awake: CPU idle, BLE link, boost quiescent */
    uint32_t scan_ua;       /* extra while the key sensors are awake during a frame */
    uint32_t oled_ua;       /* extra while the OLED is lit (ZMK ACTIVE) */
    uint32_t off_uah;       /* added once per wake from System OFF */
    const uint8_t *edges;   /* lower edges (remaining %) of FULL, HALF, LOW ... (descending) */
    uint8_t n_edges;
};

struct litomnoa_count {
    uint32_t used_uah;      /* what has been taken from the cell, 3.3 V side */
    uint64_t frac_uams;     /* below 1 uAh, in uA x ms (3 600 000 per uAh) */
};

#define LITOMNOA_UAMS_PER_UAH 3600000ULL

/* usable charge on the 3.3 V side from the cell rating. */
static inline uint32_t litomnoa_count_usable_uah(uint32_t cell_mah, uint32_t cell_mv, uint32_t eff_pct) {
    return (uint32_t)((uint64_t)cell_mah * 1000U * cell_mv * eff_pct / 100U / 3300U);
}

static inline void litomnoa_count_add_uams(struct litomnoa_count *c, uint64_t uams) {
    c->frac_uams += uams;
    uint64_t whole = c->frac_uams / LITOMNOA_UAMS_PER_UAH;
    c->frac_uams -= whole * LITOMNOA_UAMS_PER_UAH;
    uint64_t used = (uint64_t)c->used_uah + whole;
    c->used_uah = used > UINT32_MAX ? UINT32_MAX : (uint32_t)used;
}

/* One step: awake_ms of wall time, scan_us of key-sensor on time, oled_ms with the OLED lit. */
static inline void litomnoa_count_add(struct litomnoa_count *c, const struct litomnoa_count_cfg *cfg,
                                      uint32_t awake_ms, uint32_t scan_us, uint32_t oled_ms) {
    uint64_t uams = (uint64_t)cfg->base_ua * awake_ms + (uint64_t)cfg->scan_ua * scan_us / 1000U +
                    (uint64_t)cfg->oled_ua * oled_ms;
    litomnoa_count_add_uams(c, uams);
}

static inline void litomnoa_count_wake_from_off(struct litomnoa_count *c, const struct litomnoa_count_cfg *cfg) {
    litomnoa_count_add_uams(c, (uint64_t)cfg->off_uah * LITOMNOA_UAMS_PER_UAH);
}

/* Remaining 0..100 %. */
static inline uint8_t litomnoa_count_remaining_pct(const struct litomnoa_count *c,
                                                   const struct litomnoa_count_cfg *cfg) {
    if (cfg->usable_uah == 0 || c->used_uah >= cfg->usable_uah) return 0;
    uint32_t left = cfg->usable_uah - c->used_uah;
    /* round up, so 100 % only before anything is used and 0 % only when nothing is left */
    return (uint8_t)(((uint64_t)left * 100U + cfg->usable_uah - 1U) / cfg->usable_uah);
}

/* "This cell has pct % left" (pct 100 = a full cell was put in). */
static inline void litomnoa_count_set_remaining(struct litomnoa_count *c, const struct litomnoa_count_cfg *cfg,
                                                uint8_t pct) {
    if (pct > 100) pct = 100;
    c->used_uah = cfg->usable_uah - (uint32_t)((uint64_t)cfg->usable_uah * pct / 100U);
    c->frac_uams = 0;
}

/* Decision 242 (2026-12-02): the battery level sent (BAS: the right OLED, the PC) and shown on the left OLED is the counted
 * remaining percentage itself, so every screen shows the same number. 0 is sent as 1: a level of 0 hides the
 * half's row on the right OLED (tom-oled), which means "not connected", and the count is an estimate. */
static inline uint8_t litomnoa_count_level(uint8_t pct) { return pct == 0 ? 1 : (pct > 100 ? 100 : pct); }

/* Stage 0 (FULL) .. n_edges (SWAP) for a remaining percentage. */
static inline uint8_t litomnoa_count_stage(uint8_t pct, const struct litomnoa_count_cfg *cfg) {
    for (uint8_t i = 0; i < cfg->n_edges; i++) {
        if (pct >= cfg->edges[i]) return i;
    }
    return cfg->n_edges;
}

/* Save to flash only after this much more use (a fraction of the usable charge), plus on sleep. */
static inline bool litomnoa_count_should_save(uint32_t used_uah, uint32_t saved_uah, uint32_t usable_uah) {
    uint32_t step = usable_uah / 100U;
    if (step == 0) step = 1;
    return used_uah < saved_uah || used_uah - saved_uah >= step;
}

/* Reset cause (Zephyr hwinfo flags, passed in as booleans): a boot after the power was off (power switch,
 * cell taken out or put in) and not a wake from System OFF, a software reset (flashing, &sys_reset), the
 * reset pin, a watchdog, a CPU lockup or a debugger. */
static inline bool litomnoa_count_is_power_on(bool low_power_wake, bool software, bool pin, bool watchdog,
                                              bool lockup, bool debug) {
    return !(low_power_wake || software || pin || watchdog || lockup || debug);
}

#define LITOMNOA_COUNT_NONE UINT32_MAX /* nothing saved yet */

/* Where a boot starts. from_flash = the saved used charge (LITOMNOA_COUNT_NONE if none). Returns true when the
 * count starts over at 100 % (nothing saved, or a power-on with reset_on_power_on): then save it at once. */
static inline bool litomnoa_count_boot(struct litomnoa_count *c, const struct litomnoa_count_cfg *cfg,
                                       uint32_t from_flash, bool power_on, bool reset_on_power_on,
                                       bool low_power_wake) {
    if (from_flash == LITOMNOA_COUNT_NONE || (power_on && reset_on_power_on)) {
        litomnoa_count_set_remaining(c, cfg, 100);
        return true;
    }
    c->used_uah = from_flash;
    c->frac_uams = 0;
    if (low_power_wake) litomnoa_count_wake_from_off(c, cfg);
    return false;
}
