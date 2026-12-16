/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "face-motorola-preview"

#include "PreviewRenderer.h"

#include "DebugProperties.h"

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android/hardware_buffer.h>

#include <chrono>

#include "core/Preview.h"

namespace aidl::android::hardware::biometrics::face {

namespace {

// Side of the square the preview is drawn at. The camera frame is only 640x480, so
// there is nothing to gain from the 1080x1080 Settings asks for; the compositor
// scales the buffer to the view. 0 keeps whatever size the surface already has.
constexpr int kDefaultPreviewSize = 480;
constexpr auto kMinFrameInterval = std::chrono::milliseconds(33);
constexpr int kMaxLockFailures = 60;

}  // namespace

PreviewRenderer::PreviewRenderer(ANativeWindow* window) : mWindow(window) {
    ANativeWindow_acquire(mWindow);
    mThread = std::thread([this] { loop(); });
}

PreviewRenderer::~PreviewRenderer() {
    stop();
}

void PreviewRenderer::submit(const motoface::Nv21Frame& frame) {
    std::unique_lock lock(mMutex, std::try_to_lock);
    if (!lock.owns_lock() || mStop || mHasFrame) return;  // busy: drop this frame
    mSlot = frame;
    mHasFrame = true;
    mCv.notify_one();
}

void PreviewRenderer::stop() {
    {
        std::lock_guard lock(mMutex);
        if (mStopped) return;
        mStopped = true;
        mStop = true;
        mCv.notify_all();
    }
    if (mThread.joinable() && std::this_thread::get_id() != mThread.get_id()) mThread.join();
    ANativeWindow_release(mWindow);
    mWindow = nullptr;
}

void PreviewRenderer::loop() {
    const int size = debugInt("vendor.face.motorola.preview_size", kDefaultPreviewSize);
    int rc = ANativeWindow_setBuffersGeometry(mWindow, size > 0 ? size : 0, size > 0 ? size : 0,
                                              WINDOW_FORMAT_RGBA_8888);
    if (rc != 0) LOG(WARNING) << "setBuffersGeometry failed: " << rc << ", using the surface as is";

    int failures = 0;
    bool loggedFirst = false;
    auto lastPost = std::chrono::steady_clock::time_point{};
    while (true) {
        motoface::Nv21Frame frame;
        {
            std::unique_lock lock(mMutex);
            mCv.wait(lock, [this] { return mStop || mHasFrame; });
            if (mStop) return;
            frame = std::move(mSlot);
            mHasFrame = false;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - lastPost < kMinFrameInterval) continue;

        ANativeWindow_Buffer buffer{};
        rc = ANativeWindow_lock(mWindow, &buffer, nullptr);
        if (rc != 0) {
            // The surface is gone (the page was closed) or not ready yet.
            if (failures == 0 || failures % 20 == 0) {
                LOG(WARNING) << "ANativeWindow_lock failed: " << rc;
            }
            if (++failures >= kMaxLockFailures) {
                LOG(WARNING) << "Preview surface unusable, giving up";
                return;
            }
            continue;
        }
        failures = 0;

        motoface::PreviewTarget target;
        target.bits = static_cast<uint8_t*>(buffer.bits);
        target.width = buffer.width;
        target.height = buffer.height;
        bool supported = true;
        switch (buffer.format) {
            case AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM:
                target.format = motoface::PreviewFormat::Rgba8888;
                target.strideBytes = buffer.stride * 4;
                break;
            case AHARDWAREBUFFER_FORMAT_R8G8B8X8_UNORM:
                target.format = motoface::PreviewFormat::Rgbx8888;
                target.strideBytes = buffer.stride * 4;
                break;
            case AHARDWAREBUFFER_FORMAT_R5G6B5_UNORM:
                target.format = motoface::PreviewFormat::Rgb565;
                target.strideBytes = buffer.stride * 2;
                break;
            default:
                supported = false;
        }
        if (supported && motoface::renderPreview(frame, target)) {
            if (!loggedFirst) {
                LOG(INFO) << "Preview: first frame " << buffer.width << "x" << buffer.height
                          << " format=" << buffer.format;
                loggedFirst = true;
            }
        } else if (!supported) {
            LOG(ERROR) << "Unsupported preview buffer format " << buffer.format;
            ANativeWindow_unlockAndPost(mWindow);
            return;
        }
        ANativeWindow_unlockAndPost(mWindow);
        lastPost = std::chrono::steady_clock::now();
    }
}

}  // namespace aidl::android::hardware::biometrics::face
