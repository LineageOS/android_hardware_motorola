/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Preview.h"

#include <algorithm>
#include <vector>

namespace motoface {

namespace {

int normalizedRotation(int degrees) {
    int r = ((degrees % 360) + 360) % 360;
    return (r == 90 || r == 180 || r == 270) ? r : 0;
}

struct Geometry {
    int rotation;
    int uw, uh;      // size of the frame after the rotation
    double scale;    // output pixels per upright pixel (cover fit)
    double x0, y0;   // top-left of the visible region, in upright pixels
};

Geometry geometryFor(const Nv21Frame& f, int dw, int dh) {
    Geometry g;
    g.rotation = normalizedRotation(f.rotationDegrees);
    const bool swap = g.rotation == 90 || g.rotation == 270;
    g.uw = swap ? f.height : f.width;
    g.uh = swap ? f.width : f.height;
    g.scale = std::max(static_cast<double>(dw) / g.uw, static_cast<double>(dh) / g.uh);
    g.x0 = (g.uw - dw / g.scale) / 2.0;
    g.y0 = (g.uh - dh / g.scale) / 2.0;
    return g;
}

// Upright pixel (u, v) -> raw pixel, undoing the clockwise rotation.
inline void toRaw(int rotation, int W, int H, int u, int v, int* rx, int* ry) {
    switch (rotation) {
        case 90:  // raw (x, y) -> (H-1-y, x)
            *rx = v;
            *ry = H - 1 - u;
            break;
        case 180:
            *rx = W - 1 - u;
            *ry = H - 1 - v;
            break;
        case 270:  // raw (x, y) -> (y, W-1-x)
            *rx = W - 1 - v;
            *ry = u;
            break;
        default:
            *rx = u;
            *ry = v;
    }
}

inline uint8_t clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }

}  // namespace

PreviewSource previewSourceFor(const Nv21Frame& f, int dw, int dh, int ox, int oy) {
    const Geometry g = geometryFor(f, dw, dh);
    int u = static_cast<int>(g.x0 + (ox + 0.5) / g.scale);
    int v = static_cast<int>(g.y0 + (oy + 0.5) / g.scale);
    u = std::clamp(u, 0, g.uw - 1);
    v = std::clamp(v, 0, g.uh - 1);
    if (f.mirrored) u = g.uw - 1 - u;
    PreviewSource s;
    toRaw(g.rotation, f.width, f.height, u, v, &s.x, &s.y);
    return s;
}

bool renderPreview(const Nv21Frame& f, const PreviewTarget& t) {
    if (!f.valid() || t.bits == nullptr || t.width <= 0 || t.height <= 0) return false;
    const int bpp = t.format == PreviewFormat::Rgb565 ? 2 : 4;
    if (t.strideBytes < t.width * bpp) return false;

    const Geometry g = geometryFor(f, t.width, t.height);
    // Per-column / per-row upright coordinates, so the inner loop does no division.
    std::vector<int> us(t.width), vs(t.height);
    for (int ox = 0; ox < t.width; ox++) {
        int u = std::clamp(static_cast<int>(g.x0 + (ox + 0.5) / g.scale), 0, g.uw - 1);
        us[ox] = f.mirrored ? g.uw - 1 - u : u;
    }
    for (int oy = 0; oy < t.height; oy++) {
        vs[oy] = std::clamp(static_cast<int>(g.y0 + (oy + 0.5) / g.scale), 0, g.uh - 1);
    }

    const uint8_t* y = f.data.data();
    const uint8_t* vu = y + static_cast<size_t>(f.width) * f.height;
    for (int oy = 0; oy < t.height; oy++) {
        uint8_t* row = t.bits + static_cast<size_t>(oy) * t.strideBytes;
        for (int ox = 0; ox < t.width; ox++) {
            int rx, ry;
            toRaw(g.rotation, f.width, f.height, us[ox], vs[oy], &rx, &ry);
            const int Y = y[ry * f.width + rx];
            const uint8_t* c = vu + (ry >> 1) * f.width + (rx & ~1);
            const int V = c[0] - 128, U = c[1] - 128;
            // BT.601 full range, 16.16 fixed point
            const int r = Y + ((91881 * V) >> 16);
            const int gr = Y - ((22554 * U + 46802 * V) >> 16);
            const int b = Y + ((116130 * U) >> 16);
            const uint8_t R = clamp8(r), G = clamp8(gr), B = clamp8(b);
            uint8_t* p = row + static_cast<size_t>(ox) * bpp;
            if (t.format == PreviewFormat::Rgb565) {
                const uint16_t px = static_cast<uint16_t>(((R & 0xF8) << 8) | ((G & 0xFC) << 3) |
                                                          (B >> 3));
                p[0] = static_cast<uint8_t>(px & 0xff);
                p[1] = static_cast<uint8_t>(px >> 8);
            } else {
                p[0] = R;
                p[1] = G;
                p[2] = B;
                p[3] = 0xff;  // RGBX: the unused byte is ignored, RGBA: opaque
            }
        }
    }
    return true;
}

}  // namespace motoface
