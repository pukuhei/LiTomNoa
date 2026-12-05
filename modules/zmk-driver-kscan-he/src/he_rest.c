/* SPDX-License-Identifier: MIT
 * Decision 237: "Initialize" from the settings page. Re-measures every key's released voltage and uses it
 * as the key's rest (position 0 of the actuation scale), so the press and release points work again on a
 * switch whose released voltage differs from the built-in calibration (owner, 2026-11-29: another switch
 * had a different released voltage).
 *
 * - The half on USB (the Studio central) registers the custom Studio RPC subsystem "he__rest". The page
 *   sends a Request (source, op); the answer is Accepted at once and the outcome comes as a Result
 *   notification. For source 1 the central passes the request to the peripheral over the split relay
 *   (event "hrc") and turns the peripheral's answer (event "hrr") into the notification.
 * - INIT: the scan collects CONFIG_LITOMNOA_HE_REST_FRAMES good frames (about 0.5 s at the active rate);
 *   each key's new rest = mean - margin (never above its lowest sample), see he_rest_calc.h. A key that
 *   moved, looks held down, cannot be read or would leave too small a span keeps its rest and is reported.
 *   A key stuck "pressed" by a shifted rest looks held down too: the page asks the user and sends `force`.
 * - The rest in use and the one before it are saved (settings "noa_he/r", "noa_he/p") with a fingerprint
 *   of the built-in calibration; a firmware with a different calibration ignores them. UNDO swaps the two,
 *   BUILTIN goes back to the firmware's calibration (the measured one becomes "previous").
 * - The work runs on ZMK's low-priority work queue (never blocks the system work queue or the RPC thread).
 * - Decision 246 (same subsystem and relay): the deep scale of each key. PEAK_START / PEAK_TAKE measure one
 *   key's keystrokes (the key sends nothing meanwhile); the page picks the normal bottom (deepest normal
 *   keystroke) and the hard press (weakest deliberate press) and sends DEEP_SET. Saved as "noa_he/d" (in use)
 *   and "noa_he/e" (before), with the same calibration fingerprint. DEEP_UNDO swaps, DEEP_CLEAR forgets all.
 */
#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zmk/event_manager.h>
#include <zmk/workqueue.h>

#include "litomnoa_he_depth.h"
#include "litomnoa_he_rest.h"
#include "litomnoa_he_deep.h"

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define REST_IS_SPLIT_PERIPHERAL (IS_ENABLED(CONFIG_ZMK_SPLIT) && !IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL))
#define REST_HAS_STUDIO (IS_ENABLED(CONFIG_ZMK_STUDIO) && !REST_IS_SPLIT_PERIPHERAL)
#define REST_HAS_RELAY IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT)
#define MAXK LITOMNOA_HE_REST_MAX_KEYS

enum { OP_GET = 0, OP_INIT = 1, OP_UNDO = 2, OP_BUILTIN = 3,
       OP_DEEP_GET = 4, OP_PEAK_START = 5, OP_PEAK_TAKE = 6, OP_DEEP_SET = 7, OP_DEEP_UNDO = 8, OP_DEEP_CLEAR = 9 };
#define OP_LAST OP_DEEP_CLEAR
enum { CODE_OK = 0, CODE_BUSY = 1, CODE_TIMEOUT = 2, CODE_NO_PREVIOUS = 3, CODE_NO_ANSWER = 4, CODE_INVALID = 5,
       CODE_NOT_MEASURING = 6 };
#define FLAG_HAS_PREVIOUS BIT(0)
#define FLAG_MEASURED BIT(1)
#define FLAG_DEEP_PREVIOUS BIT(2)
#define PEAK_TTL_MS 20000 /* a key being measured goes back to normal 20 s after the page's last take */

/* Central -> peripheral. */
struct zmk_he_rest_cmd {
    uint8_t source;
    uint8_t op;
    uint8_t seq;
    uint8_t force;
    uint16_t margin_mv;
    uint8_t key;        /* decision 246 */
    uint16_t normal_mv; /* decision 246: DEEP_SET */
    uint16_t hard_mv;
};
/* Peripheral -> central (also the local result). 230 bytes, within CONFIG_ZMK_SPLIT_RELAY_EVENT_DATA_LEN 240. */
struct zmk_he_rest_res {
    uint8_t source;
    uint8_t op;
    uint8_t code;
    uint8_t keys;
    uint8_t flags;
    uint8_t seq;
    uint8_t frames;
    uint8_t key; /* decision 246: PEAK_* (fills the padding before margin_mv) */
    uint16_t margin_mv;
    uint16_t rest[MAXK];
    union { /* INIT/UNDO/BUILTIN/GET: previous rest; deep ops: normal bottoms (decision 246) */
        uint16_t previous[MAXK];
        uint16_t deep_normal[MAXK];
    };
    union { /* INIT: released voltage; deep ops: hard presses */
        uint16_t released[MAXK];
        uint16_t deep_hard[MAXK];
    };
    uint16_t bottom[MAXK];
    union {
        struct {
            uint8_t noise[MAXK];
            uint8_t status[MAXK];
        };
        uint16_t peaks[MAXK]; /* PEAK_TAKE */
    };
};
BUILD_ASSERT(sizeof(struct zmk_he_rest_res) <= 240, "relay event data is 240 bytes");
BUILD_ASSERT(HE_DEEP_PEAKS_MAX <= MAXK, "peaks fit the result");
ZMK_EVENT_DECLARE(zmk_he_rest_cmd);
ZMK_EVENT_IMPL(zmk_he_rest_cmd);
ZMK_EVENT_DECLARE(zmk_he_rest_res);
ZMK_EVENT_IMPL(zmk_he_rest_res);

#if REST_HAS_RELAY
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zmk/split/central.h>
#endif
ZMK_RELAY_EVENT_HANDLE(zmk_he_rest_cmd, hrc, source);
ZMK_RELAY_EVENT_HANDLE(zmk_he_rest_res, hrr, source);
ZMK_RELAY_EVENT_CENTRAL_TO_PERIPHERAL(zmk_he_rest_cmd, hrc, source);
ZMK_RELAY_EVENT_PERIPHERAL_TO_CENTRAL(zmk_he_rest_res, hrr, source);
#endif

/* ------------------------------------------------------------------ saved values */
#define SAVED_VERSION 1
/* Naturally aligned, no packed members: 52 bytes (2 bytes of tail padding, always zero from the initializer). */
struct rest_saved {
    uint32_t hash;
    uint8_t version;
    uint8_t keys;
    uint16_t rest[MAXK];
};
BUILD_ASSERT(offsetof(struct rest_saved, rest) == 6, "saved layout");

static K_MUTEX_DEFINE(state_lock);
static uint16_t previous[MAXK];
static bool has_previous;
static bool measured;

static void save(const char *name, const uint16_t *rest) {
    struct rest_saved s = {.version = SAVED_VERSION, .keys = litomnoa_he_rest_keys(),
                           .hash = litomnoa_he_rest_builtin_hash()};
    memcpy(s.rest, rest, sizeof(s.rest));
    int rc = settings_save_one(name, &s, sizeof(s));
    if (rc) LOG_WRN("HE rest save %s failed: %d", name, rc);
}

static int rest_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    bool cur = strcmp(name, "r") == 0, prev = strcmp(name, "p") == 0;
    if ((!cur && !prev) || len != sizeof(struct rest_saved)) return -ENOENT;
    struct rest_saved s;
    int rc = read_cb(cb_arg, &s, sizeof(s));
    if (rc < 0) return rc;
    uint8_t n = litomnoa_he_rest_keys();
    if (s.version != SAVED_VERSION || s.keys != n || s.hash != litomnoa_he_rest_builtin_hash()) {
        LOG_WRN("HE rest %s saved for another calibration; using the built-in values", name);
        return 0;
    }
    k_mutex_lock(&state_lock, K_FOREVER);
    if (cur) {
        measured = litomnoa_he_rest_set(s.rest, n) > 0;
    } else {
        memcpy(previous, s.rest, sizeof(previous));
        has_previous = true;
    }
    k_mutex_unlock(&state_lock);
    return 0;
}
/* Decision 246: the deep bottoms, same fingerprint rule. */
struct deep_saved {
    uint32_t hash;
    uint8_t version;
    uint8_t keys;
    uint16_t normal[MAXK];
    uint16_t hard[MAXK];
};
static uint16_t deep_hard[MAXK];
static uint16_t deep_prev_normal[MAXK], deep_prev_hard[MAXK];
static bool deep_has_previous;

static void deep_save(const char *name, const uint16_t *normal, const uint16_t *hard) {
    struct deep_saved s = {.version = SAVED_VERSION, .keys = litomnoa_he_rest_keys(),
                           .hash = litomnoa_he_rest_builtin_hash()};
    memcpy(s.normal, normal, sizeof(s.normal));
    memcpy(s.hard, hard, sizeof(s.hard));
    int rc = settings_save_one(name, &s, sizeof(s));
    if (rc) LOG_WRN("HE deep save %s failed: %d", name, rc);
}

static int deep_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    bool cur = strcmp(name, "d") == 0;
    if (len != sizeof(struct deep_saved)) return -ENOENT;
    struct deep_saved s;
    int rc = read_cb(cb_arg, &s, sizeof(s));
    if (rc < 0) return rc;
    if (s.version != SAVED_VERSION || s.keys != litomnoa_he_rest_keys() ||
        s.hash != litomnoa_he_rest_builtin_hash()) {
        LOG_WRN("HE deep %s saved for another calibration; not used", name);
        return 0;
    }
    k_mutex_lock(&state_lock, K_FOREVER);
    if (cur) {
        litomnoa_he_deep_normal_set(s.normal, s.keys);
        memcpy(deep_hard, s.hard, sizeof(deep_hard));
    } else {
        memcpy(deep_prev_normal, s.normal, sizeof(deep_prev_normal));
        memcpy(deep_prev_hard, s.hard, sizeof(deep_prev_hard));
        deep_has_previous = true;
    }
    k_mutex_unlock(&state_lock);
    return 0;
}

static int noa_he_settings_set(const char *name, size_t len, settings_read_cb read_cb, void *cb_arg) {
    if (strcmp(name, "d") == 0 || strcmp(name, "e") == 0) return deep_settings_set(name, len, read_cb, cb_arg);
    return rest_settings_set(name, len, read_cb, cb_arg);
}
SETTINGS_STATIC_HANDLER_DEFINE(noa_he, "noa_he", NULL, noa_he_settings_set, NULL, NULL);

/* ------------------------------------------------------------------ the operations (low-priority queue) */
static struct zmk_he_rest_res result; /* guarded by `busy` */
static atomic_t busy;
static struct {
    uint8_t op, seq;
    bool force;
    uint16_t margin_mv;
    uint8_t key;
    uint16_t normal_mv, hard_mv;
    int64_t deadline;
} job;

static void deliver(void);

static void fill_common(void) {
    uint8_t n = litomnoa_he_rest_keys();
    result.keys = n;
    litomnoa_he_rest_get(result.rest, result.bottom, NULL, MAXK);
    result.flags = (has_previous ? FLAG_HAS_PREVIOUS : 0) | (measured ? FLAG_MEASURED : 0) |
                   (deep_has_previous ? FLAG_DEEP_PREVIOUS : 0);
}

/* Decision 246: the deep ops (the INIT-only arrays are reused, see struct zmk_he_rest_res). */
static void run_deep(void) {
    uint8_t n = litomnoa_he_rest_keys();
    uint16_t normal[MAXK] = {0};
    litomnoa_he_deep_normal_get(normal, MAXK);
    if (job.op == OP_PEAK_START) {
        if (job.key >= n || litomnoa_he_peak_begin(job.key, PEAK_TTL_MS)) result.code = CODE_INVALID;
        result.key = job.key;
        litomnoa_he_keep_fast_at_least(PEAK_TTL_MS);
        return;
    }
    if (job.op == OP_PEAK_TAKE) {
        uint8_t key = 255;
        memset(result.peaks, 0, sizeof(result.peaks));
        int got = litomnoa_he_peak_take(result.peaks, HE_DEEP_PEAKS_MAX, &key, job.force, PEAK_TTL_MS);
        if (got < 0) {
            result.code = CODE_NOT_MEASURING;
        } else {
            result.frames = (uint8_t)got;
            result.key = key;
            if (!job.force) litomnoa_he_keep_fast_at_least(PEAK_TTL_MS); /* keystrokes at the active rate */
        }
        return;
    }
    k_mutex_lock(&state_lock, K_FOREVER);
    uint16_t next_normal[MAXK], next_hard[MAXK];
    memcpy(next_normal, normal, sizeof(next_normal));
    memcpy(next_hard, deep_hard, sizeof(next_hard));
    bool change = false;
    if (job.op == OP_DEEP_SET) {
        uint16_t rest[MAXK];
        litomnoa_he_rest_get(rest, NULL, NULL, MAXK);
        if (job.key >= n || (job.normal_mv && !he_deep_normal_valid(job.normal_mv, rest[job.key])) ||
            (job.hard_mv && job.normal_mv && job.hard_mv > job.normal_mv)) {
            result.code = CODE_INVALID;
        } else {
            next_normal[job.key] = job.normal_mv;
            next_hard[job.key] = job.normal_mv ? job.hard_mv : 0;
            change = true;
        }
    } else if (job.op == OP_DEEP_UNDO) {
        if (!deep_has_previous) {
            result.code = CODE_NO_PREVIOUS;
        } else {
            memcpy(next_normal, deep_prev_normal, sizeof(next_normal));
            memcpy(next_hard, deep_prev_hard, sizeof(next_hard));
            change = true;
        }
    } else if (job.op == OP_DEEP_CLEAR) {
        memset(next_normal, 0, sizeof(next_normal));
        memset(next_hard, 0, sizeof(next_hard));
        change = true;
    }
    if (change) {
        memcpy(deep_prev_normal, normal, sizeof(deep_prev_normal));
        memcpy(deep_prev_hard, deep_hard, sizeof(deep_prev_hard));
        deep_has_previous = true;
        memcpy(deep_hard, next_hard, sizeof(deep_hard));
        litomnoa_he_deep_normal_set(next_normal, n);
        deep_save("noa_he/d", next_normal, next_hard);
        deep_save("noa_he/e", deep_prev_normal, deep_prev_hard);
        memcpy(normal, next_normal, sizeof(normal));
    }
    memcpy(result.deep_normal, normal, sizeof(result.deep_normal));
    memcpy(result.deep_hard, deep_hard, sizeof(result.deep_hard));
    k_mutex_unlock(&state_lock);
}

static void finish_init(const struct he_rest_acc *acc) {
    uint8_t n = litomnoa_he_rest_keys();
    uint16_t cur[MAXK], bottom[MAXK], next[MAXK];
    litomnoa_he_rest_get(cur, bottom, NULL, MAXK);
    const struct he_rest_limits lim = {
        .margin_mv = job.margin_mv,
        .noise_max_mv = CONFIG_LITOMNOA_HE_REST_NOISE_MAX_MV,
        .max_drop = job.force ? 255 : CONFIG_LITOMNOA_HE_REST_MAX_DROP,
        .min_count = CONFIG_LITOMNOA_HE_REST_FRAMES / 2,
    };
    int updated = 0;
    for (uint8_t k = 0; k < n; k++) {
        result.status[k] = he_rest_compute(&acc[k], cur[k], bottom[k], &lim, &result.released[k], &next[k]);
        result.noise[k] = (uint8_t)MIN(acc[k].count ? acc[k].max - acc[k].min : 0, 255);
        updated += result.status[k] == HE_REST_OK;
        LOG_INF("HE rest key=%u status=%u released_mv=%u noise_mv=%u rest_mv %u -> %u", k, result.status[k],
                result.released[k], acc[k].max - acc[k].min, cur[k], next[k]);
    }
    result.frames = (uint8_t)MIN(acc[0].count, 255);
    memcpy(result.previous, cur, sizeof(cur));
    if (updated > 0) {
        k_mutex_lock(&state_lock, K_FOREVER);
        memcpy(previous, cur, sizeof(previous));
        has_previous = true;
        measured = litomnoa_he_rest_set(next, n) > 0;
        k_mutex_unlock(&state_lock);
        save("noa_he/r", next);
        save("noa_he/p", cur);
    }
    LOG_INF("HE rest initialize: %d of %u keys updated (margin %u mV, %u frames)", updated, n, job.margin_mv,
            result.frames);
    fill_common();
}

static void init_poll(struct k_work *work) {
    static struct he_rest_acc acc[MAXK];
    int r = litomnoa_he_rest_sample_take(acc, MAXK);
    if (r == 0 && k_uptime_get() < job.deadline) {
        litomnoa_he_keep_fast_at_least(500);
        k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), k_work_delayable_from_work(work), K_MSEC(40));
        return;
    }
    if (r == 1) {
        finish_init(acc);
    } else {
        result.frames = (uint8_t)MIN(litomnoa_he_rest_sample_cancel(), 255);
        result.code = CODE_TIMEOUT;
        litomnoa_he_rest_get(result.previous, NULL, NULL, MAXK);
        fill_common();
        LOG_WRN("HE rest initialize: no scan frames (%u)", result.frames);
    }
    deliver();
}
static K_WORK_DELAYABLE_DEFINE(init_work, init_poll);

static void run(struct k_work *work) {
    uint8_t n = litomnoa_he_rest_keys();
    memset(&result, 0, sizeof(result));
    result.op = job.op;
    result.seq = job.seq;
    result.margin_mv = job.margin_mv;
    uint16_t cur[MAXK];
    litomnoa_he_rest_get(cur, NULL, NULL, MAXK);
    if (job.op >= OP_DEEP_GET) {
        run_deep();
        fill_common();
        deliver();
        return;
    }
    if (job.op == OP_INIT) {
        memset(result.status, HE_REST_UNREADABLE, sizeof(result.status));
        int err = litomnoa_he_rest_sample_begin(CONFIG_LITOMNOA_HE_REST_FRAMES);
        if (err) {
            result.code = CODE_BUSY;
            memcpy(result.previous, cur, sizeof(cur));
            fill_common();
            deliver();
            return;
        }
        job.deadline = k_uptime_get() + 3000;
        litomnoa_he_keep_fast_at_least(1000);
        k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &init_work, K_MSEC(40));
        return;
    }
    k_mutex_lock(&state_lock, K_FOREVER);
    if (job.op == OP_UNDO) {
        if (!has_previous) {
            result.code = CODE_NO_PREVIOUS;
            memcpy(result.previous, cur, sizeof(cur));
        } else {
            uint16_t next[MAXK];
            memcpy(next, previous, sizeof(next));
            memcpy(previous, cur, sizeof(previous));
            measured = litomnoa_he_rest_set(next, n) > 0;
            memcpy(result.previous, cur, sizeof(cur));
            save("noa_he/p", cur);
            if (measured) {
                save("noa_he/r", next);
            } else {
                settings_delete("noa_he/r");
            }
        }
    } else if (job.op == OP_BUILTIN) {
        memcpy(previous, cur, sizeof(previous));
        has_previous = true;
        measured = litomnoa_he_rest_set(NULL, 0) > 0;
        memcpy(result.previous, cur, sizeof(cur));
        settings_delete("noa_he/r");
        save("noa_he/p", cur);
    } else { /* GET */
        if (has_previous) memcpy(result.previous, previous, sizeof(previous));
    }
    k_mutex_unlock(&state_lock);
    fill_common();
    deliver();
}
static K_WORK_DEFINE(run_work, run);

/* Starts an operation of this half; deliver() sends the result (Studio notification on the central, relay
 * event on the peripheral). Returns -EBUSY while one is running. */
static __maybe_unused int start(uint8_t op, uint8_t seq, uint16_t margin_mv, bool force, uint8_t key,
                                uint16_t normal_mv, uint16_t hard_mv) {
    if (op > OP_LAST) return -EINVAL;
    if (!atomic_cas(&busy, 0, 1)) return -EBUSY;
    job.op = op;
    job.key = key;
    job.normal_mv = normal_mv;
    job.hard_mv = hard_mv;
    job.seq = seq;
    job.force = force;
    job.margin_mv = margin_mv ? MIN(margin_mv, 200) : CONFIG_LITOMNOA_HE_REST_MARGIN_MV;
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &run_work);
    return 0;
}

/* ------------------------------------------------------------------ peripheral side */
#if REST_IS_SPLIT_PERIPHERAL && REST_HAS_RELAY
static void deliver(void) {
    result.source = ZMK_RELAY_EVENT_SOURCE_SELF;
    struct zmk_he_rest_res copy = result;
    atomic_set(&busy, 0);
    raise_zmk_he_rest_res(copy);
}
static int on_cmd(const zmk_event_t *eh) {
    const struct zmk_he_rest_cmd *c = as_zmk_he_rest_cmd(eh);
    if (!c || c->source == ZMK_RELAY_EVENT_SOURCE_SELF) return ZMK_EV_EVENT_BUBBLE;
    if (start(c->op, c->seq, c->margin_mv, c->force, c->key, c->normal_mv, c->hard_mv) == -EBUSY) {
        struct zmk_he_rest_res r = {.source = ZMK_RELAY_EVENT_SOURCE_SELF, .op = c->op, .seq = c->seq,
                                    .code = CODE_BUSY, .keys = litomnoa_he_rest_keys()};
        raise_zmk_he_rest_res(r);
    }
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(he_rest_peripheral, on_cmd);
ZMK_SUBSCRIPTION(he_rest_peripheral, zmk_he_rest_cmd);
#endif

/* ------------------------------------------------------------------ central (Studio) side */
#if REST_HAS_STUDIO

#include <pb_decode.h>
#include <pb_encode.h>
#include <zmk/studio/custom.h>
#include <he/rest.pb.h>

#define SUBSYSTEM_ID "he__rest"

/* Same security as the actuation settings (decision 208): no Studio unlock needed. */
static struct zmk_rpc_custom_subsystem_meta rest_meta = {
    .ui_urls = NULL,
    .ui_urls_count = 0,
    .security = ZMK_STUDIO_RPC_HANDLER_UNSECURED,
};

static bool rest_handle_request(const zmk_custom_CallRequest *raw, pb_callback_t *encode_response);
ZMK_RPC_CUSTOM_SUBSYSTEM(he__rest, &rest_meta, rest_handle_request);
ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER(he__rest, he_rest_Response);

static int subsystem_index(void) {
    static int cached = -1;
    if (cached >= 0) return cached;
    size_t count;
    STRUCT_SECTION_COUNT(zmk_rpc_custom_subsystem, &count);
    for (size_t i = 0; i < count; i++) {
        struct zmk_rpc_custom_subsystem *sub;
        STRUCT_SECTION_GET(zmk_rpc_custom_subsystem, i, &sub);
        if (strcmp(sub->identifier, SUBSYSTEM_ID) == 0) {
            cached = (int)i;
            return cached;
        }
    }
    return -ENOENT;
}

static K_MUTEX_DEFINE(notify_lock);
static he_rest_Notification notify_buf;
static uint32_t seq_counter;
static uint32_t remote_seq; /* full seq of the request sent to the peripheral */
static atomic_t remote_waiting;

static bool encode_notification(pb_ostream_t *stream, const pb_field_t *field, void *const *arg) {
    return zmk_rpc_custom_subsystem_encode_response_payload(stream, field, he_rest_Notification_fields,
                                                            (const he_rest_Notification *)*arg);
}

/* Little endian uint16 per key into a nanopb bytes field. */
#define PUT16(field, v, n)                                                                         \
    do {                                                                                           \
        uint8_t _n = MIN((n), sizeof((field).bytes) / 2);                                          \
        for (uint8_t _k = 0; _k < _n; _k++) sys_put_le16((v)[_k], &(field).bytes[2 * _k]);        \
        (field).size = 2 * _n;                                                                     \
    } while (0)

static void notify_result(uint32_t source, uint32_t seq, const struct zmk_he_rest_res *r) {
    int index = subsystem_index();
    if (index < 0) return;
    uint8_t n = MIN(r->keys, MAXK);
    k_mutex_lock(&notify_lock, K_FOREVER);
    notify_buf = (he_rest_Notification)he_rest_Notification_init_zero;
    notify_buf.which_notification_type = he_rest_Notification_result_tag;
    he_rest_Result *o = &notify_buf.notification_type.result;
    o->source = source;
    o->seq = seq;
    o->op = (he_rest_Op)r->op;
    o->code = r->code;
    o->keys = n;
    o->margin_mv = r->margin_mv;
    o->frames = r->frames;
    o->has_previous = r->flags & FLAG_HAS_PREVIOUS;
    o->measured = r->flags & FLAG_MEASURED;
    o->deep_previous = r->flags & FLAG_DEEP_PREVIOUS;
    if (r->op == OP_PEAK_START || r->op == OP_PEAK_TAKE) {
        /* decision 246: only the keystrokes */
        o->key = r->key;
        PUT16(o->peaks, r->peaks, MIN(r->frames, HE_DEEP_PEAKS_MAX));
    } else if (r->op >= OP_DEEP_GET) {
        PUT16(o->rest, r->rest, n);
        PUT16(o->bottom, r->bottom, n);
        PUT16(o->deep_normal, r->deep_normal, n);
        PUT16(o->deep_hard, r->deep_hard, n);
    } else {
        PUT16(o->rest, r->rest, n);
        PUT16(o->previous, r->previous, n);
        PUT16(o->released, r->released, n);
        PUT16(o->bottom, r->bottom, n);
        o->noise.size = n;
        memcpy(o->noise.bytes, r->noise, n);
        o->status.size = n;
        memcpy(o->status.bytes, r->status, n);
    }
    pb_callback_t payload = {.funcs.encode = encode_notification, .arg = &notify_buf};
    raise_zmk_studio_custom_notification(
        (struct zmk_studio_custom_notification){.subsystem_index = (uint8_t)index, .encode_payload = payload});
    k_mutex_unlock(&notify_lock);
}

static uint32_t local_seq;
static void deliver(void) {
    struct zmk_he_rest_res copy = result;
    atomic_set(&busy, 0);
    notify_result(0, local_seq, &copy);
}

#if REST_HAS_RELAY && IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
static struct zmk_he_rest_res remote_latest;
static uint8_t remote_latest_source;
static struct k_spinlock remote_lock;

static void remote_flush(struct k_work *work) {
    struct zmk_he_rest_res r;
    uint8_t source;
    K_SPINLOCK(&remote_lock) {
        r = remote_latest;
        source = remote_latest_source;
    }
    notify_result(source, remote_seq, &r);
}
static K_WORK_DEFINE(remote_flush_work, remote_flush);

/* No answer from the peripheral (asleep, not connected): tell the page instead of leaving it waiting. */
static void remote_timeout(struct k_work *work) {
    if (!atomic_cas(&remote_waiting, 1, 0)) return;
    struct zmk_he_rest_res r = {.code = CODE_NO_ANSWER};
    notify_result(1, remote_seq, &r);
}
static K_WORK_DELAYABLE_DEFINE(remote_timeout_work, remote_timeout);

static int on_remote_result(const zmk_event_t *eh) {
    const struct zmk_he_rest_res *r = as_zmk_he_rest_res(eh);
    if (!r || r->source == ZMK_RELAY_EVENT_SOURCE_SELF || r->source == 0) return ZMK_EV_EVENT_BUBBLE;
    if (r->seq != (uint8_t)remote_seq || !atomic_cas(&remote_waiting, 1, 0)) return ZMK_EV_EVENT_BUBBLE;
    k_work_cancel_delayable(&remote_timeout_work);
    K_SPINLOCK(&remote_lock) {
        remote_latest = *r;
        remote_latest_source = r->source;
    }
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &remote_flush_work);
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(he_rest_central, on_remote_result);
ZMK_SUBSCRIPTION(he_rest_central, zmk_he_rest_res);
#endif

static void set_error(he_rest_Response *resp, const char *msg) {
    resp->which_response_type = he_rest_Response_error_tag;
    strncpy(resp->response_type.error.message, msg, sizeof(resp->response_type.error.message) - 1);
}

static bool rest_handle_request(const zmk_custom_CallRequest *raw, pb_callback_t *encode_response) {
    he_rest_Response *resp = ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER_ALLOCATE(he__rest, encode_response);
    he_rest_Request req = he_rest_Request_init_zero;
    pb_istream_t in = pb_istream_from_buffer(raw->payload.bytes, raw->payload.size);
    if (!pb_decode(&in, he_rest_Request_fields, &req)) {
        set_error(resp, "bad request");
        return true;
    }
    if ((uint32_t)req.op > OP_LAST) {
        set_error(resp, "unknown op");
        return true;
    }
    uint32_t seq = ++seq_counter;
    uint16_t margin = (uint16_t)MIN(req.margin_mv, 200);
    if (req.source == 0) {
        uint32_t old = local_seq;
        local_seq = seq;
        if (start((uint8_t)req.op, (uint8_t)seq, margin, req.force, (uint8_t)MIN(req.key, 255),
                  (uint16_t)MIN(req.normal_mv, 3300), (uint16_t)MIN(req.hard_mv, 3300)) == -EBUSY) {
            local_seq = old;
            set_error(resp, "busy");
            return true;
        }
    } else {
#if REST_HAS_RELAY && IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
        if (!atomic_cas(&remote_waiting, 0, 1)) {
            set_error(resp, "busy");
            return true;
        }
        remote_seq = seq;
        raise_zmk_he_rest_cmd((struct zmk_he_rest_cmd){.source = ZMK_RELAY_EVENT_SOURCE_SELF, .op = (uint8_t)req.op,
                                                       .seq = (uint8_t)seq, .force = req.force, .margin_mv = margin,
                                                       .key = (uint8_t)MIN(req.key, 255),
                                                       .normal_mv = (uint16_t)MIN(req.normal_mv, 3300),
                                                       .hard_mv = (uint16_t)MIN(req.hard_mv, 3300)});
        k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &remote_timeout_work, K_SECONDS(6));
#else
        set_error(resp, "no such half");
        return true;
#endif
    }
    resp->which_response_type = he_rest_Response_accepted_tag;
    resp->response_type.accepted.seq = seq;
    return true;
}

#elif !(REST_IS_SPLIT_PERIPHERAL && REST_HAS_RELAY)
/* Neither Studio nor a relay (for example a diagnostic central without Studio): saved values still load. */
static void deliver(void) { atomic_set(&busy, 0); }
#endif
