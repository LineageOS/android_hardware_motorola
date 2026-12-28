/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host harness for the real Session/Operation code: fake AIDL headers, fake SDK,
 * scripted camera. Checks the callback sequences and the threading (run it under
 * ASan and TSan, see Makefile). It proves our logic, not the AOSP integration.
 */

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <sys/stat.h>

#include "../Face.h"
#include "../FrameSource.h"
#include "../Session.h"
#include "FakeSdk.h"

using namespace aidl::android::hardware::biometrics::face;
namespace kmd = aidl::android::hardware::keymaster;

static int gFailures = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            gFailures++;                                                 \
        }                                                                \
    } while (0)

// ---- fake preview window ----------------------------------------------------
struct ANativeWindow {
    std::mutex m;
    std::vector<uint8_t> pixels;
    int w = 1080, h = 1080;  // what Settings pins; PreviewRenderer asks for its own size
    std::atomic<int> posts{0};
    std::atomic<int> refs{1};
    std::atomic<bool> gone{false};
    std::atomic<int> geometryCalls{0};
    int lastStride = 0;
};
int32_t ANativeWindow_setBuffersGeometry(ANativeWindow* win, int32_t w, int32_t h, int32_t) {
    std::lock_guard l(win->m);
    win->geometryCalls++;
    if (w > 0 && h > 0) {
        win->w = w;
        win->h = h;
    }
    return 0;
}
int32_t ANativeWindow_lock(ANativeWindow* win, ANativeWindow_Buffer* b, ARect*) {
    if (win->gone) return -19;  // -ENODEV: the surface is abandoned
    win->m.lock();
    win->lastStride = win->w + 16;  // padded rows, as real buffers are
    win->pixels.assign(static_cast<size_t>(win->lastStride) * win->h * 4, 0);
    b->width = win->w;
    b->height = win->h;
    b->stride = win->lastStride;
    b->format = WINDOW_FORMAT_RGBA_8888;
    b->bits = win->pixels.data();
    return 0;
}
int32_t ANativeWindow_unlockAndPost(ANativeWindow* win) {
    win->posts++;
    win->m.unlock();
    return 0;
}
void ANativeWindow_acquire(ANativeWindow* win) {
    win->refs++;
}
void ANativeWindow_release(ANativeWindow* win) {
    win->refs--;
}

// ---- scripted camera -------------------------------------------------------
static std::atomic<int> gFaceMarker{1};
static std::atomic<int> gIdentity{5};
static std::atomic<bool> gCameraOk{true};

class ScriptedSource : public FrameSource {
  public:
    ~ScriptedSource() override { stop(); }
    bool start(Callback cb) override {
        if (!gCameraOk) return false;
        mRun = true;
        mCounter = 0;  // fresh phase for every start(), not shared with other instances
        mThread = std::thread([this, cb = std::move(cb)] {
            while (mRun) {
                // A real camera's frames are never bit-identical two calls in a row,
                // which is exactly what ReplayGuard (core/ReplayGuard.h) is there to tell
                // apart from a frozen/replayed image; FakeSdk only looks at indices 0 and
                // 1, so varying the rest does not change what gFaceMarker/gIdentity mean.
                // Only the Y plane oscillates (and only mildly, so the preview-rendering
                // test's "gray frame" expectation still holds); chroma stays neutral. The
                // half-period (3 produced frames) is chosen so it does not evenly divide
                // the ~8 produced frames between two frames the session actually samples
                // (kMinFrameIntervalMs), which would otherwise alias to a constant value.
                // A per-instance counter (not a function-local static, which would be
                // shared by every ScriptedSource, including ones running concurrently in
                // other test cases) keeps each attempt's oscillation independent.
                motoface::Nv21Frame f = fake::makeFrame(gFaceMarker, gIdentity);
                const uint8_t y = ((mCounter / 3) % 2) ? 108 : 148;
                for (int i = 2; i < f.width * f.height; i++) f.data[i] = y;
                mCounter++;
                cb(std::move(f));
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });
        return true;
    }
    void stop() override {
        mRun = false;
        if (mThread.joinable()) mThread.join();
    }

  private:
    std::atomic<bool> mRun{false};
    std::thread mThread;
    int mCounter = 0;  // touched only by this instance's own thread
};

namespace aidl::android::hardware::biometrics::face {
std::unique_ptr<FrameSource> createFrameSource() {
    return std::make_unique<ScriptedSource>();
}
}  // namespace aidl::android::hardware::biometrics::face

// ---- recording callback ----------------------------------------------------
struct Recorder : ISessionCallback {
    std::mutex m;
    std::condition_variable cv;
    std::vector<std::string> ev;
    int64_t challenge = 0;
    int lastProgress = -1;

    void add(const std::string& s) {
        std::lock_guard l(m);
        ev.push_back(s);
        cv.notify_all();
    }
    bool wait(const std::string& s, int ms = 8000) {
        std::unique_lock l(m);
        return cv.wait_for(l, std::chrono::milliseconds(ms), [&] {
            for (auto& e : ev)
                if (e == s) return true;
            return false;
        });
    }
    int count(const std::string& s) {
        std::lock_guard l(m);
        int n = 0;
        for (auto& e : ev) n += (e == s);
        return n;
    }
    void clear() {
        std::lock_guard l(m);
        ev.clear();
    }

#define OK ndk::ScopedAStatus::ok()
    ndk::ScopedAStatus onChallengeGenerated(int64_t c) override {
        {
            std::lock_guard l(m);
            challenge = c;
        }
        add("challenge");
        return OK;
    }
    ndk::ScopedAStatus onChallengeRevoked(int64_t) override {
        add("revoked");
        return OK;
    }
    ndk::ScopedAStatus onError(Error e, int32_t) override {
        add("error:" + std::to_string(static_cast<int>(e)));
        return OK;
    }
    ndk::ScopedAStatus onEnrollmentProgress(int32_t, int32_t rem) override {
        {
            std::lock_guard l(m);
            lastProgress = rem;
        }
        add(rem == 0 ? "enrolled" : "progress");
        return OK;
    }
    ndk::ScopedAStatus onAuthenticationSucceeded(int32_t, const kmd::HardwareAuthToken&) override {
        add("auth-ok-legacy");
        return OK;
    }
    ndk::ScopedAStatus onAuthenticationSucceededWithResult(const AuthenticateSuccess& r) override {
        add("auth-ok");
        return OK;
    }
    ndk::ScopedAStatus onAuthenticationFailed() override {
        add("auth-fail");
        return OK;
    }
    ndk::ScopedAStatus onLockoutTimed(int64_t) override {
        add("lockout-timed");
        return OK;
    }
    ndk::ScopedAStatus onLockoutPermanent() override {
        add("lockout-perm");
        return OK;
    }
    ndk::ScopedAStatus onLockoutCleared() override {
        add("lockout-cleared");
        return OK;
    }
    ndk::ScopedAStatus onEnrollmentsEnumerated(const std::vector<int32_t>& v) override {
        add("enum:" + std::to_string(v.size()));
        return OK;
    }
    ndk::ScopedAStatus onEnrollmentsRemoved(const std::vector<int32_t>& v) override {
        add("removed:" + std::to_string(v.size()));
        return OK;
    }
    ndk::ScopedAStatus onFeaturesRetrieved(const std::vector<Feature>&) override { return OK; }
    ndk::ScopedAStatus onAuthenticatorIdRetrieved(int64_t) override { return OK; }
    ndk::ScopedAStatus onAuthenticatorIdInvalidated(int64_t) override { return OK; }
    ndk::ScopedAStatus onSessionClosed() override {
        add("closed");
        return OK;
    }
    ndk::ScopedAStatus onAuthenticationFrame(const AuthenticationFrame&) override { return OK; }
    ndk::ScopedAStatus onEnrollmentFrame(const EnrollmentFrame&) override { return OK; }
};

static kmd::HardwareAuthToken hatFor(int64_t challenge) {
    kmd::HardwareAuthToken h;
    h.challenge = challenge;
    h.authenticatorType = kmd::HardwareAuthenticatorType::PASSWORD;
    h.mac.assign(32, 7);
    return h;
}

static std::shared_ptr<Session> open(std::shared_ptr<Shared> sh, std::shared_ptr<Recorder> rec) {
    return ndk::SharedRefBase::make<Session>(sh, 10, rec);
}

int main() {
    char tmpl[] = "/tmp/face_sess_XXXXXX";
    std::string root = mkdtemp(tmpl);
    auto sdk = std::make_unique<fake::FakeSdk>();
    fake::FakeSdk* rawSdk = sdk.get();
    auto shared = std::make_shared<Shared>();
    shared->userRoot = root;
    shared->engine = std::make_unique<motoface::ArcEngine>(std::move(sdk));
    CHECK(shared->engine->open("tagtagtag", {}));

    std::shared_ptr<common::ICancellationSignal> cancel;

    // 1) enroll with a bad token is refused, a good one completes
    {
        auto rec = std::make_shared<Recorder>();
        auto s = open(shared, rec);
        s->enroll(hatFor(1234), EnrollmentType::DEFAULT, {}, std::nullopt, &cancel);
        CHECK(rec->count("error:2") == 1);  // UNABLE_TO_PROCESS: no challenge yet

        s->generateChallenge();
        CHECK(rec->wait("challenge"));
        kmd::HardwareAuthToken wrong = hatFor(rec->challenge + 1);
        s->enroll(wrong, EnrollmentType::DEFAULT, {}, std::nullopt, &cancel);
        CHECK(rec->count("error:2") == 2);

        s->enroll(hatFor(rec->challenge), EnrollmentType::DEFAULT, {}, std::nullopt, &cancel);
        CHECK(cancel != nullptr);
        CHECK(rec->wait("enrolled"));
        CHECK(rec->count("progress") == 20);  // 21 frames: 20 progress + the final 0
        s->enumerateEnrollments();
        CHECK(rec->wait("enum:1"));

        // a second enrollment while one exists is refused
        s->enroll(hatFor(rec->challenge), EnrollmentType::DEFAULT, {}, std::nullopt, &cancel);
        CHECK(rec->count("error:4") == 1);  // NO_SPACE
        s->close();
    }

    // 2) authenticate: match, then reject x3 -> failed, then lockout after 5
    {
        auto rec = std::make_shared<Recorder>();
        auto s = open(shared, rec);
        s->enumerateEnrollments();
        CHECK(rec->wait("enum:1"));  // persisted across sessions

        gIdentity = 5;
        s->authenticate(0, &cancel);
        CHECK(rec->wait("auth-ok"));
        CHECK(rec->count("auth-ok-legacy") == 0);

        gIdentity = 9;  // someone else
        int fails = 0;
        for (int i = 0; i < 5; i++) {
            rec->clear();
            s->authenticate(0, &cancel);
            if (i < 4) {
                CHECK(rec->wait("auth-fail"));
                fails++;
            } else {
                CHECK(rec->wait("auth-fail"));
                CHECK(rec->wait("lockout-timed"));  // 5th consecutive failure
            }
        }
        rec->clear();
        s->authenticate(0, &cancel);  // locked out: no camera, no attempt
        CHECK(rec->wait("lockout-timed"));
        CHECK(rec->count("auth-fail") == 0);
        CHECK(cancel == nullptr);

        // lockout reset needs a credential-shaped token
        kmd::HardwareAuthToken bad;
        s->resetLockout(bad);
        CHECK(rec->wait("error:2"));
        s->resetLockout(hatFor(0));
        CHECK(rec->wait("lockout-cleared"));

        gIdentity = 5;
        rec->clear();
        s->authenticate(0, &cancel);
        CHECK(rec->wait("auth-ok"));
        s->close();
    }

    // 3) no face in view: timeout is not a failed attempt; cancel yields CANCELED
    {
        auto rec = std::make_shared<Recorder>();
        auto s = open(shared, rec);
        gFaceMarker = 0;
        s->authenticate(0, &cancel);
        CHECK(cancel != nullptr);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        cancel->cancel();
        CHECK(rec->wait("error:5"));  // CANCELED
        CHECK(rec->count("auth-fail") == 0);
        cancel->cancel();  // idempotent
        CHECK(rec->count("error:5") == 1);
        gFaceMarker = 1;
        s->close();
    }

    // 4) camera unavailable -> HW_UNAVAILABLE
    {
        auto rec = std::make_shared<Recorder>();
        auto s = open(shared, rec);
        gCameraOk = false;
        s->authenticate(0, &cancel);
        CHECK(rec->wait("error:1"));
        gCameraOk = true;
        s->close();
    }

    // 5) removal, then not enrolled
    {
        auto rec = std::make_shared<Recorder>();
        auto s = open(shared, rec);
        s->enumerateEnrollments();
        CHECK(rec->wait("enum:1"));
        // find the id through the store
        motoface::TemplateStore st(shared->userDir(10));
        std::string err;
        auto stored = st.load(&err);
        CHECK(stored.has_value());
        s->removeEnrollments({stored->enrollmentId});
        CHECK(rec->wait("removed:1"));
        rec->clear();
        s->authenticate(0, &cancel);
        CHECK(rec->wait("error:2"));
        CHECK(shared->engine->hasTemplates() == false);
        s->close();
    }

    // 6) a corrupt store means re-enroll, never a crash or a silent pass
    {
        motoface::TemplateStore st(shared->userDir(11));
        motoface::StoredFace f;
        f.enrollmentId = 3;
        f.features = {motoface::FeatureBlob(64, 1)};
        CHECK(st.save(f));
        std::string file = shared->userDir(11) + "/face.bin";
        FILE* fp = fopen(file.c_str(), "r+b");
        fseek(fp, 30, SEEK_SET);
        fputc(0x55, fp);
        fclose(fp);
        auto rec = std::make_shared<Recorder>();
        auto s = ndk::SharedRefBase::make<Session>(shared, 11, rec);
        s->authenticate(0, &cancel);
        CHECK(rec->wait("error:8"));  // REENROLL_REQUIRED
        s->close();
    }

    // 7) the enrollment preview: drawn while enrolling, stopped at its end, and a
    //    dead surface never breaks the enrollment
    {// start clean: remove the face from the earlier cases
     {auto rec = std::make_shared<Recorder>();
    auto s = ndk::SharedRefBase::make<Session>(shared, 12, rec);
    ANativeWindow win;
    {
        s->generateChallenge();
        CHECK(rec->wait("challenge"));
        FaceEnrollOptions opts;
        opts.hardwareAuthToken = hatFor(rec->challenge);
        opts.surfacePreview.emplace(&win);
        CHECK(win.refs == 2);  // the framework's wrapper holds one reference
        s->enrollWithOptions(opts, &cancel);
        CHECK(cancel != nullptr);
        CHECK(win.refs == 3);  // ... and so does the renderer while it draws
        CHECK(rec->wait("enrolled"));
        // the renderer stopped (and let go of the surface) BEFORE the terminal
        // callback, so the framework can release the surface right after it
        CHECK(win.refs == 2);
    }
    CHECK(win.posts > 5);                                           // frames reached the surface
    CHECK(win.geometryCalls == 1 && win.w == 480 && win.h == 480);  // our own size
    {  // the picture: gray frame -> opaque gray pixels in the middle
        std::lock_guard l(win.m);
        const uint8_t* mid = win.pixels.data() + ((win.h / 2) * win.lastStride + win.w / 2) * 4;
        CHECK(mid[0] > 100 && mid[0] < 160 && mid[3] == 0xff);
    }
    int posts = win.posts;
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    CHECK(win.posts == posts);  // nothing drawn after the enrollment ended
    s->close();
    s.reset();
    CHECK(win.refs == 1);  // every reference was released
}
// a surface that is already gone: the enrollment must still complete
{
    auto rec = std::make_shared<Recorder>();
    auto s = ndk::SharedRefBase::make<Session>(shared, 13, rec);
    ANativeWindow win;
    win.gone = true;
    s->generateChallenge();
    CHECK(rec->wait("challenge"));
    FaceEnrollOptions opts;
    opts.hardwareAuthToken = hatFor(rec->challenge);
    opts.surfacePreview.emplace(&win);
    s->enrollWithOptions(opts, &cancel);
    CHECK(rec->wait("enrolled"));
    CHECK(win.posts == 0);
    s->close();
    s.reset();
    opts.surfacePreview.reset();
    CHECK(win.refs == 1);
}
// no surface at all (legacy enroll): works exactly as before
{
    auto rec = std::make_shared<Recorder>();
    auto s = ndk::SharedRefBase::make<Session>(shared, 14, rec);
    s->generateChallenge();
    CHECK(rec->wait("challenge"));
    s->enroll(hatFor(rec->challenge), EnrollmentType::DEFAULT, {}, std::nullopt, &cancel);
    CHECK(rec->wait("enrolled"));
    s->close();
}
}

(void)rawSdk;
printf(gFailures == 0 ? "SESSION HARNESS PASSED\n" : "%d FAILURE(S)\n", gFailures);
return gFailures == 0 ? 0 : 1;
}
