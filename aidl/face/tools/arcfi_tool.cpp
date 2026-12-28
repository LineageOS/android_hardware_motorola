/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * On-device bring-up tool for the ArcSoft engine, with no camera and no
 * framework involved: it feeds NV21 files to the same ArcEngine the HAL uses.
 *
 *   arcfi_tool info
 *   arcfi_tool detect     <frame.nv21|dir> <w> <h>
 *   arcfi_tool enroll     <dir> <w> <h> [--data DIR] [--max N]
 *   arcfi_tool auth       <frame.nv21|dir> <w> <h> [--data DIR] [--strict]
 *   arcfi_tool dumpdetect <frame.nv21|dir> <w> <h> [--data DIR]
 *   arcfi_tool clear      [--data DIR]
 *
 * Every SDK status is printed in decimal and hex: this is how the meaning of
 * the unnamed 0x70xx codes is going to be learnt.
 *
 * dumpdetect is for one open question specifically: whether ArcDetectResult's
 * 64 reserved bytes (core/ArcSdk.h) carry anything about eye state, gaze or
 * other landmarks for Feature::REQUIRE_ATTENTION. Static analysis of the SDK
 * could not establish this (see README.md, "What AOSP itself offers for
 * liveness"); it calls ARC_FI_DetectFace directly (bypassing ArcEngine,
 * exactly as every other command here does, so this changes nothing about
 * what the shipped HAL does) and hex-dumps the raw struct so the question can
 * be answered from real frames instead of more guessing. To use it:
 *   1. Capture two short, otherwise-matched sets of frames of the SAME person,
 *      same pose, same lighting: one with eyes open, one with eyes closed.
 *   2. Run dumpdetect on each set and diff the two outputs.
 *   3. A byte position that differs the same way across SEVERAL such pairs,
 *      and does NOT differ between two "eyes open" pairs taken moments apart,
 *      is a real candidate; anything else (pose, lighting, framing) can move
 *      the same bytes for unrelated reasons, so one single diff proves nothing
 *      - vary only eye state, repeat a few times, and send the outputs.
 */

#define LOG_TAG "face-motorola-arcfi-tool"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "../core/ArcEngine.h"
#include "../core/TemplateStore.h"

using namespace motoface;

namespace {

constexpr const char* kDefaultDataDir = "/data/vendor/face_motorola_test";

std::vector<std::string> listFrames(const std::string& path) {
    struct stat st{};
    std::vector<std::string> files;
    if (stat(path.c_str(), &st) != 0) return files;
    if (S_ISREG(st.st_mode)) return {path};
    DIR* d = opendir(path.c_str());
    if (d == nullptr) return files;
    while (dirent* e = readdir(d)) {
        std::string name = e->d_name;
        if (name.size() > 5 && name.substr(name.size() - 5) == ".nv21") {
            files.push_back(path + "/" + name);
        }
    }
    closedir(d);
    std::sort(files.begin(), files.end());
    return files;
}

bool loadFrame(const std::string& file, int w, int h, Nv21Frame* out) {
    std::ifstream in(file, std::ios::binary);
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());
    out->width = w;
    out->height = h;
    out->data = std::move(data);
    if (!out->valid()) {
        fprintf(stderr, "%s: %zu bytes, expected %zu for %dx%d NV21\n", file.c_str(),
                out->data.size(), out->expectedSize(), w, h);
        return false;
    }
    return true;
}

double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

const char* enrollName(EnrollState s) {
    switch (s) {
        case EnrollState::NoFace:
            return "NO_FACE";
        case EnrollState::NeedMore:
            return "NEED_MORE";
        case EnrollState::Completed:
            return "COMPLETED";
        case EnrollState::Rejected:
            return "REJECTED";
        default:
            return "ERROR";
    }
}
void hexDumpDetectResult(const uint8_t* bytes, size_t size) {
    for (size_t row = 0; row < size; row += 16) {
        printf("  %02zu:", row);
        for (size_t i = row; i < row + 16 && i < size; i++) printf(" %02x", bytes[i]);
        printf("\n");
    }
}

const char* authName(AuthVerdict v) {
    switch (v) {
        case AuthVerdict::Match:
            return "MATCH";
        case AuthVerdict::NoMatch:
            return "NO_MATCH";
        case AuthVerdict::NoFace:
            return "NO_FACE";
        default:
            return "ERROR";
    }
}

struct Args {
    std::string cmd, path, dataDir = kDefaultDataDir;
    int w = 0, h = 0, maxFrames = 200;
    bool strict = false;
};

bool parse(int argc, char** argv, Args* a) {
    if (argc < 2) return false;
    a->cmd = argv[1];
    int pos = 0;
    for (int i = 2; i < argc; i++) {
        std::string s = argv[i];
        if (s == "--data" && i + 1 < argc)
            a->dataDir = argv[++i];
        else if (s == "--max" && i + 1 < argc)
            a->maxFrames = atoi(argv[++i]);
        else if (s == "--strict")
            a->strict = true;
        else if (pos == 0) {
            a->path = s;
            pos++;
        } else if (pos == 1) {
            a->w = atoi(s.c_str());
            pos++;
        } else if (pos == 2) {
            a->h = atoi(s.c_str());
            pos++;
        } else
            return false;
    }
    return true;
}

int usage() {
    fprintf(stderr,
            "usage: arcfi_tool info | detect <f|dir> <w> <h> | enroll <dir> <w> <h> [--data D] "
            "[--max N]\n       | auth <f|dir> <w> <h> [--data D] [--strict] "
            "| dumpdetect <f|dir> <w> <h> [--data D]\n       | clear [--data D]\n");
    return 2;
}

}  // namespace

int main(int argc, char** argv) {
    Args a;
    if (!parse(argc, argv, &a)) return usage();

    std::string err;
    auto sdk = arc::loadSdk(&err);
    if (sdk == nullptr) {
        fprintf(stderr, "SDK not available: %s\n", err.c_str());
        return 1;
    }
    if (a.cmd == "info") {
        printf("SDK version: %s\n", sdk->version().c_str());
        return 0;
    }

    TemplateStore store(a.dataDir);
    if (a.cmd == "clear") {
        printf("remove -> %s\n", store.remove() ? "ok" : "failed");
        return 0;
    }
    if (a.path.empty() || a.w <= 0 || a.h <= 0) return usage();

    bool tagCreated = false;
    std::string tag = store.loadOrCreateDeviceTag(&tagCreated);
    if (tag.empty()) {
        fprintf(stderr, "cannot create device tag in %s\n", a.dataDir.c_str());
        return 1;
    }
    printf("data dir: %s  tag: %s%s\n", a.dataDir.c_str(), tag.c_str(), tagCreated ? " (new)" : "");

    EngineConfig cfg;
    cfg.requireMatchFlag = a.strict;
    ArcEngine engine(std::move(sdk), cfg);

    std::vector<FeatureBlob> templates;
    std::optional<StoredFace> stored = store.load(&err);
    if (!err.empty()) printf("stored templates unusable: %s\n", err.c_str());
    if (stored && a.cmd == "auth") templates = stored->features;
    if (!engine.open(tag, templates)) {
        fprintf(stderr, "engine open failed\n");
        return 1;
    }
    printf("SDK %s\n", engine.sdkVersion().c_str());

    std::vector<std::string> frames = listFrames(a.path);
    if (frames.empty()) {
        fprintf(stderr, "no frames at %s\n", a.path.c_str());
        return 1;
    }

    if (a.cmd == "detect" || a.cmd == "auth") {
        int match = 0, total = 0;
        for (const auto& f : frames) {
            Nv21Frame frame;
            if (!loadFrame(f, a.w, a.h, &frame)) continue;
            double t0 = nowMs();
            AuthResult r = engine.authenticateFrame(frame);
            double dt = nowMs() - t0;
            total++;
            if (r.verdict == AuthVerdict::Match) match++;
            printf("%-40s %-9s sdk=%s flag=%d  %.1f ms\n", f.c_str(), authName(r.verdict),
                   arc::statusText(r.sdkStatus).c_str(), r.matchFlag, dt);
        }
        printf("matched %d / %d frames\n", match, total);
        return 0;
    }

    if (a.cmd == "dumpdetect") {
        // Uses the already-open engine's real context (debugDetectRaw(), never called
        // by Session/the HAL): the device's actual tag is in effect, unlike a fresh
        // standalone SDK instance. See the block comment above main() for how to use
        // this; the point is settling what the 64 reserved bytes of ArcDetectResult
        // hold with real frames, not more guessing.
        for (const auto& f : frames) {
            Nv21Frame frame;
            if (!loadFrame(f, a.w, a.h, &frame)) continue;
            arc::ArcDetectResult result{};
            int rc = engine.debugDetectRaw(frame, &result);
            printf("%s  sdk=%s face_count=%d\n", f.c_str(), arc::statusText(rc).c_str(),
                   result.face_count);
            hexDumpDetectResult(reinterpret_cast<const uint8_t*>(&result), sizeof(result));
        }
        return 0;
    }

    if (a.cmd == "enroll") {
        engine.beginEnrollment();
        for (int i = 0; i < a.maxFrames; i++) {
            Nv21Frame frame;
            if (!loadFrame(frames[i % frames.size()], a.w, a.h, &frame)) return 1;
            double t0 = nowMs();
            EnrollResult r = engine.enrollFrame(frame);
            double dt = nowMs() - t0;
            printf("frame %3d %-36s %-9s sdk=%s accepted=%d/%d  %.1f ms%s\n", i,
                   frames[i % frames.size()].c_str(), enrollName(r.state),
                   arc::statusText(r.sdkStatus).c_str(), r.framesAccepted, r.framesRequired, dt,
                   r.partialFace ? "  [vendor label: partial face]" : "");
            if (r.state == EnrollState::Completed) {
                StoredFace face;
                face.enrollmentId = TemplateStore::randomEnrollmentId();
                face.features = r.features;
                size_t bytes = 0;
                for (auto& f : face.features) bytes += f.size();
                printf("completed: %zu feature(s), %zu bytes total\n", face.features.size(), bytes);
                if (!store.save(face)) {
                    fprintf(stderr, "saving templates failed\n");
                    return 1;
                }
                printf("saved enrollment %d\n", face.enrollmentId);
                return 0;
            }
            if (r.state == EnrollState::Error) {
                fprintf(stderr, "enrollment error, stopping\n");
                return 1;
            }
        }
        fprintf(stderr, "not completed after %d frames\n", a.maxFrames);
        return 1;
    }
    return usage();
}
