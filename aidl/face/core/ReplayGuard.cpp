/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ReplayGuard.h"

#include <cstdlib>

namespace motoface {

namespace {
// A small grid is enough: a real change in front of the camera (even a tiny one,
// since nothing can be held perfectly still) moves many of these, while sensor
// noise moves a few by a little. 12x12 taken on an 8px stride grid comfortably
// fits any frame the engine accepts (it requires at least even width/height).
constexpr int kGridSide = 12;
constexpr int kTolerance = 10;    // per-sample luma difference treated as noise
constexpr int kMinChanged = 6;    // samples that must differ by more than that
// Not distinguished from a real change (see the limitation noted in the header):
// an ambient brightness shift moves every sample together and satisfies this
// the same way genuine motion would.
}  // namespace

void ReplayGuard::reset() {
    mHasPrevious = false;
    mChanged = false;
    mPrevious.clear();
}

bool ReplayGuard::feed(const Nv21Frame& frame) {
    if (!frame.valid()) return mChanged;

    const int stepX = std::max(1, frame.width / kGridSide);
    const int stepY = std::max(1, frame.height / kGridSide);
    std::vector<uint8_t> sample;
    sample.reserve(kGridSide * kGridSide);
    for (int y = 0; y < frame.height && static_cast<int>(sample.size()) < kGridSide * kGridSide;
         y += stepY) {
        for (int x = 0; x < frame.width && static_cast<int>(sample.size()) < kGridSide * kGridSide;
             x += stepX) {
            sample.push_back(frame.data[static_cast<size_t>(y) * frame.width + x]);
        }
    }

    if (mHasPrevious && sample.size() == mPrevious.size()) {
        int differing = 0;
        for (size_t i = 0; i < sample.size(); i++) {
            if (std::abs(static_cast<int>(sample[i]) - static_cast<int>(mPrevious[i])) >
                kTolerance) {
                differing++;
            }
        }
        if (differing >= kMinChanged) mChanged = true;
    }
    mPrevious = std::move(sample);
    mHasPrevious = true;
    return mChanged;
}

}  // namespace motoface
