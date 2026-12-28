/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>

#include "Nv21.h"

namespace motoface {

enum class PreviewFormat { Rgba8888, Rgbx8888, Rgb565 };

// A locked window buffer to draw into.
struct PreviewTarget {
    uint8_t* bits = nullptr;
    int width = 0;
    int height = 0;
    int strideBytes = 0;  // bytes per row, NOT pixels
    PreviewFormat format = PreviewFormat::Rgba8888;
};

// Where output pixel (ox, oy) comes from in the raw frame, for a target of
// dw x dh. The frame is rotated clockwise by rotationDegrees, optionally mirrored
// left/right, then scaled to cover the target and centre-cropped. Exposed so the
// geometry can be tested; renderPreview() uses exactly this mapping.
struct PreviewSource {
    int x = 0;
    int y = 0;
};
PreviewSource previewSourceFor(const Nv21Frame& frame, int dw, int dh, int ox, int oy);

// Draws the frame into the target (BT.601 full range YUV -> RGB). False when the
// frame or the target is unusable; the target is then untouched.
bool renderPreview(const Nv21Frame& frame, const PreviewTarget& target);

}  // namespace motoface
