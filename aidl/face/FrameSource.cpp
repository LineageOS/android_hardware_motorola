/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "FrameSource.h"

namespace aidl::android::hardware::biometrics::face {

std::unique_ptr<FrameSource> createFrameSource() {
    return createProviderFrameSource();
}

}  // namespace aidl::android::hardware::biometrics::face
