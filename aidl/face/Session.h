/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include <aidl/android/hardware/biometrics/face/BnSession.h>
#include <aidl/android/hardware/biometrics/face/ISessionCallback.h>

#include "Shared.h"
#include "core/TemplateStore.h"

struct ANativeWindow;

namespace aidl::android::hardware::biometrics::face {

namespace common = aidl::android::hardware::biometrics::common;
namespace keymaster = aidl::android::hardware::keymaster;

using aidl::android::hardware::common::NativeHandle;

class Operation;

class Session : public BnSession {
  public:
    Session(std::shared_ptr<Shared> shared, int32_t userId, std::shared_ptr<ISessionCallback> cb);
    ~Session() override;

    ndk::ScopedAStatus generateChallenge() override;
    ndk::ScopedAStatus revokeChallenge(int64_t challenge) override;
    ndk::ScopedAStatus getEnrollmentConfig(EnrollmentType enrollmentType,
                                          std::vector<EnrollmentStageConfig>* return_val) override;
    ndk::ScopedAStatus enroll(const keymaster::HardwareAuthToken& hat, EnrollmentType enrollmentType,
                              const std::vector<Feature>& features,
                              const std::optional<NativeHandle>& previewSurface,
                              std::shared_ptr<common::ICancellationSignal>* return_val) override;
    ndk::ScopedAStatus authenticate(
            int64_t operationId, std::shared_ptr<common::ICancellationSignal>* return_val) override;
    ndk::ScopedAStatus detectInteraction(
            std::shared_ptr<common::ICancellationSignal>* return_val) override;
    ndk::ScopedAStatus enumerateEnrollments() override;
    ndk::ScopedAStatus removeEnrollments(const std::vector<int32_t>& enrollmentIds) override;
    ndk::ScopedAStatus getFeatures() override;
    ndk::ScopedAStatus setFeature(const keymaster::HardwareAuthToken& hat, Feature feature,
                                  bool enabled) override;
    ndk::ScopedAStatus getAuthenticatorId() override;
    ndk::ScopedAStatus invalidateAuthenticatorId() override;
    ndk::ScopedAStatus resetLockout(const keymaster::HardwareAuthToken& hat) override;
    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus authenticateWithContext(
            int64_t operationId, const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* return_val) override;
    ndk::ScopedAStatus enrollWithContext(
            const keymaster::HardwareAuthToken& hat, EnrollmentType enrollmentType,
            const std::vector<Feature>& features, const std::optional<NativeHandle>& previewSurface,
            const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* return_val) override;
    ndk::ScopedAStatus detectInteractionWithContext(
            const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* return_val) override;
    ndk::ScopedAStatus onContextChanged(const common::OperationContext& context) override;
    ndk::ScopedAStatus enrollWithOptions(
            const FaceEnrollOptions& options,
            std::shared_ptr<common::ICancellationSignal>* return_val) override;

  private:
    friend class Operation;

    // `preview` is the surface the framework wants the live preview drawn into, or
    // nullptr when none was given.
    ndk::ScopedAStatus enrollImpl(const keymaster::HardwareAuthToken& hat, ANativeWindow* preview,
                                  std::shared_ptr<common::ICancellationSignal>* return_val);

    std::shared_ptr<common::ICancellationSignal> startOperation(
            std::shared_ptr<Operation> op);
    void cancelCurrent();
    void persistLockout();
    // Pushes the lockout state to the framework. Returns true when locked out.
    bool reportLockout(int64_t now);
    void runEnroll(Operation& op, int32_t enrollmentId);
    void runAuthenticate(Operation& op);

    std::shared_ptr<Shared> mShared;
    int32_t mUserId;
    std::shared_ptr<ISessionCallback> mCb;
    motoface::TemplateStore mStore;

    std::mutex mMutex;  // guards mOp, mEnrollmentId, mLockout
    std::shared_ptr<Operation> mOp;
    std::optional<int32_t> mEnrollmentId;
    motoface::LockoutTracker mLockout;
    bool mReenrollRequired = false;
    std::atomic<bool> mClosed{false};
};

}  // namespace aidl::android::hardware::biometrics::face
