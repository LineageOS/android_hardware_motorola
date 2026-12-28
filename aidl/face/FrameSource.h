/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <functional>
#include <memory>

#include "core/Nv21.h"

namespace aidl::android::hardware::biometrics::face {

// A producer of unrotated NV21 frames from the front camera.
//
// Contract: start() returns once frames are flowing (or false if the camera
// cannot be opened); the callback is invoked on the source's own thread and
// must not block; stop() returns only after the last callback has returned, so
// it is safe to destroy whatever the callback captured right after.
class FrameSource {
  public:
    using Callback = std::function<void(motoface::Nv21Frame&&)>;

    virtual ~FrameSource() = default;
    virtual bool start(Callback callback) = 0;
    virtual void stop() = 0;
};

// Returns the source for this device: the camera provider backed source, or on
// ro.debuggable builds with vendor.face.motorola.frame_source=dir the
// DirectoryFrameSource that replays NV21 files. nullptr means none is available
// (the HAL then reports HW_UNAVAILABLE for enroll/authenticate).
std::unique_ptr<FrameSource> createFrameSource();

// Front camera through ICameraProvider (ProviderFrameSource.cpp).
std::unique_ptr<FrameSource> createProviderFrameSource();

}  // namespace aidl::android::hardware::biometrics::face
