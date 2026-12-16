/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <memory>

#include <aidl/android/hardware/biometrics/face/BnFace.h>

#include "HidlFace.h"

namespace aidl::android::hardware::biometrics::face {

class Face : public BnFace {
  public:
    Face();

    // Waits for the vendor face HAL and fails if the device has none.
    bool init();

    ndk::ScopedAStatus getSensorProps(std::vector<SensorProps>* return_val) override;
    ndk::ScopedAStatus createSession(int32_t sensorId, int32_t userId,
                                     const std::shared_ptr<ISessionCallback>& cb,
                                     std::shared_ptr<ISession>* return_val) override;

  private:
    std::shared_ptr<HidlFace> mHal;
};

}  // namespace aidl::android::hardware::biometrics::face
