/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.biometrics.face-service.arcsoft.motorola"

#include "Session.h"

#include <android-base/logging.h>

#include <aidl/android/hardware/biometrics/common/BnCancellationSignal.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <thread>

#include "FrameSource.h"
#include "PreviewRenderer.h"
#include "core/ReplayGuard.h"

namespace aidl::android::hardware::biometrics::face {

namespace {

constexpr int64_t kEnrollTimeoutMs = 75000;
// The vendor path never fed ArcSoft faster than one frame per 80 ms.
constexpr int64_t kMinFrameIntervalMs = 80;

motoface::AuthTokenView toView(const keymaster::HardwareAuthToken& hat) {
    motoface::AuthTokenView v;
    v.challenge = hat.challenge;
    v.authenticatorType = static_cast<int32_t>(hat.authenticatorType);
    v.mac = hat.mac;
    return v;
}

}  // namespace

// One enroll/authenticate run: a worker thread, the frame source feeding it and
// a single-slot frame queue (the newest frame wins, old ones are dropped).
class Operation : public common::BnCancellationSignal {
  public:
    Operation(std::unique_ptr<FrameSource> source, std::shared_ptr<ISessionCallback> cb)
        : mSource(std::move(source)), mCb(std::move(cb)) {}

    ~Operation() override {
        cancelAndJoin();
        stopPreview();
    }

    // Must be set before start(). The renderer holds its own surface reference.
    void setPreview(std::unique_ptr<PreviewRenderer> preview) { mPreview = std::move(preview); }

    // Stops drawing (idempotent). The renderer stays allocated so a late camera
    // callback can still call submit() safely; it just does nothing.
    void stopPreview() {
        if (mPreview) mPreview->stop();
    }

    // Runs `body` on a worker thread once frames are flowing. Returns false when
    // the camera could not be started.
    bool start(std::function<void(Operation&)> body) {
        bool ok = mSource->start([this](motoface::Nv21Frame&& f) {
            // Camera thread: hand a copy to the preview (non-blocking) before the
            // frame moves to the engine slot.
            if (mPreview) mPreview->submit(f);
            std::lock_guard lock(mMutex);
            mFrame = std::move(f);
            mHasFrame = true;
            mCv.notify_one();
        });
        if (!ok) return false;
        mThread = std::thread([this, body = std::move(body)] {
            body(*this);
            mSource->stop();
            stopPreview();
            if (cancelled() && !mEnded) mCb->onError(Error::CANCELED, 0);
        });
        return true;
    }

    // ICancellationSignal
    ndk::ScopedAStatus cancel() override {
        cancelAndJoin();
        return ndk::ScopedAStatus::ok();
    }

    bool cancelled() const { return mCancelled.load(); }
    // The operation reached a terminal callback on its own: do not add CANCELED.
    // The preview stops first, so nothing is drawn after the framework is told the
    // enrollment is over (it releases the surface right after).
    void markEnded() {
        mEnded = true;
        stopPreview();
    }

    bool waitFrame(motoface::Nv21Frame* out, std::chrono::milliseconds timeout) {
        std::unique_lock lock(mMutex);
        mCv.wait_for(lock, timeout, [this] { return mHasFrame || mCancelled.load(); });
        if (!mHasFrame || mCancelled.load()) return false;
        *out = std::move(mFrame);
        mHasFrame = false;
        return true;
    }

    ISessionCallback& cb() { return *mCb; }

  private:
    void cancelAndJoin() {
        {
            std::lock_guard lock(mMutex);
            mCancelled = true;
            mCv.notify_all();
        }
        if (mThread.joinable() && std::this_thread::get_id() != mThread.get_id()) mThread.join();
    }

    std::unique_ptr<FrameSource> mSource;
    std::unique_ptr<PreviewRenderer> mPreview;
    std::shared_ptr<ISessionCallback> mCb;
    std::thread mThread;
    std::mutex mMutex;
    std::condition_variable mCv;
    motoface::Nv21Frame mFrame;
    bool mHasFrame = false;
    std::atomic<bool> mCancelled{false};
    std::atomic<bool> mEnded{false};
};

Session::Session(std::shared_ptr<Shared> shared, int32_t userId,
                 std::shared_ptr<ISessionCallback> cb)
    : mShared(std::move(shared)),
      mUserId(userId),
      mCb(std::move(cb)),
      mStore(mShared->userDir(userId)) {
    motoface::LockoutRecord rec = mStore.loadLockout();
    mLockout.restore(rec.failures, rec.permanent);

    std::string error;
    std::optional<motoface::StoredFace> stored = mStore.load(&error);
    std::vector<motoface::FeatureBlob> features;
    if (stored) {
        features = stored->features;
        if (mShared->engine->setTemplates(features)) {
            mEnrollmentId = stored->enrollmentId;
        } else {
            LOG(ERROR) << "SDK rejected the stored templates of user " << mUserId;
            mReenrollRequired = true;
        }
    } else {
        mShared->engine->setTemplates({});
        if (!error.empty()) {
            LOG(ERROR) << "Stored face of user " << mUserId << " unusable: " << error;
            mReenrollRequired = true;
        }
    }
}

Session::~Session() {
    cancelCurrent();
}

void Session::cancelCurrent() {
    std::shared_ptr<Operation> op;
    {
        std::lock_guard lock(mMutex);
        op = std::move(mOp);
    }
    if (op) op->cancel();
}

std::shared_ptr<common::ICancellationSignal> Session::startOperation(
        std::shared_ptr<Operation> op) {
    std::lock_guard lock(mMutex);
    mOp = op;
    return op;
}

void Session::persistLockout() {
    if (!mStore.saveLockout({mLockout.failures(), mLockout.permanent()})) {
        LOG(ERROR) << "Could not persist the lockout counter";
    }
}

bool Session::reportLockout(int64_t now) {
    int64_t remaining = 0;
    motoface::LockoutTracker::State s;
    {
        std::lock_guard lock(mMutex);
        s = mLockout.state(now, &remaining);
    }
    if (s == motoface::LockoutTracker::State::Permanent) {
        mCb->onLockoutPermanent();
        return true;
    }
    if (s == motoface::LockoutTracker::State::Timed) {
        mCb->onLockoutTimed(remaining);
        return true;
    }
    return false;
}

ndk::ScopedAStatus Session::generateChallenge() {
    int64_t challenge;
    {
        std::lock_guard lock(mShared->challengeMutex);
        challenge = mShared->challenges.generate(nowMs());
    }
    if (challenge == 0) {
        mCb->onError(Error::HW_UNAVAILABLE, 0);
    } else {
        mCb->onChallengeGenerated(challenge);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::revokeChallenge(int64_t challenge) {
    {
        std::lock_guard lock(mShared->challengeMutex);
        mShared->challenges.revoke(challenge);
    }
    mCb->onChallengeRevoked(challenge);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getEnrollmentConfig(EnrollmentType,
                                                std::vector<EnrollmentStageConfig>* return_val) {
    return_val->clear();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enroll(const keymaster::HardwareAuthToken& hat, EnrollmentType,
                                   const std::vector<Feature>&,
                                   const std::optional<NativeHandle>& previewSurface,
                                   std::shared_ptr<common::ICancellationSignal>* return_val) {
    // The deprecated NativeHandle preview cannot be turned into a window from here;
    // since V5 the framework sends a Surface through enrollWithOptions().
    if (previewSurface.has_value()) {
        LOG(INFO) << "Legacy NativeHandle preview ignored; the preview needs enrollWithOptions";
    }
    return enrollImpl(hat, nullptr, return_val);
}

ndk::ScopedAStatus Session::enrollImpl(const keymaster::HardwareAuthToken& hat,
                                       ANativeWindow* preview,
                                       std::shared_ptr<common::ICancellationSignal>* return_val) {
    *return_val = nullptr;
    if (mClosed) return ndk::ScopedAStatus::ok();

    std::string why;
    bool valid;
    {
        std::lock_guard lock(mShared->challengeMutex);
        valid = mShared->challenges.validate(toView(hat), nowMs(), &why);
    }
    if (!valid) {
        LOG(WARNING) << "Rejecting enroll: " << why;
        mCb->onError(Error::UNABLE_TO_PROCESS, 0);
        return ndk::ScopedAStatus::ok();
    }
    {
        std::lock_guard lock(mMutex);
        if (mEnrollmentId) {  // maxEnrollmentsPerUser = 1; the framework removes first
            mCb->onError(Error::NO_SPACE, 0);
            return ndk::ScopedAStatus::ok();
        }
    }

    cancelCurrent();
    auto source = createFrameSource();
    if (source == nullptr) {
        mCb->onError(Error::HW_UNAVAILABLE, 0);
        return ndk::ScopedAStatus::ok();
    }
    auto op = ndk::SharedRefBase::make<Operation>(std::move(source), mCb);
    if (preview != nullptr) {
        op->setPreview(std::make_unique<PreviewRenderer>(preview));
    }
    const int32_t enrollmentId = motoface::TemplateStore::randomEnrollmentId();
    if (!op->start([this, enrollmentId](Operation& o) { runEnroll(o, enrollmentId); })) {
        mCb->onError(Error::HW_UNAVAILABLE, 0);
        return ndk::ScopedAStatus::ok();
    }
    *return_val = startOperation(op);
    return ndk::ScopedAStatus::ok();
}

void Session::runEnroll(Operation& op, int32_t enrollmentId) {
    motoface::ArcEngine& engine = *mShared->engine;
    engine.beginEnrollment();
    const int64_t deadline = nowMs() + kEnrollTimeoutMs;
    int64_t lastProcessed = 0;

    while (!op.cancelled()) {
        if (nowMs() > deadline) {
            op.markEnded();
            op.cb().onError(Error::TIMEOUT, 0);
            return;
        }
        motoface::Nv21Frame frame;
        if (!op.waitFrame(&frame, std::chrono::milliseconds(100))) continue;
        if (nowMs() - lastProcessed < kMinFrameIntervalMs) continue;
        lastProcessed = nowMs();

        motoface::EnrollResult r = engine.enrollFrame(frame);
        switch (r.state) {
            case motoface::EnrollState::NoFace: {
                EnrollmentFrame f;
                f.data.acquiredInfo = AcquiredInfo::NOT_DETECTED;
                f.data.vendorCode = r.sdkStatus;
                op.cb().onEnrollmentFrame(f);
                break;
            }
            case motoface::EnrollState::Rejected: {
                // A face was found but the extractor refused the frame. Like the
                // vendor app, keep going; only the timeout ends the attempt. The
                // SDK status is passed as the vendor code and logged so the
                // meaning of each code can be learnt from real runs.
                LOG(INFO) << "Enrollment frame rejected, sdk="
                          << motoface::arc::statusText(r.sdkStatus)
                          << (r.partialFace ? " (vendor: partial face)" : "");
                EnrollmentFrame f;
                f.data.acquiredInfo = AcquiredInfo::INSUFFICIENT;
                f.data.vendorCode = r.sdkStatus;
                op.cb().onEnrollmentFrame(f);
                break;
            }
            case motoface::EnrollState::NeedMore: {
                int32_t remaining = std::max(1, r.framesRequired - r.framesAccepted);
                op.cb().onEnrollmentProgress(enrollmentId, remaining);
                break;
            }
            case motoface::EnrollState::Completed: {
                motoface::StoredFace stored;
                stored.enrollmentId = enrollmentId;
                stored.features = std::move(r.features);
                op.markEnded();
                if (!mStore.save(stored)) {
                    LOG(ERROR) << "Could not store the new face; discarding it";
                    engine.setTemplates({});
                    op.cb().onError(Error::UNABLE_TO_PROCESS, 0);
                    return;
                }
                {
                    std::lock_guard lock(mMutex);
                    mEnrollmentId = enrollmentId;
                    mReenrollRequired = false;
                    mLockout.reset();
                }
                persistLockout();
                op.cb().onEnrollmentProgress(enrollmentId, 0);
                return;
            }
            case motoface::EnrollState::Error:
                LOG(ERROR) << "Enrollment SDK error " << motoface::arc::statusText(r.sdkStatus);
                op.markEnded();
                op.cb().onError(Error::UNABLE_TO_PROCESS, r.sdkStatus);
                return;
        }
    }
}

ndk::ScopedAStatus Session::authenticate(int64_t /*operationId*/,
                                         std::shared_ptr<common::ICancellationSignal>* return_val) {
    *return_val = nullptr;
    if (mClosed) return ndk::ScopedAStatus::ok();

    {
        std::lock_guard lock(mMutex);
        if (mReenrollRequired) {
            mCb->onError(Error::REENROLL_REQUIRED, 0);
            return ndk::ScopedAStatus::ok();
        }
        if (!mEnrollmentId) {
            mCb->onError(Error::UNABLE_TO_PROCESS, 0);
            return ndk::ScopedAStatus::ok();
        }
    }
    if (reportLockout(nowMs())) return ndk::ScopedAStatus::ok();

    cancelCurrent();
    auto source = createFrameSource();
    if (source == nullptr) {
        mCb->onError(Error::HW_UNAVAILABLE, 0);
        return ndk::ScopedAStatus::ok();
    }
    auto op = ndk::SharedRefBase::make<Operation>(std::move(source), mCb);
    if (!op->start([this](Operation& o) { runAuthenticate(o); })) {
        mCb->onError(Error::HW_UNAVAILABLE, 0);
        return ndk::ScopedAStatus::ok();
    }
    *return_val = startOperation(op);
    return ndk::ScopedAStatus::ok();
}

void Session::runAuthenticate(Operation& op) {
    motoface::ArcEngine& engine = *mShared->engine;
    motoface::AuthAttempt attempt(nowMs());
    motoface::ReplayGuard replayGuard;
    int64_t lastProcessed = 0;

    while (!op.cancelled()) {
        motoface::AuthAttempt::Action action = attempt.onTick(nowMs());
        motoface::AuthResult result;
        bool changed = false;
        if (action == motoface::AuthAttempt::Action::Continue) {
            motoface::Nv21Frame frame;
            if (!op.waitFrame(&frame, std::chrono::milliseconds(100))) continue;
            if (nowMs() - lastProcessed < kMinFrameIntervalMs) continue;
            lastProcessed = nowMs();
            result = engine.authenticateFrame(frame);
            LOG(DEBUG) << "auth frame verdict=" << static_cast<int>(result.verdict)
                       << " sdk=" << motoface::arc::statusText(result.sdkStatus)
                       << " flag=" << result.matchFlag;
            if (result.verdict == motoface::AuthVerdict::NoFace) {
                AuthenticationFrame f;
                f.data.acquiredInfo = AcquiredInfo::NOT_DETECTED;
                op.cb().onAuthenticationFrame(f);
            } else {
                // NoFace carries no useful picture (see ReplayGuard.h); only feed
                // frames the matcher actually looked at.
                changed = replayGuard.feed(frame);
            }
            action = attempt.onResult(result, changed, nowMs());
        }

        switch (action) {
            case motoface::AuthAttempt::Action::Continue:
                break;
            case motoface::AuthAttempt::Action::Succeed: {
                int32_t id;
                {
                    std::lock_guard lock(mMutex);
                    mLockout.recordSuccess();
                    id = mEnrollmentId.value_or(0);
                }
                persistLockout();
                op.markEnded();
                // CONVENIENCE sensor: the result must carry no attestation, so the
                // token is left empty (see AuthenticateSuccess.hat).
                AuthenticateSuccess success;
                success.enrollmentId = id;
                op.cb().onAuthenticationSucceededWithResult(success);
                return;
            }
            case motoface::AuthAttempt::Action::Reject: {
                int64_t remaining = 0;
                motoface::LockoutTracker::State s;
                {
                    std::lock_guard lock(mMutex);
                    s = mLockout.recordFailure(nowMs(), &remaining);
                }
                persistLockout();
                op.markEnded();
                op.cb().onAuthenticationFailed();
                if (s == motoface::LockoutTracker::State::Permanent)
                    op.cb().onLockoutPermanent();
                else if (s == motoface::LockoutTracker::State::Timed)
                    op.cb().onLockoutTimed(remaining);
                return;
            }
            case motoface::AuthAttempt::Action::Timeout:
                op.markEnded();
                op.cb().onError(Error::TIMEOUT, 0);
                return;
        }
    }
}

ndk::ScopedAStatus Session::detectInteraction(
        std::shared_ptr<common::ICancellationSignal>* return_val) {
    *return_val = nullptr;
    // getSensorProps() advertises supportsDetectInteraction = false.
    mCb->onError(Error::UNABLE_TO_PROCESS, 0);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enumerateEnrollments() {
    std::vector<int32_t> ids;
    {
        std::lock_guard lock(mMutex);
        if (mEnrollmentId) ids.push_back(*mEnrollmentId);
    }
    mCb->onEnrollmentsEnumerated(ids);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::removeEnrollments(const std::vector<int32_t>& enrollmentIds) {
    cancelCurrent();
    std::vector<int32_t> removed;
    bool failed = false;
    {
        std::lock_guard lock(mMutex);
        if (mEnrollmentId && std::find(enrollmentIds.begin(), enrollmentIds.end(),
                                       *mEnrollmentId) != enrollmentIds.end()) {
            // The lockout counter deliberately survives a removal: deleting and
            // re-enrolling must not be a way around it.
            std::string unused;
            bool hadFile = mStore.load(&unused).has_value();
            if (mStore.remove() || !hadFile) {
                mShared->engine->setTemplates({});
                removed.push_back(*mEnrollmentId);
                mEnrollmentId.reset();
            } else {
                failed = true;
            }
        }
    }
    persistLockout();  // remove() also deleted the lockout record
    if (failed) {
        mCb->onError(Error::UNABLE_TO_REMOVE, 0);
    } else {
        mCb->onEnrollmentsRemoved(removed);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getFeatures() {
    mCb->onFeaturesRetrieved({});
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::setFeature(const keymaster::HardwareAuthToken&, Feature, bool) {
    // No feature is advertised, so there is nothing to toggle.
    mCb->onError(Error::UNABLE_TO_PROCESS, 0);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getAuthenticatorId() {
    // A CONVENIENCE sensor takes no part in keystore key binding.
    mCb->onAuthenticatorIdRetrieved(0);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::invalidateAuthenticatorId() {
    mCb->onAuthenticatorIdInvalidated(0);
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::resetLockout(const keymaster::HardwareAuthToken& hat) {
    motoface::AuthTokenView v = toView(hat);
    // The challenge of a lockout-reset token is not one of ours; only the shape
    // and the credential type can be checked (the MAC needs TEE keys).
    if (v.authenticatorType != motoface::ChallengeManager::kAuthenticatorPassword ||
        v.mac.size() != motoface::ChallengeManager::kGatekeeperMacBytes) {
        LOG(WARNING) << "Rejecting resetLockout with a malformed token";
        mCb->onError(Error::UNABLE_TO_PROCESS, 0);
        return ndk::ScopedAStatus::ok();
    }
    {
        std::lock_guard lock(mMutex);
        mLockout.reset();
    }
    persistLockout();
    mCb->onLockoutCleared();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::close() {
    mClosed = true;
    cancelCurrent();
    mCb->onSessionClosed();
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
        const common::OperationContext&, std::shared_ptr<common::ICancellationSignal>* return_val) {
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
    // Since V5 the preview arrives as a Surface (nativeHandlePreview is deprecated).
    ANativeWindow* preview =
            options.surfacePreview.has_value() ? options.surfacePreview->get() : nullptr;
    return enrollImpl(options.hardwareAuthToken, preview, return_val);
}

}  // namespace aidl::android::hardware::biometrics::face
