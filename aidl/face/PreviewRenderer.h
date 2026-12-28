/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <android/native_window.h>

#include <condition_variable>
#include <mutex>
#include <thread>

#include "core/Nv21.h"

namespace aidl::android::hardware::biometrics::face {

// Draws camera frames into the enrollment preview surface the framework handed to
// the HAL (SensorProps.halControlsPreview = true, FaceEnrollOptions.surfacePreview).
//
// It runs on its own thread and is fed copies of the frames, so a slow surface can
// never delay the camera callback or ArcSoft. Frames are dropped, not queued: only
// the newest matters for a live preview.
class PreviewRenderer {
  public:
    // Holds its own reference to `window` until stop().
    explicit PreviewRenderer(ANativeWindow* window);
    ~PreviewRenderer();

    // Never blocks. Copies the frame when the renderer is idle, ignores it otherwise.
    void submit(const motoface::Nv21Frame& frame);

    // Idempotent. Returns after the thread has finished, so the surface is not
    // touched afterwards.
    void stop();

  private:
    void loop();

    ANativeWindow* mWindow;
    std::thread mThread;
    std::mutex mMutex;
    std::condition_variable mCv;
    motoface::Nv21Frame mSlot;
    bool mHasFrame = false;
    bool mStop = false;
    bool mStopped = false;
};

}  // namespace aidl::android::hardware::biometrics::face
