/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.face-service.motorola"

#include "FrameSource.h"

#include "DebugProperties.h"

#include <android-base/logging.h>
#include <android-base/properties.h>

#include <dirent.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace aidl::android::hardware::biometrics::face {

namespace {

// Bring-up only: replays NV21 files so the whole AIDL path (enroll UI, unlock,
// lockout) can be exercised without the camera.
//   adb root; adb shell setprop vendor.face.motorola.frame_source dir
//   adb shell mkdir -p /data/vendor/face_motorola_test/frames
//   adb push frames/*.nv21 /data/vendor/face_motorola_test/frames/
//   adb shell setprop vendor.face.motorola.test_width 640   (default)
//   adb shell setprop vendor.face.motorola.test_height 480  (default)
constexpr char kFrameDir[] = "/data/vendor/face_motorola_test/frames";
constexpr auto kFramePeriod = std::chrono::milliseconds(66);  // ~15 fps

class DirectoryFrameSource : public FrameSource {
  public:
    ~DirectoryFrameSource() override { stop(); }

    bool start(Callback callback) override {
        mWidth = debugInt("vendor.face.motorola.test_width", 640);
        mHeight = debugInt("vendor.face.motorola.test_height", 480);

        std::vector<std::string> files;
        if (DIR* d = opendir(kFrameDir)) {
            while (dirent* e = readdir(d)) {
                std::string n = e->d_name;
                if (n.size() > 5 && n.compare(n.size() - 5, 5, ".nv21") == 0) {
                    files.push_back(std::string(kFrameDir) + "/" + n);
                }
            }
            closedir(d);
        }
        std::sort(files.begin(), files.end());
        if (files.empty()) {
            LOG(ERROR) << "DirectoryFrameSource: no .nv21 files in " << kFrameDir;
            return false;
        }

        mRunning = true;
        mThread = std::thread([this, files, callback = std::move(callback)] {
            size_t i = 0;
            while (mRunning) {
                motoface::Nv21Frame frame;
                frame.width = mWidth;
                frame.height = mHeight;
                std::ifstream in(files[i++ % files.size()], std::ios::binary);
                frame.data.assign(std::istreambuf_iterator<char>(in),
                                  std::istreambuf_iterator<char>());
                if (frame.valid()) {
                    frame.timestampNs =
                            std::chrono::steady_clock::now().time_since_epoch().count();
                    callback(std::move(frame));
                }
                std::this_thread::sleep_for(kFramePeriod);
            }
        });
        return true;
    }

    void stop() override {
        mRunning = false;
        if (mThread.joinable()) mThread.join();
    }

  private:
    int mWidth = 640;
    int mHeight = 480;
    std::atomic<bool> mRunning{false};
    std::thread mThread;
};

}  // namespace

std::unique_ptr<FrameSource> createFrameSource() {
    // Debug builds only (see DebugProperties.h).
    if (debugString("vendor.face.motorola.frame_source", "") == "dir") {
        return std::make_unique<DirectoryFrameSource>();
    }
    return createProviderFrameSource();
}

}  // namespace aidl::android::hardware::biometrics::face
