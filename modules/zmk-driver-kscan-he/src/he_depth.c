/* SPDX-License-Identifier: MIT
 * Decision 215: live key depth for a meter in the browser.
 *
 * - The half on USB (the Studio central) registers the custom Studio RPC subsystem
 *   "he__key_depth". A page sends Start (interval, keep-alive) about once a second; until the
 *   keep-alive runs out, this half sends a Frame notification with every key's depth
 *   (0..255) and pressed bits every `interval` ms (default 33 ms, about 30 Hz).
 * - A split peripheral (the wireless half) is asked through the split relay (event "hdc") to
 *   send its own frames (event "hdf") at no more than 20 Hz while the keep-alive lasts; the
 *   central re-raises them as notifications with source 1.
 * - Nothing runs unless a page asks, and everything stops by itself 3 s (default) after the
 *   page stops asking, so a closed tab cannot keep the radio or the scan busy.
 * - While streaming, the key scan stays at its active rate (8 ms) instead of the idle rate.
 * Frame building and notification encoding run on ZMK's low-priority work queue, as the
 * PMW3610 Studio module does, to keep them off the system work queue's stack.
 */
#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/logging/log.h>
#include <zmk/event_manager.h>
#include <zmk/workqueue.h>

#include "litomnoa_he_depth.h"
#include "litomnoa_he_thresholds.h"
#include <dt-bindings/zmk/matrix_transform.h>

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

#define DEPTH_IS_SPLIT_PERIPHERAL (IS_ENABLED(CONFIG_ZMK_SPLIT) && !IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL))
#define DEPTH_HAS_STUDIO IS_ENABLED(CONFIG_ZMK_STUDIO)
#define DEPTH_HAS_RELAY IS_ENABLED(CONFIG_ZMK_SPLIT_RELAY_EVENT)

#define INTERVAL_DEFAULT_MS 33
#define INTERVAL_MIN_MS 16
#define INTERVAL_MAX_MS 1000
#define REMOTE_INTERVAL_MIN_MS 50 /* 20 Hz on the split link */
#define KEEPALIVE_DEFAULT_MS 3000
#define KEEPALIVE_MIN_MS 500
#define KEEPALIVE_MAX_MS 10000

/* Central -> peripheral: start (ttl_ms > 0, refreshed by every Start) or stop (ttl_ms = 0). */
struct zmk_he_depth_ctrl {
    uint8_t source;
    uint16_t interval_ms;
    uint16_t ttl_ms;
};
/* Peripheral -> central: one frame. */
struct zmk_he_depth_frame {
    uint8_t source;
    uint8_t keys;
    uint16_t seq;
    uint32_t pressed;
    uint8_t depth[LITOMNOA_HE_DEPTH_MAX_KEYS];
    uint8_t positions[LITOMNOA_HE_DEPTH_MAX_KEYS];
    uint8_t deep_positions[LITOMNOA_HE_DEEP_SLOTS_MAX];
};

/* Keymap position of each local key and deep slot, from the physical layout's matrix transform (the same
 * table ZMK uses), so a page can draw the keys on the keyboard's own layout. 255 = not in the transform. */
#define DEPTH_LAYOUT DT_CHOSEN(zmk_physical_layout)
#define DEPTH_TRANSFORM DT_PHANDLE(DEPTH_LAYOUT, transform)
#define DEPTH_KSCAN DT_CHOSEN(zmk_kscan)
static const uint32_t depth_map[] = DT_PROP(DEPTH_TRANSFORM, map);
static uint8_t position_of_col(uint32_t col) {
    uint32_t want = RC(0, col + DT_PROP_OR(DEPTH_TRANSFORM, col_offset, 0));
    for (size_t p = 0; p < ARRAY_SIZE(depth_map) && p < 255; p++) {
        if (depth_map[p] == want) return (uint8_t)p;
    }
    return 255;
}
static void fill_positions(uint8_t keys, uint8_t *positions, uint8_t *deep_positions) {
    for (uint8_t k = 0; k < LITOMNOA_HE_DEPTH_MAX_KEYS; k++) positions[k] = k < keys ? position_of_col(k) : 255;
    for (uint8_t i = 0; i < LITOMNOA_HE_DEEP_SLOTS_MAX; i++) {
        deep_positions[i] = 255;
#if DT_NODE_HAS_PROP(DEPTH_KSCAN, deep_keys)
        if (i < DT_PROP_LEN(DEPTH_KSCAN, deep_keys))
            deep_positions[i] = position_of_col(DT_PROP(DEPTH_KSCAN, deep_column_base) + i);
#endif
    }
}
ZMK_EVENT_DECLARE(zmk_he_depth_ctrl);
ZMK_EVENT_IMPL(zmk_he_depth_ctrl);
ZMK_EVENT_DECLARE(zmk_he_depth_frame);
ZMK_EVENT_IMPL(zmk_he_depth_frame);

#if DEPTH_HAS_RELAY
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zmk/split/central.h>
#endif
ZMK_RELAY_EVENT_HANDLE(zmk_he_depth_ctrl, hdc, source);
ZMK_RELAY_EVENT_HANDLE(zmk_he_depth_frame, hdf, source);
ZMK_RELAY_EVENT_CENTRAL_TO_PERIPHERAL(zmk_he_depth_ctrl, hdc, source);
ZMK_RELAY_EVENT_PERIPHERAL_TO_CENTRAL(zmk_he_depth_frame, hdf, source);
#endif

static bool expired(uint32_t until) { return (int32_t)(until - k_uptime_get_32()) <= 0; }

/* ------------------------------------------------------------------ peripheral side */
#if DEPTH_IS_SPLIT_PERIPHERAL && DEPTH_HAS_RELAY

static uint32_t remote_until;
static uint16_t remote_interval = REMOTE_INTERVAL_MIN_MS;
static uint16_t remote_seq;

static void remote_tick(struct k_work *work) {
    if (expired(remote_until)) return;
    struct zmk_he_depth_frame f = {.source = ZMK_RELAY_EVENT_SOURCE_SELF, .seq = remote_seq++};
    int n = litomnoa_he_depth_snapshot(f.depth, sizeof(f.depth), &f.pressed);
    if (n >= 0) {
        f.keys = (uint8_t)n;
        fill_positions(f.keys, f.positions, f.deep_positions);
        raise_zmk_he_depth_frame(f);
    }
    k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), k_work_delayable_from_work(work),
                              K_MSEC(remote_interval));
}
static K_WORK_DELAYABLE_DEFINE(remote_work, remote_tick);

static int on_ctrl(const zmk_event_t *eh) {
    const struct zmk_he_depth_ctrl *c = as_zmk_he_depth_ctrl(eh);
    if (!c || c->source == ZMK_RELAY_EVENT_SOURCE_SELF) return ZMK_EV_EVENT_BUBBLE;
    if (c->ttl_ms == 0) {
        remote_until = k_uptime_get_32();
        k_work_cancel_delayable(&remote_work);
        return ZMK_EV_EVENT_BUBBLE;
    }
    remote_interval = CLAMP(c->interval_ms, REMOTE_INTERVAL_MIN_MS, INTERVAL_MAX_MS);
    remote_until = k_uptime_get_32() + c->ttl_ms;
    litomnoa_he_depth_keep_fast(c->ttl_ms);
    if (!k_work_delayable_is_pending(&remote_work)) {
        k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &remote_work, K_NO_WAIT);
    }
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(he_depth_peripheral, on_ctrl);
ZMK_SUBSCRIPTION(he_depth_peripheral, zmk_he_depth_ctrl);

#endif

/* ------------------------------------------------------------------ central (Studio) side */
#if DEPTH_HAS_STUDIO && !DEPTH_IS_SPLIT_PERIPHERAL

#include <pb_decode.h>
#include <pb_encode.h>
#include <zmk/studio/custom.h>
#include <he/key_depth.pb.h>

#define SUBSYSTEM_ID "he__key_depth"

/* Read-only (it only reports key depth), so it does not need Studio to be unlocked. */
static struct zmk_rpc_custom_subsystem_meta depth_meta = {
    .ui_urls = NULL,
    .ui_urls_count = 0,
    .security = ZMK_STUDIO_RPC_HANDLER_UNSECURED,
};

static bool depth_handle_request(const zmk_custom_CallRequest *raw, pb_callback_t *encode_response);
ZMK_RPC_CUSTOM_SUBSYSTEM(he__key_depth, &depth_meta, depth_handle_request);
ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER(he__key_depth, he_key_depth_Response);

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

static uint32_t local_until;
static uint16_t local_interval = INTERVAL_DEFAULT_MS;
static uint32_t local_seq;

static K_MUTEX_DEFINE(notify_lock);
static he_key_depth_Notification notify_buf;

static bool encode_notification(pb_ostream_t *stream, const pb_field_t *field, void *const *arg) {
    return zmk_rpc_custom_subsystem_encode_response_payload(stream, field, he_key_depth_Notification_fields,
                                                            (const he_key_depth_Notification *)*arg);
}

static int notify_frame(uint32_t source, uint32_t seq, const uint8_t *depth, uint8_t keys, uint32_t pressed,
                        const uint8_t *positions, const uint8_t *deep_positions) {
    int index = subsystem_index();
    if (index < 0) return index;
    k_mutex_lock(&notify_lock, K_FOREVER);
    notify_buf = (he_key_depth_Notification)he_key_depth_Notification_init_zero;
    notify_buf.which_notification_type = he_key_depth_Notification_frame_tag;
    he_key_depth_Frame *f = &notify_buf.notification_type.frame;
    f->source = source;
    f->seq = seq;
    f->depth.size = MIN(keys, sizeof(f->depth.bytes));
    memcpy(f->depth.bytes, depth, f->depth.size);
    f->pressed.size = 4;
    sys_put_le32(pressed, f->pressed.bytes);
    f->positions.size = f->depth.size;
    memcpy(f->positions.bytes, positions, f->positions.size);
    f->deep_positions.size = LITOMNOA_HE_DEEP_SLOTS_MAX;
    memcpy(f->deep_positions.bytes, deep_positions, LITOMNOA_HE_DEEP_SLOTS_MAX);
    pb_callback_t payload = {.funcs.encode = encode_notification, .arg = &notify_buf};
    int ret = raise_zmk_studio_custom_notification(
        (struct zmk_studio_custom_notification){.subsystem_index = (uint8_t)index, .encode_payload = payload});
    k_mutex_unlock(&notify_lock);
    return ret;
}

static void local_tick(struct k_work *work) {
    if (expired(local_until)) return;
    uint8_t depth[LITOMNOA_HE_DEPTH_MAX_KEYS];
    uint32_t pressed;
    int n = litomnoa_he_depth_snapshot(depth, sizeof(depth), &pressed);
    if (n >= 0) {
        uint8_t positions[LITOMNOA_HE_DEPTH_MAX_KEYS], deep_positions[LITOMNOA_HE_DEEP_SLOTS_MAX];
        fill_positions((uint8_t)n, positions, deep_positions);
        notify_frame(0, local_seq++, depth, (uint8_t)n, pressed, positions, deep_positions);
    }
    k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), k_work_delayable_from_work(work),
                              K_MSEC(local_interval));
}
static K_WORK_DELAYABLE_DEFINE(local_work, local_tick);

#if DEPTH_HAS_RELAY
/* Frames from the peripherals arrive on the system work queue; keep the latest one per source
 * and send it from the low-priority queue. */
#define REMOTE_SLOTS 2
static struct zmk_he_depth_frame remote_latest[REMOTE_SLOTS];
static atomic_t remote_dirty;
static struct k_spinlock remote_lock;

static void remote_flush(struct k_work *work) {
    for (int i = 0; i < REMOTE_SLOTS; i++) {
        if (!atomic_test_and_clear_bit(&remote_dirty, i)) continue;
        struct zmk_he_depth_frame f;
        K_SPINLOCK(&remote_lock) { f = remote_latest[i]; }
        notify_frame(f.source, f.seq, f.depth, MIN(f.keys, LITOMNOA_HE_DEPTH_MAX_KEYS), f.pressed, f.positions,
                     f.deep_positions);
    }
}
static K_WORK_DEFINE(remote_flush_work, remote_flush);

static int on_remote_frame(const zmk_event_t *eh) {
    const struct zmk_he_depth_frame *f = as_zmk_he_depth_frame(eh);
    if (!f || f->source == ZMK_RELAY_EVENT_SOURCE_SELF || f->source == 0) return ZMK_EV_EVENT_BUBBLE;
    if (expired(local_until)) return ZMK_EV_EVENT_BUBBLE; /* no page is listening */
    int slot = (f->source - 1) % REMOTE_SLOTS;
    K_SPINLOCK(&remote_lock) { remote_latest[slot] = *f; }
    atomic_set_bit(&remote_dirty, slot);
    k_work_submit_to_queue(zmk_workqueue_lowprio_work_q(), &remote_flush_work);
    return ZMK_EV_EVENT_BUBBLE;
}
ZMK_LISTENER(he_depth_central, on_remote_frame);
ZMK_SUBSCRIPTION(he_depth_central, zmk_he_depth_frame);
#endif

static void set_error(he_key_depth_Response *resp, const char *msg) {
    resp->which_response_type = he_key_depth_Response_error_tag;
    strncpy(resp->response_type.error.message, msg, sizeof(resp->response_type.error.message) - 1);
}

static bool depth_handle_request(const zmk_custom_CallRequest *raw, pb_callback_t *encode_response) {
    he_key_depth_Response *resp = ZMK_RPC_CUSTOM_SUBSYSTEM_RESPONSE_BUFFER_ALLOCATE(he__key_depth, encode_response);
    he_key_depth_Request req = he_key_depth_Request_init_zero;
    pb_istream_t in = pb_istream_from_buffer(raw->payload.bytes, raw->payload.size);
    if (!pb_decode(&in, he_key_depth_Request_fields, &req)) {
        set_error(resp, "bad request");
        return true;
    }
    uint32_t now = k_uptime_get_32();
    if (req.which_request_type == he_key_depth_Request_start_tag) {
        const he_key_depth_Start *s = &req.request_type.start;
        uint32_t interval = s->interval_ms ? CLAMP(s->interval_ms, INTERVAL_MIN_MS, INTERVAL_MAX_MS) : INTERVAL_DEFAULT_MS;
        uint32_t keepalive = s->keepalive_ms ? CLAMP(s->keepalive_ms, KEEPALIVE_MIN_MS, KEEPALIVE_MAX_MS) : KEEPALIVE_DEFAULT_MS;
        local_interval = (uint16_t)interval;
        local_until = now + keepalive;
        litomnoa_he_depth_keep_fast(keepalive);
        if (!k_work_delayable_is_pending(&local_work)) {
            k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &local_work, K_NO_WAIT);
        }
        uint32_t remote = 0;
#if DEPTH_HAS_RELAY && IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
        remote = MAX(interval, REMOTE_INTERVAL_MIN_MS);
        raise_zmk_he_depth_ctrl((struct zmk_he_depth_ctrl){
            .source = ZMK_RELAY_EVENT_SOURCE_SELF, .interval_ms = (uint16_t)remote, .ttl_ms = (uint16_t)keepalive});
#endif
        uint8_t tmp[LITOMNOA_HE_DEPTH_MAX_KEYS];
        uint32_t bits;
        int n = litomnoa_he_depth_snapshot(tmp, sizeof(tmp), &bits);
        resp->which_response_type = he_key_depth_Response_start_tag;
        resp->response_type.start.interval_ms = interval;
        resp->response_type.start.keys = n > 0 ? (uint32_t)n : 0;
        resp->response_type.start.remote_interval_ms = remote;
    } else if (req.which_request_type == he_key_depth_Request_stop_tag) {
        local_until = now;
        k_work_cancel_delayable(&local_work);
        litomnoa_he_depth_keep_fast(0);
#if DEPTH_HAS_RELAY && IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
        raise_zmk_he_depth_ctrl((struct zmk_he_depth_ctrl){.source = ZMK_RELAY_EVENT_SOURCE_SELF, .ttl_ms = 0});
#endif
        resp->which_response_type = he_key_depth_Response_stop_tag;
    } else {
        set_error(resp, "unknown request");
    }
    return true;
}

#endif
