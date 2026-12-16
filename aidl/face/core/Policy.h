/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ArcEngine.h"

namespace motoface {

// ---------------------------------------------------------------------------
// Lockout
// ---------------------------------------------------------------------------

// Failed attempts are counted per user. Every kAttemptsPerLockout failures start
// a timed lockout; kTimedLockoutsBeforePermanent of those end in a permanent
// lockout that only resetLockout() (which the framework issues after the user
// proves the credential) clears.
class LockoutTracker {
  public:
    struct Config {
        uint32_t attemptsPerLockout = 5;
        int64_t timedLockoutMs = 30000;
        uint32_t timedLockoutsBeforePermanent = 4;
    };
    enum class State { None, Timed, Permanent };

    LockoutTracker() = default;
    explicit LockoutTracker(Config config) : mConfig(config) {}

    void restore(uint32_t failures, bool permanent) {
        mFailures = failures;
        mPermanent = permanent || failures >= permanentThreshold();
    }
    uint32_t failures() const { return mFailures; }
    bool permanent() const { return mPermanent; }

    // Returns the lockout in force right now; *remainingMs is the time left for
    // a timed one.
    State state(int64_t nowMs, int64_t* remainingMs = nullptr) const {
        if (mPermanent) return State::Permanent;
        if (nowMs < mLockedUntilMs) {
            if (remainingMs != nullptr) *remainingMs = mLockedUntilMs - nowMs;
            return State::Timed;
        }
        return State::None;
    }

    // Returns the state that results from this failure.
    State recordFailure(int64_t nowMs, int64_t* remainingMs = nullptr) {
        mFailures++;
        if (mFailures >= permanentThreshold()) {
            mPermanent = true;
        } else if (mFailures % mConfig.attemptsPerLockout == 0) {
            mLockedUntilMs = nowMs + mConfig.timedLockoutMs;
        }
        return state(nowMs, remainingMs);
    }

    void recordSuccess() {
        if (!mPermanent) mFailures = 0;
        mLockedUntilMs = 0;
    }
    void reset() {
        mFailures = 0;
        mPermanent = false;
        mLockedUntilMs = 0;
    }

  private:
    uint32_t permanentThreshold() const {
        return mConfig.attemptsPerLockout * mConfig.timedLockoutsBeforePermanent;
    }
    Config mConfig;
    uint32_t mFailures = 0;
    bool mPermanent = false;
    int64_t mLockedUntilMs = 0;
};

// ---------------------------------------------------------------------------
// Challenge / HardwareAuthToken
// ---------------------------------------------------------------------------

// The fields of android.hardware.keymaster.HardwareAuthToken that matter here.
struct AuthTokenView {
    int64_t challenge = 0;
    int32_t authenticatorType = 0;  // HardwareAuthenticatorType
    std::vector<uint8_t> mac;
};

// Generates and checks the enrollment challenge.
//
// What this can and cannot prove: it proves the token was issued for a
// challenge this HAL handed out (so a stale or foreign token cannot start an
// enrollment) and that it has the shape Gatekeeper produces. It can NOT verify
// the HMAC: that key lives in the TEE and is not reachable from a vendor
// process that is not part of the secure world. The vendor APK did not even do
// this much. For a CONVENIENCE sensor the Android framework never hands the
// authentication result to Keystore, so the unverifiable MAC is not a key-use
// risk, but it does mean "enrollment requires a recent credential check" is
// only as strong as the framework path that calls this HAL.
class ChallengeManager {
  public:
    static constexpr int64_t kChallengeTimeoutMs = 600000;
    static constexpr int32_t kAuthenticatorPassword = 1;  // HardwareAuthenticatorType::PASSWORD
    static constexpr size_t kGatekeeperMacBytes = 32;

    // Returns a fresh non-zero 64-bit challenge from the kernel RNG, or 0 on
    // failure. The previous challenge is replaced.
    int64_t generate(int64_t nowMs);
    void revoke(int64_t challenge);

    bool validate(const AuthTokenView& hat, int64_t nowMs, std::string* why) const;

  private:
    int64_t mChallenge = 0;
    int64_t mIssuedMs = 0;
};

// ---------------------------------------------------------------------------
// One authentication attempt
// ---------------------------------------------------------------------------

// Turns a stream of per-frame verdicts into one outcome for the framework.
class AuthAttempt {
  public:
    struct Policy {
        int noMatchFramesToReject = 3;  // consecutive recognised-but-wrong frames
        int64_t timeoutMs = 5000;
    };
    enum class Action {
        Continue,
        Succeed,
        Reject,   // a face was seen and did not match: counts as a failed attempt
        Timeout,  // no usable face before the deadline: not a failed attempt
    };

    AuthAttempt(int64_t startMs, Policy policy) : mStartMs(startMs), mPolicy(policy) {}
    explicit AuthAttempt(int64_t startMs) : AuthAttempt(startMs, Policy{}) {}

    Action onResult(const AuthResult& result, int64_t nowMs) {
        switch (result.verdict) {
            case AuthVerdict::Match:
                return Action::Succeed;
            case AuthVerdict::NoMatch:
                mFaceSeen = true;
                if (++mNoMatchRun >= mPolicy.noMatchFramesToReject) return Action::Reject;
                break;
            case AuthVerdict::NoFace:
            case AuthVerdict::Error:
                break;
        }
        return onTick(nowMs);
    }

    Action onTick(int64_t nowMs) const {
        if (nowMs - mStartMs < mPolicy.timeoutMs) return Action::Continue;
        return mFaceSeen ? Action::Reject : Action::Timeout;
    }

  private:
    int64_t mStartMs;
    Policy mPolicy;
    int mNoMatchRun = 0;
    bool mFaceSeen = false;
};

}  // namespace motoface
