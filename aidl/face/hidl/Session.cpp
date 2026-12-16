/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.face-service.motorola"

#include "Session.h"

#include <android-base/logging.h>

#include <aidl/android/hardware/biometrics/common/BnCancellationSignal.h>

#include <algorithm>
#include <functional>

#include "Mapping.h"

namespace aidl::android::hardware::biometrics::face {

namespace {

// Same values the framework used for these HIDL HALs before the AIDL
// conversion (HidlToAidlSessionAdapter).
constexpr uint32_t kChallengeTimeoutSec = 600;
constexpr uint32_t kEnrollTimeoutSec = 75;
constexpr auto kLockoutTimedDurationMs = 30000L;

// A cancellation signal backed by the vendor HAL's cancel(), so the framework
// can abort an in-flight enroll/authenticate.
class Cancellation : public common::BnCancellationSignal {
  public:
    explicit Cancellation(std::function<void()> onCancel) : mOnCancel(std::move(onCancel)) {}

    ndk::ScopedAStatus cancel() override {
        if (!mCancelled.exchange(true) && mOnCancel) mOnCancel();
        return ndk::ScopedAStatus::ok();
    }

  private:
    std::atomic<bool> mCancelled{false};
    std::function<void()> mOnCancel;
};

AuthenticationFrame authenticationFrame(AcquiredInfo info, int32_t vendorCode) {
    AuthenticationFrame frame;
    frame.data.acquiredInfo = info;
    frame.data.vendorCode = vendorCode;
    return frame;
}

EnrollmentFrame enrollmentFrame(AcquiredInfo info, int32_t vendorCode, EnrollmentStage stage) {
    EnrollmentFrame frame;
    frame.stage = stage;
    frame.data.acquiredInfo = info;
    frame.data.vendorCode = vendorCode;
    return frame;
}

}  // namespace

Session::Session(std::shared_ptr<HidlFace> hal, int32_t userId,
                 std::shared_ptr<ISessionCallback> cb)
    : mHal(std::move(hal)), mState(std::make_shared<SessionState>()) {
    mState->userId = userId;
    mState->cb = std::move(cb);

    std::shared_ptr<SessionState> state = mState;

    // The vendor HAL has a single client slot: every callback is routed to the
    // session that is currently registered.
    mGeneration = mHal->setEvents({
            .onEnrollResult =
                    [state](int32_t faceId, int32_t remaining) {
                        state->enrollmentId = faceId;
                        if (remaining == 0) {
                            state->enrolling = false;
                            state->cb->onEnrollmentFrame(enrollmentFrame(
                                    AcquiredInfo::GOOD, 0, EnrollmentStage::ENROLLMENT_FINISHED));
                        }
                        state->cb->onEnrollmentProgress(faceId, remaining);
                    },
            .onAuthenticated =
                    [state](int32_t faceId, const std::vector<uint8_t>& hat) {
                        state->authenticating = false;
                        if (faceId == 0) {
                            state->cb->onAuthenticationFailed();
                            return;
                        }
                        state->enrollmentId = faceId;
                        state->cb->onAuthenticationSucceeded(faceId, fromHidlHat(hat));
                    },
            .onAcquired =
                    [state](int32_t acquiredInfo, int32_t vendorCode) {
                        AcquiredInfo info = toAcquiredInfo(acquiredInfo);
                        if (state->enrolling) {
                            state->cb->onEnrollmentFrame(enrollmentFrame(
                                    info, vendorCode, EnrollmentStage::HOLD_STILL_IN_CENTER));
                        } else if (state->authenticating) {
                            state->cb->onAuthenticationFrame(authenticationFrame(info, vendorCode));
                        }
                    },
            .onError =
                    [state](int32_t error, int32_t vendorCode) {
                        // Any error ends the operation in flight.
                        state->enrolling = false;
                        state->authenticating = false;
                        if (error == kHidlErrorLockout) {
                            state->cb->onLockoutTimed(kLockoutTimedDurationMs);
                        } else if (error == kHidlErrorLockoutPermanent) {
                            state->cb->onLockoutPermanent();
                        } else if (std::optional<Error> mapped = toError(error)) {
                            state->cb->onError(*mapped, vendorCode);
                        }
                    },
            .onRemoved =
                    [state](const std::vector<int32_t>& removed) {
                        state->enrollmentId = 0;
                        state->cb->onEnrollmentsRemoved(removed);
                    },
            .onEnumerate =
                    [state](const std::vector<int32_t>& faceIds) {
                        if (!faceIds.empty()) state->enrollmentId = faceIds.front();
                        state->cb->onEnrollmentsEnumerated(faceIds);
                    },
            .onLockoutChanged =
                    [state](uint64_t duration) {
                        if (duration == 0) {
                            state->cb->onLockoutCleared();
                        } else if (duration == UINT64_MAX) {
                            state->cb->onLockoutPermanent();
                        } else {
                            state->cb->onLockoutTimed(static_cast<int64_t>(duration));
                        }
                    },
    });
}

Session::~Session() {
    mHal->clearEvents(mGeneration);
}

bool Session::prepare() {
    // Also fails when the vendor HAL is gone.
    if (!mHal->setActiveUser(mState->userId)) {
        mState->cb->onError(Error::HW_UNAVAILABLE, 0);
        return false;
    }
    return true;
}

std::shared_ptr<common::ICancellationSignal> Session::cancellation() {
    std::shared_ptr<HidlFace> hal = mHal;
    return ndk::SharedRefBase::make<Cancellation>([hal] { hal->cancel(); });
}

ndk::ScopedAStatus Session::generateChallenge() {
    // The vendor trusted app issues the challenge for the user it was last
    // pointed at, and that challenge is what the HAT for enroll() or
    // resetLockout() is later checked against.
    if (!prepare()) return ndk::ScopedAStatus::ok();

    int64_t challenge = mHal->generateChallenge(kChallengeTimeoutSec);
    if (challenge < 0) {
        mState->cb->onError(Error::HW_UNAVAILABLE, 0);
        return ndk::ScopedAStatus::ok();
    }
    mState->cb->onChallengeGenerated(challenge);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::revokeChallenge(int64_t challenge) {
    // The pending challenge is per user, so revoke this session's.
    if (!prepare()) return ndk::ScopedAStatus::ok();

    mHal->revokeChallenge();
    mState->cb->onChallengeRevoked(challenge);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getEnrollmentConfig(EnrollmentType,
                                                std::vector<EnrollmentStageConfig>* return_val) {
    // The vendor engine does not expose an enrollment stage configuration.
    *return_val = {};
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enroll(const keymaster::HardwareAuthToken& hat, EnrollmentType,
                                   const std::vector<Feature>& features,
                                   const std::optional<NativeHandle>& /*previewSurface*/,
                                   std::shared_ptr<common::ICancellationSignal>* return_val) {
    *return_val = cancellation();
    if (mClosed) return ndk::ScopedAStatus::ok();
    if (!prepare()) return ndk::ScopedAStatus::ok();

    // AIDL lists the features to enable, HIDL takes the ones to disable. Keep
    // the vendor default for REQUIRE_ATTENTION and only relax diversity.
    bool diverse = std::find(features.begin(), features.end(),
                             Feature::REQUIRE_DIVERSE_POSES) != features.end();
    std::vector<int32_t> disabled;
    if (!diverse) disabled.push_back(kHidlFeatureRequireDiversity);

    mState->enrolling = true;
    if (!mHal->enroll(toHidlHat(hat), kEnrollTimeoutSec, disabled)) {
        mState->enrolling = false;
        mState->cb->onError(Error::UNABLE_TO_PROCESS, 0);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::authenticate(
        int64_t operationId, std::shared_ptr<common::ICancellationSignal>* return_val) {
    *return_val = cancellation();
    if (mClosed) return ndk::ScopedAStatus::ok();
    if (!prepare()) return ndk::ScopedAStatus::ok();

    mState->authenticating = true;
    if (!mHal->authenticate(operationId)) {
        mState->authenticating = false;
        mState->cb->onError(Error::UNABLE_TO_PROCESS, 0);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::detectInteraction(
        std::shared_ptr<common::ICancellationSignal>* return_val) {
    *return_val = cancellation();
    // getSensorProps() advertises supportsDetectInteraction = false.
    mState->cb->onError(Error::UNABLE_TO_PROCESS, 0);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enumerateEnrollments() {
    if (!prepare()) return ndk::ScopedAStatus::ok();
    if (!mHal->enumerate()) mState->cb->onEnrollmentsEnumerated({});
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::removeEnrollments(const std::vector<int32_t>& enrollmentIds) {
    if (enrollmentIds.empty() || !prepare()) {
        mState->cb->onEnrollmentsRemoved(enrollmentIds);
        return ndk::ScopedAStatus::ok();
    }
    // The vendor HAL removes one template per call; 0 removes everything.
    for (int32_t id : enrollmentIds) {
        if (!mHal->remove(id)) {
            mState->cb->onError(Error::UNABLE_TO_REMOVE, 0);
            return ndk::ScopedAStatus::ok();
        }
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getFeatures() {
    if (!prepare()) return ndk::ScopedAStatus::ok();

    std::vector<Feature> enabled;
    int32_t id = faceId();
    if (id == 0) {
        // No enrollment for this user: the framework cannot have features.
        mState->cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return ndk::ScopedAStatus::ok();
    }

    // Both features are on unless the vendor engine reports them off.
    bool attention = true;
    mHal->getFeature(kHidlFeatureRequireAttention, id, &attention);
    if (attention) enabled.push_back(Feature::REQUIRE_ATTENTION);

    bool diversity = true;
    mHal->getFeature(kHidlFeatureRequireDiversity, id, &diversity);
    if (diversity) enabled.push_back(Feature::REQUIRE_DIVERSE_POSES);

    mState->cb->onFeaturesRetrieved(enabled);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::setFeature(const keymaster::HardwareAuthToken& hat, Feature feature,
                                       bool enabled) {
    int32_t id = faceId();
    int32_t hidlFeature = toHidlFeature(feature);
    if (id == 0 || hidlFeature == 0 || !prepare() ||
        !mHal->setFeature(hidlFeature, enabled, toHidlHat(hat), id)) {
        mState->cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return ndk::ScopedAStatus::ok();
    }
    mState->cb->onFeatureSet(feature);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getAuthenticatorId() {
    // The id lives in the vendor trusted app and is issued per user, so the
    // engine has to be pointed at this session's user before it can be read.
    if (!prepare()) return ndk::ScopedAStatus::ok();

    std::optional<int64_t> id = mHal->getAuthenticatorId();
    if (!id) {
        mState->cb->onError(Error::HW_UNAVAILABLE, 0);
        return ndk::ScopedAStatus::ok();
    }
    mState->cb->onAuthenticatorIdRetrieved(*id);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::invalidateAuthenticatorId() {
    // HIDL 1.0 has no call to rotate the id. Report the engine's current one,
    // after the same per-user switch, so the value the framework caches keeps
    // matching the id the engine puts into authentication tokens.
    if (!prepare()) return ndk::ScopedAStatus::ok();

    std::optional<int64_t> id = mHal->getAuthenticatorId();
    if (!id) {
        mState->cb->onError(Error::HW_UNAVAILABLE, 0);
        return ndk::ScopedAStatus::ok();
    }
    mState->cb->onAuthenticatorIdInvalidated(*id);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::resetLockout(const keymaster::HardwareAuthToken& hat) {
    // Lockout is tracked per user; the HAT is only accepted for the user the
    // engine is currently pointed at.
    if (!prepare()) return ndk::ScopedAStatus::ok();

    if (!mHal->resetLockout(toHidlHat(hat))) {
        mState->cb->onError(Error::UNABLE_TO_PROCESS, 0);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::close() {
    mClosed = true;
    mState->enrolling = false;
    mState->authenticating = false;
    mHal->clearEvents(mGeneration);
    mState->cb->onSessionClosed();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::authenticateWithContext(
        int64_t operationId, const common::OperationContext&,
        std::shared_ptr<common::ICancellationSignal>* return_val) {
    return authenticate(operationId, return_val);
}

ndk::ScopedAStatus Session::enrollWithContext(
        const keymaster::HardwareAuthToken& hat, EnrollmentType enrollmentType,
        const std::vector<Feature>& features, const std::optional<NativeHandle>& previewSurface,
        const common::OperationContext&,
        std::shared_ptr<common::ICancellationSignal>* return_val) {
    return enroll(hat, enrollmentType, features, previewSurface, return_val);
}

ndk::ScopedAStatus Session::detectInteractionWithContext(
        const common::OperationContext&, std::shared_ptr<common::ICancellationSignal>* return_val) {
    return detectInteraction(return_val);
}

ndk::ScopedAStatus Session::onContextChanged(const common::OperationContext&) {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enrollWithOptions(
        const FaceEnrollOptions& options,
        std::shared_ptr<common::ICancellationSignal>* return_val) {
    return enroll(options.hardwareAuthToken, options.enrollmentType, options.features,
                  options.nativeHandlePreview, return_val);
}

}  // namespace aidl::android::hardware::biometrics::face
