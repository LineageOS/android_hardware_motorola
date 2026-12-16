/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Fake ArcSoft SDK enforcing the ABI facts recovered from the vendor binaries.
 */
#pragma once

#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../core/ArcEngine.h"

namespace fake {
using namespace motoface;
using namespace motoface::arc;

class FakeSdk : public ArcSdkApi {
  public:
    std::vector<std::string> calls;
    std::vector<std::vector<uint8_t>> db;
    std::vector<uint8_t> featureBufA, featureBufB;
    int dummy = 0;
    int detectRc = 0;
    int extractRc = 0;
    int registerRc = 0;
    int recognizeFlag = 1;
    std::string tag;
    bool badRecord = false;

    std::string version() override { return "FakeSDK"; }
    int init(void** ctx, int mode) override {
        calls.push_back("init:" + std::to_string(mode));
        *ctx = &dummy;
        return 0;
    }
    int uninit(void** ctx) override {
        calls.push_back("uninit");
        *ctx = nullptr;
        return 0;
    }
    int reset(void*) override {
        calls.push_back("reset");
        return 0;
    }
    int setProcessDataType(void*, int t) override {
        calls.push_back("type:" + std::to_string(t));
        return 0;
    }
    int setDeviceUniqueTag(void*, const char* t, int len) override {
        calls.push_back("tag");
        tag.assign(t, len);
        return 0;
    }
    int detectFace(void*, const ArcImage* img, ArcDetectResult* out) override {
        calls.push_back("detect");
        if (img->type != kPixelFormatNv21 || img->y_stride != img->width ||
            img->uv != img->y + static_cast<size_t>(img->width) * img->height) {
            return 0x7001;
        }
        memset(out, 0, sizeof(*out));
        out->face_count = (img->y[0] == 0) ? 0 : 1;
        return detectRc;
    }
    int extractFeaturesForRegister(void*, const ArcImage* img, const ArcDetectResult*,
                                   ArcFeatureSet* out) override {
        calls.push_back("extract");
        if (extractRc != 0) return extractRc;
        featureBufA.assign(100, img->y[1]);
        featureBufB.assign(200, static_cast<uint8_t>(img->y[1] + 1));
        memset(out, 0, sizeof(*out));
        out->items[0] = {featureBufA.data(), 100, 0};
        out->items[1] = {nullptr, 0, 0};  // unusable slot the bridge skips
        out->items[2] = {featureBufB.data(), 200, 0};
        out->count = 3;
        return 0;
    }
    int setRegisterData(void*, const ArcRegisterRecord* rec, int n) override {
        calls.push_back(rec == nullptr ? "clear" : "register:" + std::to_string(n));
        if (rec == nullptr) {
            db.clear();
            return 0;
        }
        if (registerRc != 0) return registerRc;
        for (int i = 0; i < n; i++) {
            if (rec[i].zero != 0 || rec[i].one != 1 || rec[i].size <= 0 || !rec[i].data) {
                badRecord = true;
                return 0x7010;
            }
            db.emplace_back(rec[i].data, rec[i].data + rec[i].size);
        }
        return 0;
    }
    int recognize(void*, const ArcImage* img, const ArcDetectResult*,
                  ArcRecognizeResult* out) override {
        calls.push_back("recognize");
        memset(out, 0, sizeof(*out));
        if (db.empty()) return 0x7011;
        bool match = db[0][0] == img->y[1];
        if (match) memcpy(out->raw + 20, &recognizeFlag, 4);
        return match ? 0 : 0x700d;
    }
};

Nv21Frame makeFrame(uint8_t faceMarker, uint8_t identity, int w = 64, int h = 48) {
    Nv21Frame f;
    f.width = w;
    f.height = h;
    f.data.assign(static_cast<size_t>(w) * h * 3 / 2, 0x80);
    f.data[0] = faceMarker;
    f.data[1] = identity;
    return f;
}

struct Rig {
    FakeSdk* sdk;
    std::unique_ptr<ArcEngine> engine;
    explicit Rig(EngineConfig cfg = {}) {
        auto s = std::make_unique<FakeSdk>();
        sdk = s.get();
        engine = std::make_unique<ArcEngine>(std::move(s), cfg);
    }
};


}  // namespace fake
