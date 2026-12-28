/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.face-service.arcsoft.motorola"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <cstdlib>
#include <string>

#include "Face.h"

using aidl::android::hardware::biometrics::face::Face;

int main() {
    // Camera HAL callbacks (processCaptureResult/notify) arrive on binder threads
    // while framework calls are also being served, so the pool needs headroom.
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    std::shared_ptr<Face> face = ndk::SharedRefBase::make<Face>();
    if (!face->init()) {
        // Without the SDK, leave the instance unregistered so the framework
        // does not advertise face unlock on this device.
        LOG(ERROR) << "No ArcSoft engine, not registering";
        return 0;
    }

    const std::string instance = std::string(Face::descriptor) + "/default";
    binder_status_t status = AServiceManager_addService(face->asBinder().get(), instance.c_str());
    CHECK_EQ(status, STATUS_OK) << "Failed to add " << instance;

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;  // should not reach
}
