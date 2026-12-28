/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <memory>
#include <mutex>
#include <string>

#include "core/ArcEngine.h"
#include "core/Policy.h"

namespace aidl::android::hardware::biometrics::face {

// State shared by the IFace instance and every session it creates. There is a
// single SDK handle on the device, and the framework runs one session at a time.
struct Shared {
    std::unique_ptr<motoface::ArcEngine> engine;

    std::mutex challengeMutex;
    motoface::ChallengeManager challenges;

    // Per-user directory: /data/vendor_de/<userId>/facedata. DE storage is
    // available before first unlock and is covered by file based encryption.
    std::string userRoot = "/data/vendor_de";
    std::string userDir(int32_t userId) const {
        return userRoot + "/" + std::to_string(userId) + "/facedata";
    }
};

int64_t nowMs();

}  // namespace aidl::android::hardware::biometrics::face
