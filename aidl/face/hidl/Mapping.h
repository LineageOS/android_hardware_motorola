/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include <aidl/android/hardware/biometrics/face/AcquiredInfo.h>
#include <aidl/android/hardware/biometrics/face/Error.h>
#include <aidl/android/hardware/biometrics/face/Feature.h>
#include <aidl/android/hardware/keymaster/HardwareAuthToken.h>

namespace aidl::android::hardware::biometrics::face {

namespace keymaster = aidl::android::hardware::keymaster;

// android.hardware.biometrics.face@1.0::Feature
constexpr int32_t kHidlFeatureRequireAttention = 1;
constexpr int32_t kHidlFeatureRequireDiversity = 2;

// android.hardware.biometrics.face@1.0::FaceError
constexpr int32_t kHidlErrorLockout = 7;
constexpr int32_t kHidlErrorLockoutPermanent = 9;
constexpr int32_t kHidlErrorVendor = 8;

// FaceAcquiredInfo is the one enum whose numbering differs: HIDL starts at
// GOOD, AIDL has UNKNOWN first, so everything shifts by one. The order itself
// is identical.
inline AcquiredInfo toAcquiredInfo(int32_t hidl) {
    if (hidl < 0 || hidl > 22) return AcquiredInfo::UNKNOWN;
    return static_cast<AcquiredInfo>(hidl + 1);
}

// Lockout is not an error in AIDL; it is signalled with the onLockout* calls.
// Returning nullopt means "handled elsewhere".
inline std::optional<Error> toError(int32_t hidl) {
    switch (hidl) {
        case 1:
            return Error::HW_UNAVAILABLE;
        case 2:
            return Error::UNABLE_TO_PROCESS;
        case 3:
            return Error::TIMEOUT;
        case 4:
            return Error::NO_SPACE;
        case 5:
            return Error::CANCELED;
        case 6:
            return Error::UNABLE_TO_REMOVE;
        case kHidlErrorLockout:
        case kHidlErrorLockoutPermanent:
            return std::nullopt;
        case kHidlErrorVendor:
            return Error::VENDOR;
        default:
            return Error::UNABLE_TO_PROCESS;
    }
}

inline int32_t toHidlFeature(Feature feature) {
    switch (feature) {
        case Feature::REQUIRE_ATTENTION:
            return kHidlFeatureRequireAttention;
        case Feature::REQUIRE_DIVERSE_POSES:
            return kHidlFeatureRequireDiversity;
        default:
            // DEBUG has no vendor HAL equivalent.
            return 0;
    }
}

// hw_auth_token_t, as HardwareAuthTokenUtils.toByteArray() builds it for a
// HIDL HAL: one version byte, then challenge/userId/authenticatorId in native
// (little-endian) order, then authenticatorType and timestamp in network order,
// then the 32 byte HMAC.
constexpr size_t kHardwareAuthTokenSize = 69;

inline void putLe64(uint8_t* out, uint64_t value) {
    for (int i = 0; i < 8; i++) out[i] = static_cast<uint8_t>(value >> (8 * i));
}

inline void putBe32(uint8_t* out, uint32_t value) {
    for (int i = 0; i < 4; i++) out[i] = static_cast<uint8_t>(value >> (8 * (3 - i)));
}

inline void putBe64(uint8_t* out, uint64_t value) {
    for (int i = 0; i < 8; i++) out[i] = static_cast<uint8_t>(value >> (8 * (7 - i)));
}

inline uint64_t getLe64(const uint8_t* in) {
    uint64_t value = 0;
    for (int i = 0; i < 8; i++) value |= static_cast<uint64_t>(in[i]) << (8 * i);
    return value;
}

inline uint32_t getBe32(const uint8_t* in) {
    uint32_t value = 0;
    for (int i = 0; i < 4; i++) value = (value << 8) | in[i];
    return value;
}

inline uint64_t getBe64(const uint8_t* in) {
    uint64_t value = 0;
    for (int i = 0; i < 8; i++) value = (value << 8) | in[i];
    return value;
}

inline std::vector<uint8_t> toHidlHat(const keymaster::HardwareAuthToken& hat) {
    std::vector<uint8_t> out(kHardwareAuthTokenSize, 0);
    out[0] = 0;  // version, absent from the AIDL struct
    putLe64(out.data() + 1, static_cast<uint64_t>(hat.challenge));
    putLe64(out.data() + 9, static_cast<uint64_t>(hat.userId));
    putLe64(out.data() + 17, static_cast<uint64_t>(hat.authenticatorId));
    putBe32(out.data() + 25, static_cast<uint32_t>(hat.authenticatorType));
    putBe64(out.data() + 29, static_cast<uint64_t>(hat.timestamp.milliSeconds));
    std::copy(hat.mac.begin(), hat.mac.end(), out.begin() + 37);
    return out;
}

inline keymaster::HardwareAuthToken fromHidlHat(const std::vector<uint8_t>& in) {
    // A malformed token leaves everything zeroed, which the framework rejects.
    keymaster::HardwareAuthToken hat{};
    if (in.size() < kHardwareAuthTokenSize) return hat;

    const uint8_t* data = in.data();
    hat.challenge = static_cast<int64_t>(getLe64(data + 1));
    hat.userId = static_cast<int64_t>(getLe64(data + 9));
    hat.authenticatorId = static_cast<int64_t>(getLe64(data + 17));
    hat.authenticatorType =
            static_cast<keymaster::HardwareAuthenticatorType>(getBe32(data + 25));
    hat.timestamp.milliSeconds = static_cast<int64_t>(getBe64(data + 29));
    std::copy_n(data + 37, 32, hat.mac.begin());
    return hat;
}

}  // namespace aidl::android::hardware::biometrics::face
