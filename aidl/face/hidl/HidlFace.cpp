/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.face-service.motorola"

#include "HidlFace.h"

#include <android-base/logging.h>
#include <android/hardware/biometrics/face/1.0/IBiometricsFaceClientCallback.h>

#include <string>

namespace aidl::android::hardware::biometrics::face {

using ::android::hardware::hidl_string;
using ::android::hardware::hidl_vec;
using ::android::hardware::Return;
using ::android::hardware::Void;
using ::android::hardware::biometrics::face::V1_0::FaceAcquiredInfo;
using ::android::hardware::biometrics::face::V1_0::FaceError;
using ::android::hardware::biometrics::face::V1_0::IBiometricsFaceClientCallback;
using ::android::hardware::biometrics::face::V1_0::OptionalBool;
using ::android::hardware::biometrics::face::V1_0::OptionalUint64;
using ::android::hardware::biometrics::face::V1_0::Status;

// Cannot be a plain using-declaration: the AIDL enum of the same name is
// already declared in this namespace.
using HidlFeature = ::android::hardware::biometrics::face::V1_0::Feature;

namespace {

std::vector<int32_t> toVector(const hidl_vec<uint32_t>& in) {
    return std::vector<int32_t>(in.begin(), in.end());
}

}  // namespace

class HidlFace::Callback : public IBiometricsFaceClientCallback {
  public:
    explicit Callback(HidlFace* owner) : mOwner(owner) {}

    Return<void> onEnrollResult(uint64_t, uint32_t faceId, int32_t, uint32_t remaining) override {
        mOwner->dispatch([faceId, remaining](const Events& e) {
            if (e.onEnrollResult) e.onEnrollResult(static_cast<int32_t>(faceId),
                                                   static_cast<int32_t>(remaining));
        });
        return Void();
    }

    Return<void> onAuthenticated(uint64_t, uint32_t faceId, int32_t,
                                 const hidl_vec<uint8_t>& token) override {
        std::vector<uint8_t> hat(token.begin(), token.end());
        mOwner->dispatch([faceId, &hat](const Events& e) {
            if (e.onAuthenticated) e.onAuthenticated(static_cast<int32_t>(faceId), hat);
        });
        return Void();
    }

    Return<void> onAcquired(uint64_t, int32_t, FaceAcquiredInfo acquiredInfo,
                            int32_t vendorCode) override {
        mOwner->dispatch([acquiredInfo, vendorCode](const Events& e) {
            if (e.onAcquired) e.onAcquired(static_cast<int32_t>(acquiredInfo), vendorCode);
        });
        return Void();
    }

    Return<void> onError(uint64_t, int32_t, FaceError error, int32_t vendorCode) override {
        mOwner->dispatch([error, vendorCode](const Events& e) {
            if (e.onError) e.onError(static_cast<int32_t>(error), vendorCode);
        });
        return Void();
    }

    Return<void> onRemoved(uint64_t, const hidl_vec<uint32_t>& removed, int32_t) override {
        std::vector<int32_t> ids = toVector(removed);
        mOwner->dispatch([&ids](const Events& e) {
            if (e.onRemoved) e.onRemoved(ids);
        });
        return Void();
    }

    Return<void> onEnumerate(uint64_t, const hidl_vec<uint32_t>& faceIds, int32_t) override {
        std::vector<int32_t> ids = toVector(faceIds);
        mOwner->dispatch([&ids](const Events& e) {
            if (e.onEnumerate) e.onEnumerate(ids);
        });
        return Void();
    }

    Return<void> onLockoutChanged(uint64_t duration) override {
        mOwner->dispatch([duration](const Events& e) {
            if (e.onLockoutChanged) e.onLockoutChanged(duration);
        });
        return Void();
    }

  private:
    HidlFace* mOwner;
};

HidlFace::HidlFace() = default;

HidlFace::~HidlFace() = default;

bool HidlFace::connect() {
    {
        std::lock_guard lock(mLock);
        if (mHal) return true;
    }

    // The vendor service's init script passes no instance name, and the binary
    // carries no instance string, so which name it registers under cannot be
    // read statically. "default" is the usual HIDL choice and the one the init
    // service name (vendor.face-hal-1-0-default) points at; "faceauth" is the
    // suffix of the binary's own name, in case it registers under that.
    ::android::sp<IBiometricsFace> hal;
    for (const char* instance : {"default", "faceauth"}) {
        hal = IBiometricsFace::getService(instance);
        if (!hal) {
            // init() retries, so keep the misses out of the default log level.
            LOG(VERBOSE) << "Vendor face HAL has no instance \"" << instance << "\"";
            continue;
        }
        LOG(INFO) << "Found vendor face HAL instance \"" << instance << "\"";
        break;
    }
    if (!hal) return false;

    ::android::sp<Callback> callback = new Callback(this);
    uint64_t deviceId = 0;
    bool ok = false;
    Return<void> ret = hal->setCallback(callback, [&](const OptionalUint64& result) {
        if (result.status == Status::OK) {
            deviceId = result.value;
            ok = true;
        }
    });
    if (!ret.isOk() || !ok) {
        LOG(ERROR) << "Vendor face HAL rejected setCallback";
        return false;
    }

    std::lock_guard lock(mLock);
    mHal = hal;
    mCallback = callback;
    LOG(INFO) << "Connected to vendor face HAL, deviceId " << deviceId;
    return true;
}

uint64_t HidlFace::setEvents(Events events) {
    std::lock_guard lock(mLock);
    mEvents = std::make_shared<const Events>(std::move(events));
    return ++mGeneration;
}

void HidlFace::clearEvents(uint64_t generation) {
    std::lock_guard lock(mLock);
    if (mGeneration != generation) return;
    mEvents.reset();
    ++mGeneration;
}

::android::sp<IBiometricsFace> HidlFace::hal() {
    std::lock_guard lock(mLock);
    return mHal;
}

void HidlFace::dispatch(const std::function<void(const Events&)>& fn) {
    std::shared_ptr<const Events> events;
    {
        std::lock_guard lock(mLock);
        events = mEvents;
    }
    // Called without the lock: a handler may call back into this class.
    if (events) fn(*events);
}

bool HidlFace::setActiveUser(int32_t userId) {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;

    // The vendor HAL stores templates under the path it is given. Use the
    // directory the AIDL face HAL contract reserves for this.
    const std::string path = "/data/vendor_de/" + std::to_string(userId) + "/facedata";
    Return<Status> ret = hal->setActiveUser(userId, hidl_string(path));
    if (!ret.isOk() || ret != Status::OK) {
        LOG(ERROR) << "setActiveUser(" << userId << ") failed";
        return false;
    }
    return true;
}

int64_t HidlFace::generateChallenge(uint32_t timeoutSec) {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return -1;

    int64_t challenge = -1;
    Return<void> ret = hal->generateChallenge(timeoutSec, [&](const OptionalUint64& result) {
                                                  if (result.status == Status::OK) {
                                                      challenge = result.value;
                                                  }
                                              });
    if (!ret.isOk()) return -1;
    return challenge;
}

bool HidlFace::revokeChallenge() {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;
    Return<Status> ret = hal->revokeChallenge();
    return ret.isOk() && ret == Status::OK;
}

bool HidlFace::authenticate(int64_t operationId) {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;
    Return<Status> ret = hal->authenticate(static_cast<uint64_t>(operationId));
    return ret.isOk() && ret == Status::OK;
}

bool HidlFace::enroll(const std::vector<uint8_t>& hat, uint32_t timeoutSec,
                      const std::vector<int32_t>& featuresToDisable) {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;

    hidl_vec<uint8_t> token;
    token.setToExternal(const_cast<uint8_t*>(hat.data()), hat.size());

    hidl_vec<HidlFeature> disabled;
    disabled.resize(featuresToDisable.size());
    for (size_t i = 0; i < featuresToDisable.size(); i++) {
        disabled[i] = static_cast<HidlFeature>(featuresToDisable[i]);
    }

    Return<Status> ret = hal->enroll(token, timeoutSec, disabled);
    return ret.isOk() && ret == Status::OK;
}

bool HidlFace::cancel() {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;
    Return<Status> ret = hal->cancel();
    return ret.isOk() && ret == Status::OK;
}

bool HidlFace::enumerate() {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;
    Return<Status> ret = hal->enumerate();
    return ret.isOk() && ret == Status::OK;
}

bool HidlFace::remove(int32_t faceId) {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;
    Return<Status> ret = hal->remove(static_cast<uint32_t>(faceId));
    return ret.isOk() && ret == Status::OK;
}

bool HidlFace::getFeature(int32_t feature, int32_t faceId, bool* enabled) {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;

    bool value = false;
    bool ok = false;
    Return<void> ret = hal->getFeature(static_cast<HidlFeature>(feature),
                                       static_cast<uint32_t>(faceId),
                                       [&](const OptionalBool& result) {
                                           if (result.status == Status::OK) {
                                               value = result.value;
                                               ok = true;
                                           }
                                       });
    if (!ret.isOk() || !ok) return false;
    *enabled = value;
    return true;
}

bool HidlFace::setFeature(int32_t feature, bool enabled, const std::vector<uint8_t>& hat,
                          int32_t faceId) {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;

    hidl_vec<uint8_t> token;
    token.setToExternal(const_cast<uint8_t*>(hat.data()), hat.size());
    Return<Status> ret = hal->setFeature(static_cast<HidlFeature>(feature), enabled, token,
                                         static_cast<uint32_t>(faceId));
    return ret.isOk() && ret == Status::OK;
}

std::optional<int64_t> HidlFace::getAuthenticatorId() {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return std::nullopt;

    std::optional<int64_t> id;
    Return<void> ret = hal->getAuthenticatorId([&](const OptionalUint64& result) {
        if (result.status == Status::OK) id = static_cast<int64_t>(result.value);
    });
    // A dead vendor process never runs the callback, so id stays empty.
    if (!ret.isOk()) return std::nullopt;
    return id;
}

bool HidlFace::resetLockout(const std::vector<uint8_t>& hat) {
    ::android::sp<IBiometricsFace> hal = this->hal();
    if (!hal) return false;

    hidl_vec<uint8_t> token;
    token.setToExternal(const_cast<uint8_t*>(hat.data()), hat.size());
    Return<Status> ret = hal->resetLockout(token);
    return ret.isOk() && ret == Status::OK;
}

}  // namespace aidl::android::hardware::biometrics::face
