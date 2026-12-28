/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <memory>

#include <aidl/android/hardware/biometrics/face/BnFace.h>

#include "Shared.h"

namespace aidl::android::hardware::biometrics::face {

class Face : public BnFace {
  public:
    Face();

    // Loads the ArcSoft SDK and brings the engine up. False means this device
    // has no usable engine, in which case service.cpp must not register us.
    bool init();

    ndk::ScopedAStatus getSensorProps(std::vector<SensorProps>* return_val) override;
    ndk::ScopedAStatus createSession(int32_t sensorId, int32_t userId,
                                     const std::shared_ptr<ISessionCallback>& cb,
                                     std::shared_ptr<ISession>* return_val) override;

  private:
    std::shared_ptr<Shared> mShared;
};

}  // namespace aidl::android::hardware::biometrics::face
