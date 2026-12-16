/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <android-base/properties.h>

#include <string>

namespace aidl::android::hardware::biometrics::face {

// Bring-up switches (vendor.face.motorola.*): which camera, which size, whether the HAL
// owns the buffers, a replay source instead of the camera, and so on. They exist so a new
// device can be brought up without rebuilding, and they are honoured only on builds with
// ro.debuggable=1. On a user build the default is always used, so no property can change
// how the camera or the matcher is driven, and none of them needs a property context.
inline bool debugBuild() {
    static const bool debuggable = ::android::base::GetBoolProperty("ro.debuggable", false);
    return debuggable;
}

inline int debugInt(const char* name, int defaultValue) {
    return debugBuild() ? ::android::base::GetIntProperty(name, defaultValue) : defaultValue;
}

inline bool debugBool(const char* name, bool defaultValue) {
    return debugBuild() ? ::android::base::GetBoolProperty(name, defaultValue) : defaultValue;
}

inline std::string debugString(const char* name, const std::string& defaultValue) {
    return debugBuild() ? ::android::base::GetProperty(name, defaultValue) : defaultValue;
}

}  // namespace aidl::android::hardware::biometrics::face
