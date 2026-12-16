/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Face.h"

#include <chrono>
#include <thread>

#include "Session.h"

namespace aidl::android::hardware::biometrics::face {

namespace {

// The vendor face HAL is a "class hal" service as well, so it can start a
// little after us.
constexpr int kConnectAttempts = 20;
constexpr auto kConnectInterval = std::chrono::milliseconds(250);

constexpr int32_t kSensorId = 1;
constexpr int32_t kMaxEnrollmentsPerUser = 1;

}  // namespace

Face::Face() : mHal(std::make_shared<HidlFace>()) {}

bool Face::init() {
    for (int attempt = 0; attempt < kConnectAttempts; attempt++) {
        if (mHal->connect()) return true;
        std::this_thread::sleep_for(kConnectInterval);
    }

    // No HIDL engine, so this is a device without a face service (rtwo, hiphi,
    // xpeng). The ArcSoft FaceID probe is a package of its own, with a disabled
    // oneshot service, so it can be repeated from adb without a reboot:
    //   adb root && adb shell setprop ctl.start vendor.face-arcprobe-motorola
    return false;
}

ndk::ScopedAStatus Face::getSensorProps(std::vector<SensorProps>* return_val) {
    // service.cpp only registers this instance once a vendor face engine was
    // found, so there is a sensor exactly on the devices that have one.
    SensorProps props;
    props.commonProps.sensorId = kSensorId;
    props.commonProps.sensorStrength = common::SensorStrength::CONVENIENCE;
    props.commonProps.maxEnrollmentsPerUser = kMaxEnrollmentsPerUser;
    props.sensorType = FaceSensorType::RGB;
    // The vendor HIDL HAL does not render the preview; the framework does.
    props.halControlsPreview = false;
    props.supportsDetectInteraction = false;

    *return_val = {std::move(props)};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Face::createSession(int32_t /*sensorId*/, int32_t userId,
                                       const std::shared_ptr<ISessionCallback>& cb,
                                       std::shared_ptr<ISession>* return_val) {
    *return_val = ndk::SharedRefBase::make<Session>(mHal, userId, cb);
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::biometrics::face
