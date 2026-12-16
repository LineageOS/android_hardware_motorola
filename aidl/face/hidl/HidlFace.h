/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <android/hardware/biometrics/face/1.0/IBiometricsFace.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace aidl::android::hardware::biometrics::face {

// The vendor engine interface is HIDL, so it lives in android::hardware rather
// than in the aidl::android::hardware namespace this file is written in.
using ::android::hardware::biometrics::face::V1_0::IBiometricsFace;

// Client for the vendor face engine.
//
// Every Motorola device this package is built for ships a HIDL 1.0 service: the
// Qualcomm Face3D based "faceauth" shim (berlin, berlna, dubai, tundra, ...)
// speaks it directly. The newer AISV/Tetras devices (vantage, CTWO) provide
// their own AIDL IFace, which is why the package is not in their products.
// Fronting the HIDL engine keeps the vendor's trusted-app state (templates,
// authenticator id, lockout) exactly where the vendor HAL put it instead of
// duplicating it in a second implementation.
//
// The client owns the single HIDL client slot, so only one AIDL session may
// have events registered at a time.
class HidlFace {
  public:
    HidlFace();
    // Out of line: the callback type is only complete in the implementation.
    ~HidlFace();

    struct Events {
        // faceId is the enrollment being built, remaining is the number of
        // enrollment steps still needed (0 when enrollment completed).
        std::function<void(int32_t faceId, int32_t remaining)> onEnrollResult;
        // faceId == 0 means the presented face did not match, otherwise the
        // hat is the vendor's hardware auth token.
        std::function<void(int32_t faceId, const std::vector<uint8_t>& hat)> onAuthenticated;
        std::function<void(int32_t acquiredInfo, int32_t vendorCode)> onAcquired;
        std::function<void(int32_t error, int32_t vendorCode)> onError;
        std::function<void(const std::vector<int32_t>& removed)> onRemoved;
        std::function<void(const std::vector<int32_t>& faceIds)> onEnumerate;
        std::function<void(uint64_t durationMs)> onLockoutChanged;
    };

    // Returns false if the vendor HAL is not published (device without face).
    bool connect();

    // Returns a generation that must be passed back to clearEvents().
    uint64_t setEvents(Events events);
    void clearEvents(uint64_t generation);

    bool setActiveUser(int32_t userId);

    int64_t generateChallenge(uint32_t timeoutSec);
    bool revokeChallenge();
    bool authenticate(int64_t operationId);
    bool enroll(const std::vector<uint8_t>& hat, uint32_t timeoutSec,
                const std::vector<int32_t>& featuresToDisable);
    bool cancel();
    bool enumerate();
    bool remove(int32_t faceId);
    bool getFeature(int32_t feature, int32_t faceId, bool* enabled);
    bool setFeature(int32_t feature, bool enabled, const std::vector<uint8_t>& hat, int32_t faceId);
    // Empty when the vendor HAL cannot report one for the active user.
    std::optional<int64_t> getAuthenticatorId();
    bool resetLockout(const std::vector<uint8_t>& hat);

  private:
    class Callback;
    friend class Callback;

    ::android::sp<IBiometricsFace> hal();
    void dispatch(const std::function<void(const Events&)>& fn);

    std::mutex mLock;
    ::android::sp<IBiometricsFace> mHal;
    ::android::sp<Callback> mCallback;
    // Shared with the callbacks instead of copied on every event: dispatch
    // happens once per acquired frame.
    std::shared_ptr<const Events> mEvents;
    uint64_t mGeneration = 0;
};

}  // namespace aidl::android::hardware::biometrics::face
