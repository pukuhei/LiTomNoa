/* SPDX-License-Identifier: MIT
 * Decision 236: show the left cell on the left OLED, in the empty middle row right of the cat
 * (tom-oled's peripheral screen: x 68..127, between "CONN OK" and the mode/layer row).
 * Every 2 s it alternates between the stage (FULL / HALF / LOW / SWAP) and the smoothed voltage
 * ("1324mV"), so the stage edges can be set from real readings. "BAT --" = no reading yet,
 * "BATERR" = the last reading failed.
 * The label is added to the loaded screen from the display work queue, without changing tom-oled.
 */
#include <zephyr/kernel.h>
#include <lvgl.h>
#include <zmk/display.h>

#include "litomnoa_battery.h"

#define BATTERY_OLED_X 68
#define BATTERY_OLED_WIDTH 60
#define BATTERY_OLED_PERIOD_MS 2000

static const char *const stage_names[] = {"FULL", "HALF", "LOW", "SWAP"};
static lv_obj_t *label;
static bool show_mv;

static void refresh(lv_timer_t *timer) {
    ARG_UNUSED(timer);
    struct litomnoa_battery_status s = litomnoa_battery_status_get();
    if (s.state == LITOMNOA_BATTERY_NONE) {
        lv_label_set_text(label, "BAT --");
    } else if (s.state == LITOMNOA_BATTERY_ERROR) {
        lv_label_set_text(label, "BATERR");
    } else if (show_mv) {
        lv_label_set_text_fmt(label, "%umV", s.mv);
    } else {
        lv_label_set_text(label, s.stage < ARRAY_SIZE(stage_names) ? stage_names[s.stage] : "?");
    }
    show_mv = !show_mv;
}

static void create(struct k_work *work) {
    ARG_UNUSED(work);
    lv_obj_t *screen = lv_scr_act();
    if (screen == NULL || label != NULL) return;
    label = lv_label_create(screen);
    lv_obj_set_width(label, BATTERY_OLED_WIDTH);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, BATTERY_OLED_X, 0);
    refresh(NULL);
    lv_timer_create(refresh, BATTERY_OLED_PERIOD_MS, NULL);
}
static K_WORK_DEFINE(create_work, create);

/* main() starts the display after SYS_INIT; wait until the status screen is loaded. */
static void wait_display(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(wait_work, wait_display);
static int tries;
static void wait_display(struct k_work *work) {
    ARG_UNUSED(work);
    if (zmk_display_is_initialized()) {
        /* queued behind the display's own init work, so the screen is loaded by then */
        k_work_submit_to_queue(zmk_display_work_q(), &create_work);
    } else if (++tries < 60) {
        k_work_schedule(&wait_work, K_MSEC(500));
    }
}

static int battery_oled_init(void) {
    k_work_schedule(&wait_work, K_MSEC(500));
    return 0;
}
SYS_INIT(battery_oled_init, APPLICATION, 99);
