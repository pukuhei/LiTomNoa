/* SPDX-License-Identifier: MIT
 * 調査用だけ（CONFIG_LITOMNOA_DEBUG_FAULT）。通常版には入れない。2026-11-20、トラックボールで止まる件。
 * - 致命的なエラー：理由・PC・LR・スレッド名を再起動しても消えないRAMに残して再起動する。
 * - 止まり（優先度の高いスレッドが回り続ける）：システムワークキューと低い優先度のスレッドの心拍が
 *   2秒止まったら、タイマーの割り込みから、そのとき動いていたスレッドの名前と、スタックに積まれたPC・LRを
 *   残して再起動する。割り込みごと止まっているなら、これも動かない（止まったままなら、それが手がかり）。
 * - 起動したら、残っていた記録を3秒ごとに60秒間ログに出す。
 */
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/fatal.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/logging/log.h>
#include <cmsis_core.h>

LOG_MODULE_REGISTER(litomnoa_fault, LOG_LEVEL_INF);

#define REC_MAGIC 0x4C4E4631u /* "LNF1" */
struct fault_rec {
    uint32_t magic;
    uint32_t kind; /* 1 = fatal, 2 = stall */
    uint32_t reason;
    uint32_t pc, lr;
    uint32_t uptime_ms;
    uint32_t wq_age_ms, low_age_ms;
    uint32_t count;
    char thread[24];
};
static __noinit struct fault_rec rec;
static struct fault_rec shown;

static void save(uint32_t kind, uint32_t reason, uint32_t pc, uint32_t lr, uint32_t wq_age,
                 uint32_t low_age) {
    uint32_t count = rec.magic == REC_MAGIC ? rec.count + 1 : 1;
    rec.kind = kind;
    rec.reason = reason;
    rec.pc = pc;
    rec.lr = lr;
    rec.uptime_ms = k_uptime_get_32();
    rec.wq_age_ms = wq_age;
    rec.low_age_ms = low_age;
    rec.count = count;
    const char *name = k_thread_name_get(k_current_get());
    memset(rec.thread, 0, sizeof(rec.thread));
    strncpy(rec.thread, name ? name : "?", sizeof(rec.thread) - 1);
    rec.magic = REC_MAGIC;
}

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf) {
    save(1, reason, esf ? esf->basic.pc : 0, esf ? esf->basic.lr : 0, 0, 0);
    sys_reboot(SYS_REBOOT_WARM);
    CODE_UNREACHABLE;
}

static volatile uint32_t wq_beat, low_beat;
static void wq_beat_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(wq_beat_work, wq_beat_fn);
static void wq_beat_fn(struct k_work *work) {
    wq_beat = k_uptime_get_32();
    k_work_reschedule(&wq_beat_work, K_MSEC(200));
}

static void low_thread_fn(void *a, void *b, void *c) {
    while (1) {
        low_beat = k_uptime_get_32();
        k_msleep(200);
    }
}
K_THREAD_DEFINE(litomnoa_low_beat, 512, low_thread_fn, NULL, NULL, NULL, 14, 0, 1000);

static void check_fn(struct k_timer *t) {
    uint32_t now = k_uptime_get_32();
    if (now < 5000) return;
    uint32_t wq_age = now - wq_beat, low_age = now - low_beat;
    if (wq_age < 2000 && low_age < 2000) return;
    /* In this ISR, PSP still points at the interrupted thread's exception frame. */
    uint32_t *psp = (uint32_t *)__get_PSP();
    save(2, 0, psp ? psp[6] : 0, psp ? psp[5] : 0, wq_age, low_age);
    sys_reboot(SYS_REBOOT_WARM);
}
static K_TIMER_DEFINE(check_timer, check_fn, NULL);

static void report_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(report_work, report_fn);
static int reports;
static void report_fn(struct k_work *work) {
    if (shown.magic == REC_MAGIC) {
        LOG_ERR("LNF kind=%u reason=%u pc=0x%08x lr=0x%08x thread=%s uptime=%u wq_age=%u low_age=%u count=%u",
                shown.kind, shown.reason, shown.pc, shown.lr, shown.thread, shown.uptime_ms,
                shown.wq_age_ms, shown.low_age_ms, shown.count);
    } else {
        LOG_INF("LNF no previous fault record");
    }
    if (++reports < 20) k_work_reschedule(&report_work, K_SECONDS(3));
}

static int debug_fault_init(void) {
    if (rec.magic == REC_MAGIC) {
        shown = rec;
    }
    rec.magic = 0;
    wq_beat = low_beat = k_uptime_get_32();
    k_work_reschedule(&wq_beat_work, K_MSEC(200));
    k_timer_start(&check_timer, K_MSEC(500), K_MSEC(500));
    k_work_reschedule(&report_work, K_SECONDS(3));
    return 0;
}
SYS_INIT(debug_fault_init, APPLICATION, 99);
