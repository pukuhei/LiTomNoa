/* LiTomNoa v0.9 gamepad buttons (decisions 123-125).
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
struct gp_key_state {
    bool pressed, pending;
};
/* Right hand: two B3U buttons share one MUX input. The node has a 47k pull-up
 * and two branches to GND, 47k and 100k (board v0.9 input
 * circuit). Nominal V/VDD: open 1, 100k 0.680, 47k 0.5, both 0.405.
 * The open level is the pull-up itself, so dividing by the last open reading
 * cancels VDD tolerance and the SAADC internal-reference gain error.
 * Returns bit0 = 47k button, bit1 = 100k button, -1 = implausibly low. */
static inline int gp_decode_pair(uint16_t mv, uint16_t open_mv, const uint16_t permille[3],
                                 uint16_t floor_permille) {
    if (open_mv == 0) return -1;
    uint32_t r = (uint32_t)mv * 1000 / open_mv;
    if (r < floor_permille) return -1;
    if (r < permille[0]) return 3;
    if (r < permille[1]) return 1;
    if (r < permille[2]) return 2;
    return 0;
}
/* One sample per scan frame (>= 8 ms apart); two equal samples confirm a change,
 * matching the B3U 5 ms maximum bounce. Returns true when the state changed. */
static inline bool gp_update(struct gp_key_state *s, bool raw) {
    if (raw == s->pressed) {
        s->pending = false;
        return false;
    }
    if (!s->pending) {
        s->pending = true;
        return false;
    }
    s->pending = false;
    s->pressed = raw;
    return true;
}
