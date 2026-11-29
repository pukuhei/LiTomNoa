/* SPDX-License-Identifier: MIT
 * Decision 236: the cell's state for the left OLED (battery.c fills it, battery_oled.c shows it).
 */
#pragma once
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
