/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ArcEngine.h"

#include <algorithm>
#include <cstring>

#include "Log.h"

namespace motoface {

using namespace arc;

ArcEngine::ArcEngine(std::unique_ptr<ArcSdkApi> sdk, EngineConfig config)
    : mSdk(std::move(sdk)), mConfig(config) {}

ArcEngine::~ArcEngine() {
    close();
}

bool ArcEngine::isOpen() const {
    std::lock_guard lock(mMutex);
    return mCtx != nullptr;
}

bool ArcEngine::hasTemplates() const {
    std::lock_guard lock(mMutex);
    return !mTemplates.empty();
}

ArcImage ArcEngine::makeImage(Nv21Frame& frame) {
    ArcImage image{};
    image.type = kPixelFormatNv21;
    image.width = frame.width;
    image.height = frame.height;
    image.y = frame.data.data();
    image.uv = frame.data.data() + static_cast<size_t>(frame.width) * frame.height;
    image.y_stride = frame.width;
    image.uv_stride = frame.width;
    return image;
}

bool ArcEngine::open(const std::string& deviceTag, const std::vector<FeatureBlob>& templates) {
    std::lock_guard lock(mMutex);
    if (mCtx != nullptr) return true;
    if (mSdk == nullptr || deviceTag.empty() || deviceTag.size() > 128) {
        // The SDK itself rejects tags outside 1..128 bytes (strlen - 1 > 0x7f).
        FLOG(ERROR) << "ArcEngine: no SDK or unusable device tag";
        return false;
    }

    mVersion = mSdk->version();
    FLOG(INFO) << "ArcEngine: SDK " << mVersion;

    void* ctx = nullptr;
    int rc = mSdk->init(&ctx, mConfig.initMode);
    if (rc != kOk || ctx == nullptr) {
        FLOG(ERROR) << "ArcEngine: ARC_FI_Init -> " << statusText(rc);
        return false;
    }

    rc = mSdk->setDeviceUniqueTag(ctx, deviceTag.c_str(), static_cast<int>(deviceTag.size()));
    if (rc != kOk) {
        FLOG(ERROR) << "ArcEngine: SetDeviceUniqueTag -> " << statusText(rc);
        mSdk->uninit(&ctx);
        return false;
    }
    mCtx = ctx;

    if (!templates.empty() && !registerLocked(templates)) {
        mSdk->uninit(&mCtx);
        mCtx = nullptr;
        return false;
    }

    rc = mSdk->setProcessDataType(mCtx, mConfig.processDataType);
    if (rc != kOk) {
        FLOG(ERROR) << "ArcEngine: SetProcessDataType -> " << statusText(rc);
        mSdk->uninit(&mCtx);
        mCtx = nullptr;
        mTemplates.clear();
        return false;
    }
    return true;
}

void ArcEngine::close() {
    std::lock_guard lock(mMutex);
    if (mCtx != nullptr && mSdk != nullptr) mSdk->uninit(&mCtx);
    mCtx = nullptr;
}

bool ArcEngine::registerLocked(const std::vector<FeatureBlob>& templates) {
    // Registering appends to the SDK database, so clear it first.
    int rc = mSdk->setRegisterData(mCtx, nullptr, 0);
    if (rc != kOk) {
        FLOG(ERROR) << "ArcEngine: clearing templates -> " << statusText(rc);
        return false;
    }
    mTemplates.clear();
    if (templates.empty()) return true;

    std::vector<ArcRegisterRecord> records;
    records.reserve(templates.size());
    for (const auto& blob : templates) {
        if (blob.empty() || blob.size() > mConfig.maxFeatureBytes) {
            FLOG(ERROR) << "ArcEngine: refusing a template of " << blob.size() << " bytes";
            return false;
        }
        ArcRegisterRecord rec{};
        rec.data = blob.data();
        rec.size = static_cast<int32_t>(blob.size());
        rec.zero = 0;
        rec.one = 1;
        records.push_back(rec);
    }

    rc = mSdk->setRegisterData(mCtx, records.data(), static_cast<int>(records.size()));
    if (rc != kOk) {
        FLOG(ERROR) << "ArcEngine: SetRegisterData -> " << statusText(rc);
        mSdk->setRegisterData(mCtx, nullptr, 0);
        return false;
    }
    mTemplates = templates;
    return true;
}

bool ArcEngine::setTemplates(const std::vector<FeatureBlob>& templates) {
    std::lock_guard lock(mMutex);
    if (mCtx == nullptr) return false;
    return registerLocked(templates);
}

void ArcEngine::beginEnrollment() {
    std::lock_guard lock(mMutex);
    mEnrollFrames = 0;
}

EnrollResult ArcEngine::enrollFrame(Nv21Frame& frame) {
    std::lock_guard lock(mMutex);
    EnrollResult result;
    result.framesRequired = mConfig.enrollFramesRequired;
    result.framesAccepted = mEnrollFrames;
    if (mCtx == nullptr || !frame.valid()) {
        result.state = EnrollState::Error;
        return result;
    }

    ArcImage image = makeImage(frame);
    ArcDetectResult detect{};
    int rc = mSdk->detectFace(mCtx, &image, &detect);
    if (rc != kOk || detect.face_count == 0) {
        result.state = EnrollState::NoFace;
        result.sdkStatus = rc;
        return result;
    }

    ArcFeatureSet set{};
    rc = mSdk->extractFeaturesForRegister(mCtx, &image, &detect, &set);
    // The vendor bridge counts every frame the extractor answered 0 or 0x700d to.
    if (rc == kOk || rc == kNoMatch) mEnrollFrames++;
    result.framesAccepted = mEnrollFrames;
    result.sdkStatus = rc;

    // ARC_FI_Reset must NOT be called between enrollment frames. The vendor
    // bridge (libarcsoft-lib.so, saveFeature) calls it exactly once, after the
    // registration succeeded; every earlier return (0x700d, any other status, or
    // "not enough frames yet") leaves the SDK untouched. Resetting per frame
    // very likely wipes the extractor's state across frames, which would explain
    // an extractor that answers 0x700d forever.
    if (rc != kOk) {
        if (rc == kNoMatch) {
            result.state = EnrollState::NeedMore;
        } else if (rc == kInvalidHandleOrParam) {
            // The SDK says the handle itself is bad; no later frame can fix that.
            result.state = EnrollState::Error;
        } else {
            // The vendor APK's frame handler reacts to two results only, 0 (done)
            // and 19 (= 0x700d, "more"); every other status was dropped without a
            // callback and without stopping the enrollment (0x700c among them,
            // which it labels "partial face"). A frame the extractor does not
            // like is therefore a rejected frame, not a failed enrollment; the
            // overall timeout is what ends a hopeless attempt.
            result.state = EnrollState::Rejected;
            result.partialFace = isVendorPartialFace(rc);
        }
        return result;
    }
    if (mEnrollFrames < mConfig.enrollFramesRequired) {
        result.state = EnrollState::NeedMore;
        return result;
    }

    // Copy the SDK-owned buffers out before the next SDK call invalidates them.
    std::vector<FeatureBlob> features;
    const int count = std::clamp(set.count, 0, 5);
    for (int i = 0; i < count; i++) {
        const ArcFeature& f = set.items[i];
        if (f.data == nullptr || f.size <= 0 ||
            static_cast<size_t>(f.size) > mConfig.maxFeatureBytes) {
            continue;  // the vendor bridge skips these slots too
        }
        features.emplace_back(f.data, f.data + f.size);
    }
    if (features.empty()) {
        FLOG(WARNING) << "ArcEngine: extractor reported " << set.count << " features, none usable";
        result.state = EnrollState::NeedMore;
        return result;
    }

    std::vector<FeatureBlob> previous = mTemplates;
    if (!registerLocked(features)) {
        // Put the old database back so a failed re-enrollment loses nothing.
        registerLocked(previous);
        mSdk->reset(mCtx);
        result.state = EnrollState::Error;
        result.sdkStatus = kRegisterFailed;
        return result;
    }
    mSdk->reset(mCtx);
    mEnrollFrames = 0;
    result.state = EnrollState::Completed;
    result.features = std::move(features);
    return result;
}

int ArcEngine::debugDetectRaw(Nv21Frame& frame, ArcDetectResult* out) {
    std::lock_guard lock(mMutex);
    if (mCtx == nullptr || !frame.valid() || out == nullptr) return kInvalidHandleOrParam;
    ArcImage image = makeImage(frame);
    return mSdk->detectFace(mCtx, &image, out);
}

AuthResult ArcEngine::authenticateFrame(Nv21Frame& frame) {
    std::lock_guard lock(mMutex);
    AuthResult result;
    if (mCtx == nullptr || !frame.valid() || mTemplates.empty()) {
        result.verdict = AuthVerdict::Error;
        return result;
    }

    ArcImage image = makeImage(frame);
    ArcDetectResult detect{};
    int rc = mSdk->detectFace(mCtx, &image, &detect);
    if (rc != kOk || detect.face_count == 0) {
        result.verdict = AuthVerdict::NoFace;
        result.sdkStatus = rc;
        return result;
    }

    ArcRecognizeResult recog{};
    rc = mSdk->recognize(mCtx, &image, &detect, &recog);
    mSdk->reset(mCtx);
    result.sdkStatus = rc;
    result.matchFlag = recog.flag();

    if (rc == kOk) {
        if (result.matchFlag == 0) {
            FLOG(WARNING) << "ArcEngine: Recognize returned 0 but the match flag is 0";
        }
        result.verdict = (mConfig.requireMatchFlag && result.matchFlag == 0) ? AuthVerdict::NoMatch
                                                                             : AuthVerdict::Match;
    } else if (rc == kNoMatch) {
        result.verdict = AuthVerdict::NoMatch;
    } else {
        result.verdict = AuthVerdict::Error;
    }
    return result;
}

}  // namespace motoface
