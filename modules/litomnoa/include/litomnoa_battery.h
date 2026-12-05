/* SPDX-License-Identifier: MIT
 * Decision 236: the cell's state for the left OLED (battery.c fills it, battery_oled.c shows it).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum {
    LITOMNOA_BATTERY_NONE = 0,  /* no reading yet */
    LITOMNOA_BATTERY_OK = 1,    /* mv = smoothed cell voltage, stage = 0 (FULL) .. 3 (SWAP) */
    LITOMNOA_BATTERY_ERROR = 2, /* the last reading failed (mv = what was read, often 0) */
};

struct litomnoa_battery_status {
    uint16_t mv;
    uint8_t stage;
    uint8_t state;
};

struct litomnoa_battery_status litomnoa_battery_status_get(void);

/* Decision 242: what kind of cell, and so how its level is found. */
enum {
    LITOMNOA_CHEMISTRY_LITHIUM_1V5 = 0, /* flat 1.5 V until empty: count use from time and current */
    LITOMNOA_CHEMISTRY_NIMH = 1,        /* 1.2 V Ni-MH: stages from the voltage (decision 236) */
};

/* Decision 242 (battery_count.c). Without CONFIG_LITOMNOA_BATTERY_COUNT the half always uses the voltage. */
bool litomnoa_battery_counting(void);
bool litomnoa_battery_count_ready(void);
/* Stage 0 (FULL) .. 3 (SWAP) of the counted remaining charge; *pct_out = remaining 0..100 %. */
uint8_t litomnoa_battery_count_get(uint8_t *pct_out);
void litomnoa_battery_set_remaining(uint8_t pct);
void litomnoa_battery_set_capacity_mah(uint32_t mah);
void litomnoa_battery_set_chemistry(uint8_t value);

/* For the left OLED: remaining % from the count, 255 = not counting. */
uint8_t litomnoa_battery_count_pct_shown(void);
