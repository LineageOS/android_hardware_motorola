/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ArcSdk.h"

#include <dlfcn.h>

#include <cstdio>

#include "Log.h"

namespace motoface::arc {

std::string statusText(int status) {
    char buffer[24];
    snprintf(buffer, sizeof(buffer), "%d (0x%04x)", status, static_cast<unsigned>(status));
    return buffer;
}

namespace {

// libmpbase must resolve first: the SDK links against its MMem* allocator.
constexpr const char* kMpbaseLib = "libmpbase.so";
constexpr const char* kFaceIdLib = "libarcsoft_faceid.so";

using GetVersionFn = const ArcVersion* (*)();
using InitFn = int (*)(void**, int);
using UninitFn = int (*)(void**);
using CtxFn = int (*)(void*);
using SetIntFn = int (*)(void*, int);
using SetTagFn = int (*)(void*, const char*, int);
using DetectFn = int (*)(void*, const ArcImage*, ArcDetectResult*);
using ExtractFn = int (*)(void*, const ArcImage*, const ArcDetectResult*, ArcFeatureSet*);
using SetRegFn = int (*)(void*, const ArcRegisterRecord*, int);
using RecognizeFn = int (*)(void*, const ArcImage*, const ArcDetectResult*, ArcRecognizeResult*);

class DlArcSdk : public ArcSdkApi {
  public:
    ~DlArcSdk() override {
        if (mSdk != nullptr) dlclose(mSdk);
        if (mMpbase != nullptr) dlclose(mMpbase);
    }

    bool load(std::string* error) {
        mMpbase = dlopen(kMpbaseLib, RTLD_NOW | RTLD_LOCAL);
        if (mMpbase == nullptr) return fail(error, std::string("dlopen libmpbase: ") + dlerror());
        mSdk = dlopen(kFaceIdLib, RTLD_NOW | RTLD_LOCAL);
        if (mSdk == nullptr) {
            return fail(error, std::string("dlopen libarcsoft_faceid: ") + dlerror());
        }

        bool ok = true;
        ok &= sym(mGetVersion, "ARC_FI_GetVersion");
        ok &= sym(mInit, "ARC_FI_Init");
        ok &= sym(mUninit, "ARC_FI_Uninit");
        ok &= sym(mReset, "ARC_FI_Reset");
        ok &= sym(mSetProcessDataType, "ARC_FI_SetProcessDataType");
        ok &= sym(mSetTag, "ARC_FI_SetDeviceUniqueTag");
        ok &= sym(mDetect, "ARC_FI_DetectFace");
        ok &= sym(mExtract, "ARC_FI_ExtractFeaturesForRegister");
        ok &= sym(mSetRegisterData, "ARC_FI_SetRegisterData");
        ok &= sym(mRecognize, "ARC_FI_Recognize");
        if (!ok) return fail(error, "incomplete SDK surface");
        return true;
    }

    std::string version() override {
        const ArcVersion* v = mGetVersion();
        if (v == nullptr) return "(unknown)";
        std::string s = v->version != nullptr ? v->version : "?";
        s += " (" + std::to_string(v->major) + "." + std::to_string(v->minor) + " build " +
             std::to_string(v->build) + ")";
        return s;
    }
    int init(void** ctx, int mode) override { return mInit(ctx, mode); }
    int uninit(void** ctx) override { return mUninit(ctx); }
    int reset(void* ctx) override { return mReset(ctx); }
    int setProcessDataType(void* ctx, int type) override { return mSetProcessDataType(ctx, type); }
    int setDeviceUniqueTag(void* ctx, const char* tag, int len) override {
        return mSetTag(ctx, tag, len);
    }
    int detectFace(void* ctx, const ArcImage* i, ArcDetectResult* o) override {
        return mDetect(ctx, i, o);
    }
    int extractFeaturesForRegister(void* ctx, const ArcImage* i, const ArcDetectResult* d,
                                   ArcFeatureSet* o) override {
        return mExtract(ctx, i, d, o);
    }
    int setRegisterData(void* ctx, const ArcRegisterRecord* r, int n) override {
        return mSetRegisterData(ctx, r, n);
    }
    int recognize(void* ctx, const ArcImage* i, const ArcDetectResult* d,
                  ArcRecognizeResult* o) override {
        return mRecognize(ctx, i, d, o);
    }

  private:
    template <typename T>
    bool sym(T& out, const char* name) {
        out = reinterpret_cast<T>(dlsym(mSdk, name));
        if (out == nullptr) FLOG(ERROR) << "ArcSoft: missing symbol " << name;
        return out != nullptr;
    }
    static bool fail(std::string* error, const std::string& why) {
        if (error != nullptr) *error = why;
        return false;
    }

    void* mMpbase = nullptr;
    void* mSdk = nullptr;
    GetVersionFn mGetVersion = nullptr;
    InitFn mInit = nullptr;
    UninitFn mUninit = nullptr;
    CtxFn mReset = nullptr;
    SetIntFn mSetProcessDataType = nullptr;
    SetTagFn mSetTag = nullptr;
    DetectFn mDetect = nullptr;
    ExtractFn mExtract = nullptr;
    SetRegFn mSetRegisterData = nullptr;
    RecognizeFn mRecognize = nullptr;
};

}  // namespace

std::unique_ptr<ArcSdkApi> loadSdk(std::string* error) {
    auto sdk = std::make_unique<DlArcSdk>();
    if (!sdk->load(error)) return nullptr;
    return sdk;
}

}  // namespace motoface::arc
