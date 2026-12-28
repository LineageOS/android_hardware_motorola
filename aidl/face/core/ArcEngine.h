/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ArcSdk.h"
#include "Nv21.h"

namespace motoface {

using FeatureBlob = std::vector<uint8_t>;

struct EngineConfig {
    // The vendor bridge registers a face only once its per-enrollment frame
    // counter exceeds 20, i.e. on the 21st accepted frame.
    int enrollFramesRequired = 21;
    // The vendor bridge decides on the Recognize return code alone and only
    // logs the int32 at offset 20 of the result. Setting this additionally
    // demands that field to be non-zero (stricter, but unproven until real
    // logs show it is always 1 for a true match).
    bool requireMatchFlag = false;
    int initMode = 1;         // ARC_FI_Init(&ctx, 1)
    int processDataType = 1;  // ARC_FI_SetProcessDataType(ctx, 1): single NV21 image
    size_t maxFeatureBytes = 1 << 20;
};

enum class EnrollState {
    NoFace,     // no face found in this frame (DetectFace failed)
    NeedMore,   // frame accepted (counted), keep going
    Rejected,   // a face was found but the extractor refused this frame (not
                // counted); keep going. The vendor APK ignored every such status.
    Completed,  // template(s) produced, see features
    Error,      // unrecoverable, see sdkStatus
};

struct EnrollResult {
    EnrollState state = EnrollState::Error;
    int sdkStatus = 0;
    int framesAccepted = 0;
    int framesRequired = 0;
    std::vector<FeatureBlob> features;  // only when Completed
    bool partialFace = false;           // Rejected with a status the vendor labels "partial face"
};

enum class AuthVerdict { Match, NoMatch, NoFace, Error };

struct AuthResult {
    AuthVerdict verdict = AuthVerdict::Error;
    int sdkStatus = 0;
    int matchFlag = 0;  // int32 at offset 20 of the Recognize result, for logging
};

// Everything the vendor APK did through libarcsoft-lib.so, minus the camera and
// the file format: SDK bring-up, multi-frame enrollment, template registration
// and recognition. Frames must be contiguous NV21 and are fed unrotated, exactly
// as the vendor path did.
//
// Not thread-safe by design of the SDK handle; the class serialises calls.
class ArcEngine {
  public:
    ArcEngine(std::unique_ptr<arc::ArcSdkApi> sdk, EngineConfig config = {});
    ~ArcEngine();

    // ARC_FI_Init -> SetDeviceUniqueTag -> SetRegisterData(templates)
    // -> SetProcessDataType, the order the vendor bridge uses. The tag must be
    // stable for the lifetime of the stored templates.
    bool open(const std::string& deviceTag, const std::vector<FeatureBlob>& templates);
    void close();
    bool isOpen() const;

    // Replaces the SDK's template database (clear, then register).
    bool setTemplates(const std::vector<FeatureBlob>& templates);
    bool hasTemplates() const;

    void beginEnrollment();
    EnrollResult enrollFrame(Nv21Frame& frame);

    AuthResult authenticateFrame(Nv21Frame& frame);

    const std::string& sdkVersion() const { return mVersion; }

    // Diagnostic only: never called by Session/the HAL, only by face-arcfi-tool's
    // "dumpdetect" (see its usage comment). Runs ARC_FI_DetectFace on the already
    // open engine's real context (so the device's actual tag is in effect, unlike a
    // fresh standalone SDK instance) and hands back the raw struct bytes, which
    // ArcEngine otherwise never exposes: it is how the open question about
    // ArcDetectResult's 64 reserved bytes (eye state? gaze? landmarks? see
    // README.md) gets settled with real frames instead of more static-analysis
    // guessing. Returns the SDK status; *out is only meaningful when it is kOk.
    int debugDetectRaw(Nv21Frame& frame, arc::ArcDetectResult* out);

  private:
    bool registerLocked(const std::vector<FeatureBlob>& templates);
    static arc::ArcImage makeImage(Nv21Frame& frame);

    mutable std::mutex mMutex;
    std::unique_ptr<arc::ArcSdkApi> mSdk;
    EngineConfig mConfig;
    void* mCtx = nullptr;
    std::string mVersion;
    std::vector<FeatureBlob> mTemplates;
    int mEnrollFrames = 0;
};

}  // namespace motoface
