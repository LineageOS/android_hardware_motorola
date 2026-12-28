/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.face-service.arcsoft.motorola"

#include "Face.h"

#include <android-base/logging.h>

#include <time.h>

#include "Session.h"
#include "core/ArcSdk.h"
#include "core/TemplateStore.h"

namespace aidl::android::hardware::biometrics::face {

namespace common = aidl::android::hardware::biometrics::common;

namespace {

constexpr int32_t kSensorId = 1;
constexpr int32_t kMaxEnrollmentsPerUser = 1;
constexpr int32_t kPreviewSide = 480;  // keep equal to PreviewRenderer's default size

// The SDK binds templates to this tag, so it must be device-wide and stable.
// It lives with user 0's DE data, which always exists.
constexpr char kDeviceTagDir[] = "/data/vendor_de/0/facedata";

}  // namespace

int64_t nowMs() {
    timespec ts{};
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

Face::Face() : mShared(std::make_shared<Shared>()) {}

bool Face::init() {
    std::string error;
    auto sdk = motoface::arc::loadSdk(&error);
    if (sdk == nullptr) {
        LOG(ERROR) << "ArcSoft SDK unavailable: " << error;
        return false;
    }

    motoface::TemplateStore deviceStore(kDeviceTagDir);
    bool created = false;
    std::string tag = deviceStore.loadOrCreateDeviceTag(&created);
    if (tag.empty()) {
        LOG(ERROR) << "Cannot create the device tag in " << kDeviceTagDir;
        return false;
    }
    if (created) {
        // Templates enrolled under another tag can no longer be matched. Sessions
        // report REENROLL_REQUIRED when they find a store the engine rejects.
        LOG(WARNING) << "New device tag created";
    }

    mShared->engine = std::make_unique<motoface::ArcEngine>(std::move(sdk));
    if (!mShared->engine->open(tag, {})) {
        LOG(ERROR) << "ArcSoft engine failed to open";
        mShared->engine.reset();
        return false;
    }
    LOG(INFO) << "ArcSoft engine ready: " << mShared->engine->sdkVersion();
    return true;
}

ndk::ScopedAStatus Face::getSensorProps(std::vector<SensorProps>* return_val) {
    SensorProps props;
    props.commonProps.sensorId = kSensorId;
    // 2D RGB matching cannot be STRONG: no liveness, no TEE-backed attestation.
    props.commonProps.sensorStrength = common::SensorStrength::CONVENIENCE;
    props.commonProps.maxEnrollmentsPerUser = kMaxEnrollmentsPerUser;
    props.sensorType = FaceSensorType::RGB;
    // A device with a single front camera must set this (AIDL doc): the HAL renders the
    // enrollment preview into the surface the framework hands it (PreviewRenderer).
    props.halControlsPreview = true;
    props.previewDisplayId = 0;
    props.enrollPreviewWidth = kPreviewSide;  // the square PreviewRenderer draws
    props.enrollPreviewHeight = kPreviewSide;
    props.enrollTranslationX = 0.0f;
    props.enrollTranslationY = 0.0f;
    props.enrollPreviewScale = 1.0f;
    props.supportsDetectInteraction = false;

    *return_val = {std::move(props)};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Face::createSession(int32_t /*sensorId*/, int32_t userId,
                                       const std::shared_ptr<ISessionCallback>& cb,
                                       std::shared_ptr<ISession>* return_val) {
    *return_val = ndk::SharedRefBase::make<Session>(mShared, userId, cb);
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::biometrics::face
