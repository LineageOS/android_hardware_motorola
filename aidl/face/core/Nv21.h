/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace motoface {

// One plane of a planar/semi-planar YUV 4:2:0 image, the way both
// android.media.Image and a gralloc android_ycbcr describe it.
struct YuvPlane {
    const uint8_t* data = nullptr;
    size_t size = 0;        // bytes readable from data
    int rowStride = 0;      // bytes between rows
    int pixelStride = 1;    // bytes between samples in a row (2 for interleaved chroma)
};

// A contiguous NV21 frame (Y plane, then interleaved V,U), the layout
// ArcSoft's ASVL_PAF_NV21 expects.
struct Nv21Frame {
    std::vector<uint8_t> data;
    int width = 0;
    int height = 0;
    int64_t timestampNs = 0;
    // How the frame must be turned to be shown upright: the clockwise rotation in
    // degrees (0/90/180/270, the camera's SENSOR_ORIENTATION) and whether a selfie
    // style mirror applies. Only the preview uses them; ArcSoft gets the raw frame.
    int rotationDegrees = 0;
    bool mirrored = false;

    size_t expectedSize() const { return static_cast<size_t>(width) * height * 3 / 2; }
    bool valid() const {
        return width > 0 && height > 0 && (width % 2) == 0 && (height % 2) == 0 &&
               data.size() == expectedSize();
    }
};

// Converts YUV_420_888 style planes to NV21 honouring every stride. Cb is U and
// Cr is V. Each plane is bounds-checked against its own size, so a bad stride
// from a buggy producer fails instead of reading past the buffer.
// Returns false (leaving *out untouched) on any inconsistency.
bool yuv420ToNv21(const YuvPlane& y, const YuvPlane& cb, const YuvPlane& cr, int width,
                  int height, Nv21Frame* out);

}  // namespace motoface
