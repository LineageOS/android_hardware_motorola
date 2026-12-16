/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "Policy.h"

#include <sys/random.h>

#include <cerrno>
#include <cstring>

namespace motoface {

int64_t ChallengeManager::generate(int64_t nowMs) {
    int64_t value = 0;
    for (int attempt = 0; attempt < 4 && value == 0; attempt++) {
        size_t done = 0;
        auto* p = reinterpret_cast<uint8_t*>(&value);
        while (done < sizeof(value)) {
            ssize_t n = getrandom(p + done, sizeof(value) - done, 0);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return 0;
            done += static_cast<size_t>(n);
        }
    }
    if (value == 0) return 0;
    mChallenge = value;
    mIssuedMs = nowMs;
    return value;
}

void ChallengeManager::revoke(int64_t challenge) {
    if (challenge == mChallenge) mChallenge = 0;
}

bool ChallengeManager::validate(const AuthTokenView& hat, int64_t nowMs, std::string* why) const {
    auto fail = [&](const char* msg) {
        if (why != nullptr) *why = msg;
        return false;
    };
    if (mChallenge == 0) return fail("no outstanding challenge");
    if (nowMs - mIssuedMs > kChallengeTimeoutMs) return fail("challenge expired");
    if (hat.challenge != mChallenge) return fail("challenge mismatch");
    if (hat.authenticatorType != kAuthenticatorPassword) return fail("not a credential token");
    if (hat.mac.size() != kGatekeeperMacBytes) return fail("malformed token MAC");
    return true;
}

}  // namespace motoface
