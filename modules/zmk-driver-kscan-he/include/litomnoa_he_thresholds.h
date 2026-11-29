/* SPDX-License-Identifier: MIT
 * Runtime actuation point of the LiTomNoa HE keys (decision 208).
 * Units: the normalized key position 0 (released, rest-mv) .. 255 (bottomed, bottom-mv).
 * A key becomes pressed at >= press and released at <= release.
 */
#pragma once
#include <stdint.h>

#define LITOMNOA_HE_PRESS_MIN 30
#define LITOMNOA_HE_PRESS_MAX 240
#define LITOMNOA_HE_RELEASE_MIN 10
#define LITOMNOA_HE_MIN_HYSTERESIS 10

/* Returns -EINVAL (and keeps the old pair) unless MIN..MAX and release + 10 <= press. */
int litomnoa_he_set_thresholds(uint8_t press, uint8_t release);
void litomnoa_he_get_thresholds(uint8_t *press, uint8_t *release);

/* Decision 218: deep press (up to 4 keys per half, see the deep-keys devicetree property).
 * threshold 0..255 (kept >= press + 10 by the caller), hold_ms = time after which the normal key wins. */
void litomnoa_he_set_deep(uint8_t threshold, uint16_t hold_ms);
void litomnoa_he_get_deep(uint8_t *threshold, uint16_t *hold_ms);
#define LITOMNOA_HE_DEEP_SLOTS_MAX 4
/* keys[i] = local key index of deep slot i, or -1 for none (slots past the half's deep-keys length are ignored). */
void litomnoa_he_set_deep_keys(const int8_t keys[LITOMNOA_HE_DEEP_SLOTS_MAX]);
