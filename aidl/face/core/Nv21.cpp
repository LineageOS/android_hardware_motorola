/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Nv21.h"

#include <cstring>

namespace motoface {

namespace {

// Last byte offset a (rows x cols) walk touches, or -1 on overflow.
int64_t lastOffset(int rows, int cols, int rowStride, int pixelStride) {
    if (rows <= 0 || cols <= 0 || rowStride <= 0 || pixelStride <= 0) return -1;
    return static_cast<int64_t>(rows - 1) * rowStride +
           static_cast<int64_t>(cols - 1) * pixelStride;
}

bool fits(const YuvPlane& p, int rows, int cols) {
    if (p.data == nullptr) return false;
    int64_t last = lastOffset(rows, cols, p.rowStride, p.pixelStride);
    return last >= 0 && static_cast<uint64_t>(last) < p.size;
}

}  // namespace

bool yuv420ToNv21(const YuvPlane& y, const YuvPlane& cb, const YuvPlane& cr, int width, int height,
                  Nv21Frame* out) {
    if (out == nullptr || width <= 0 || height <= 0 || (width % 2) != 0 || (height % 2) != 0) {
        return false;
    }
    const int cw = width / 2;
    const int ch = height / 2;
    if (!fits(y, height, width) || !fits(cb, ch, cw) || !fits(cr, ch, cw)) return false;

    std::vector<uint8_t> buf(static_cast<size_t>(width) * height * 3 / 2);
    uint8_t* dst = buf.data();

    for (int row = 0; row < height; row++) {
        const uint8_t* src = y.data + static_cast<size_t>(row) * y.rowStride;
        if (y.pixelStride == 1) {
            memcpy(dst, src, width);
        } else {
            for (int col = 0; col < width; col++) dst[col] = src[col * y.pixelStride];
        }
        dst += width;
    }

    // NV21 interleaves V first, then U.
    for (int row = 0; row < ch; row++) {
        const uint8_t* srcCr = cr.data + static_cast<size_t>(row) * cr.rowStride;
        const uint8_t* srcCb = cb.data + static_cast<size_t>(row) * cb.rowStride;
        for (int col = 0; col < cw; col++) {
            *dst++ = srcCr[col * cr.pixelStride];
            *dst++ = srcCb[col * cb.pixelStride];
        }
    }

    out->data = std::move(buf);
    out->width = width;
    out->height = height;
    return true;
}

}  // namespace motoface
