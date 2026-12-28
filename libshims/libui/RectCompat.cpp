/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>

struct RectCompatLayout {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
};

static_assert(sizeof(RectCompatLayout) == 16);
static_assert(alignof(RectCompatLayout) == 4);

extern "C" {
alignas(RectCompatLayout) __attribute__((visibility("default"))) extern const uint8_t
        rect_empty_rect_compat[sizeof(RectCompatLayout)] asm("_ZN7android4Rect10EMPTY_RECTE") = {};
}
