/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

namespace motoface::arc {

// The ArcSoft FaceID SDK ships without headers. Every layout and calling
// convention below was recovered from the vendor JNI bridge
// (libarcsoft-lib.so, saveFeature/compare/arcInit) and cross-checked against
// the SDK's own entry points; see the audit report for the evidence.

constexpr int32_t kPixelFormatNv21 = 0x802;  // ASVL_PAF_NV21

// 64 bytes, same layout as ArcSoft's public ASVLOFFSCREEN.
struct ArcImage {
    int32_t type;  // kPixelFormatNv21
    int32_t width;
    int32_t height;
    int32_t reserved0;
    uint8_t* y;   // plane 0
    uint8_t* uv;  // plane 1, y + width * height for contiguous NV21
    int32_t reserved1[4];
    int32_t y_stride;   // pitch of plane 0
    int32_t uv_stride;  // pitch of plane 1
    int32_t reserved2[2];
};
static_assert(sizeof(ArcImage) == 64);

// 72 bytes. face_count (offset 64) is the field the vendor bridge tests, and the
// only field with a confirmed meaning. ARC_FI_DetectFace's own implementation
// (not just its callers) was disassembled to look for gaze/eye-state data for
// Feature::REQUIRE_ATTENTION (see the AOSP section of README.md): it writes up
// to face_count 16-byte per-face records into the first 64 bytes, copied
// verbatim from an internal table elsewhere in the SDK's own state, so
// `face_status` is kept as an opaque byte array rather than named sub-fields;
// what those 16 bytes hold (a bounding box is the obvious guess for a face
// detector, but it is only a guess) was not established with enough confidence
// to type it, and no eye or gaze computation was found anywhere in that
// function.
struct ArcDetectResult {
    uint8_t face_status[64];  // up to 4 per-face records, 16 bytes each; see above
    int32_t face_count;
    int32_t reserved;
};
static_assert(sizeof(ArcDetectResult) == 72);

// Output of ARC_FI_ExtractFeaturesForRegister: 88 bytes. The data pointers are
// owned by the SDK and are only valid until the next SDK call on the handle.
struct ArcFeature {
    uint8_t* data;
    int32_t size;
    int32_t reserved;
};
struct ArcFeatureSet {
    ArcFeature items[5];
    int32_t count;
    int32_t reserved;
};
static_assert(sizeof(ArcFeature) == 16);
static_assert(sizeof(ArcFeatureSet) == 88);

// Input element of ARC_FI_SetRegisterData: 24 bytes, built by the vendor
// bridge as {data, size, 0, 1}.
struct ArcRegisterRecord {
    const uint8_t* data;
    int32_t size;
    int32_t zero;
    int32_t one;
    int32_t reserved;
};
static_assert(sizeof(ArcRegisterRecord) == 24);

// Output of ARC_FI_Recognize: 24 bytes. The bridge reads the int32 at offset 20
// but only to decide whether to log a failure; the verdict is the return code.
struct ArcRecognizeResult {
    uint8_t raw[24];
    int32_t flag() const {
        int32_t v;
        std::memcpy(&v, raw + 20, sizeof(v));
        return v;
    }
};
static_assert(sizeof(ArcRecognizeResult) == 24);

// What ARC_FI_GetVersion() returns: a pointer to a static struct (read from the
// SDK's .data), NOT a C string. 56 bytes; MLong is 64 bit on arm64.
struct ArcVersion {
    int64_t codebase;
    int64_t major;
    int64_t minor;
    int64_t build;
    const char* version;  // e.g. "ArcSoft_FaceID_1.2.125233004.211_#21254-4-B55798-R435149"
    const char* buildDate;
    const char* copyright;
};
static_assert(sizeof(ArcVersion) == 56);

// Status codes. Only the ones the bridge or the SDK entry points use
// verbatim are named; anything else is reported numerically.
constexpr int kOk = 0;
constexpr int kInvalidHandleOrParam = 2;  // SetRegisterData(NULL ctx)
constexpr int kMerrBase = 0x7000;
constexpr int kNoMatch = 0x700d;         // negative verdict / "need more"
constexpr int kRegisterFailed = 0x7010;  // SetRegisterData add failure

// The vendor APK maps SDK statuses to its own result numbers and, for
// enrollment, reacts to exactly two of them (see ArcEngine::enrollFrame). Of the
// rest, it keeps four under one flag it calls "mPartialFace" (internal result
// 29). That is the only meaning we have for them; it is the vendor's label, not
// documentation.
constexpr bool isVendorPartialFace(int status) {
    return status == 0x700c || status == 0x700e || status == 0x700f || status == 0x7012;
}

std::string statusText(int status);

// Thin, mockable view of the SDK entry points.
class ArcSdkApi {
  public:
    virtual ~ArcSdkApi() = default;

    // "<Version> (major.minor build N)" or "(unknown)".
    virtual std::string version() = 0;
    virtual int init(void** ctx, int mode) = 0;
    virtual int uninit(void** ctx) = 0;
    virtual int reset(void* ctx) = 0;
    virtual int setProcessDataType(void* ctx, int type) = 0;
    virtual int setDeviceUniqueTag(void* ctx, const char* tag, int len) = 0;
    virtual int detectFace(void* ctx, const ArcImage* image, ArcDetectResult* out) = 0;
    virtual int extractFeaturesForRegister(void* ctx, const ArcImage* image,
                                           const ArcDetectResult* detect, ArcFeatureSet* out) = 0;
    // records == nullptr clears the SDK's template database; otherwise the
    // records are appended to it.
    virtual int setRegisterData(void* ctx, const ArcRegisterRecord* records, int count) = 0;
    virtual int recognize(void* ctx, const ArcImage* image, const ArcDetectResult* detect,
                          ArcRecognizeResult* out) = 0;
};

// dlopen()s libmpbase.so + libarcsoft_faceid.so. Returns nullptr (and fills
// *error) when the SDK is not installed or its surface is incomplete.
std::unique_ptr<ArcSdkApi> loadSdk(std::string* error);

}  // namespace motoface::arc
