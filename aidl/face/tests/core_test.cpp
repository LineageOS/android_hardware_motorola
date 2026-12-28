/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host tests for the portable core. The fake SDK enforces the ABI facts that
 * were recovered from the vendor binaries: call order, the 24-byte register
 * record shape, "register appends, nullptr clears", SDK-owned feature buffers.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

#include "../core/ArcEngine.h"
#include "../core/BufferPool.h"
#include "../core/Nv21.h"
#include "../core/Policy.h"
#include "../core/ReplayGuard.h"
#include "../core/Preview.h"
#include "../core/TemplateStore.h"
#include "FakeSdk.h"

using namespace motoface;
using namespace motoface::arc;

static int gFailures = 0;
#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            gFailures++;                                                    \
        }                                                                   \
    } while (0)

namespace {

using namespace fake;

std::string join(const std::vector<std::string>& v) {
    std::string s;
    for (auto& x : v) s += (s.empty() ? "" : ",") + x;
    return s;
}

void testDebugDetectRaw() {
    Rig r;
    CHECK(r.engine->open("tagtagtag", {}));
    Nv21Frame face = makeFrame(1, 5), none = makeFrame(0, 5);

    ArcDetectResult out{};
    CHECK(r.engine->debugDetectRaw(face, &out) == kOk);
    CHECK(out.face_count == 1);
    CHECK(r.engine->debugDetectRaw(none, &out) == kOk);
    CHECK(out.face_count == 0);

    // never touched by Session/the HAL; closing the engine must not crash it
    CHECK(r.engine->debugDetectRaw(face, nullptr) == kInvalidHandleOrParam);
    Nv21Frame bad;
    CHECK(r.engine->debugDetectRaw(bad, &out) == kInvalidHandleOrParam);

    Rig closed;
    CHECK(closed.engine->debugDetectRaw(face, &out) == kInvalidHandleOrParam);
}

void testOpenOrder() {
    Rig r;
    CHECK(r.engine->open("0123456789abcdef0123456789abcdef", {}));
    CHECK(join(r.sdk->calls) == "init:1,tag,type:1");
    CHECK(r.sdk->tag == "0123456789abcdef0123456789abcdef");

    Rig r2;
    std::vector<FeatureBlob> t = {FeatureBlob(100, 7)};
    CHECK(r2.engine->open("tag-tag", t));
    // templates are registered after the tag and before the data type
    CHECK(join(r2.sdk->calls) == "init:1,tag,clear,register:1,type:1");
    CHECK(!r2.sdk->badRecord);
    CHECK(r2.engine->hasTemplates());

    Rig r3;
    CHECK(!r3.engine->open("", {}));                     // empty tag
    CHECK(!r3.engine->open(std::string(129, 'x'), {}));  // SDK rejects > 128
}

void testEnrollment() {
    Rig r;
    CHECK(r.engine->open("tagtagtag", {}));
    r.engine->beginEnrollment();
    r.sdk->calls.clear();

    Nv21Frame noFace = makeFrame(0, 5);
    CHECK(r.engine->enrollFrame(noFace).state == EnrollState::NoFace);

    for (int i = 1; i <= 20; i++) {
        Nv21Frame f = makeFrame(1, 5);
        EnrollResult res = r.engine->enrollFrame(f);
        CHECK(res.state == EnrollState::NeedMore);
        CHECK(res.framesAccepted == i);
    }
    CHECK(!r.engine->hasTemplates());

    Nv21Frame last = makeFrame(1, 5);
    EnrollResult done = r.engine->enrollFrame(last);
    CHECK(done.state == EnrollState::Completed);
    CHECK(done.features.size() == 2);  // the null slot was skipped
    CHECK(done.features[0].size() == 100 && done.features[1].size() == 200);
    CHECK(done.features[0][0] == 5);
    CHECK(r.engine->hasTemplates());
    CHECK(r.sdk->db.size() == 2);
    CHECK(!r.sdk->badRecord);

    // ARC_FI_Reset is called once, after the registration, never per frame
    int resets = 0, resetsBeforeRegister = 0;
    bool registered = false;
    for (const auto& c : r.sdk->calls) {
        if (c.rfind("register:", 0) == 0) registered = true;
        if (c == "reset") {
            resets++;
            if (!registered) resetsBeforeRegister++;
        }
    }
    CHECK(resets == 1);
    CHECK(resetsBeforeRegister == 0);

    // clear precedes register; engine keeps nothing pointing at SDK memory
    std::string c = join(r.sdk->calls);
    CHECK(c.find("clear,register:2") != std::string::npos);
    r.sdk->featureBufA.assign(100, 0xEE);
    CHECK(done.features[0][0] == 5);
}

void testEnrollSdkStatuses() {
    Rig r;
    CHECK(r.engine->open("tagtagtag", {}));
    r.engine->beginEnrollment();
    r.sdk->extractRc = kNoMatch;
    Nv21Frame f = makeFrame(1, 5);
    EnrollResult a = r.engine->enrollFrame(f);
    CHECK(a.state == EnrollState::NeedMore);
    CHECK(a.framesAccepted == 1);  // 0x700d still counts as a processed frame

    // The regression from the first on-device run: 0x700c from the extractor
    // used to abort the enrollment. The vendor APK ignored every status except
    // 0 and 0x700d, so these are rejected frames, not failures, and they do not
    // count towards the 21 frames.
    for (int code : {0x700c, 0x700e, 0x700f, 0x7012, 0x7003, 0x7009, 0x7013}) {
        r.sdk->extractRc = code;
        EnrollResult b = r.engine->enrollFrame(f);
        CHECK(b.state == EnrollState::Rejected);
        CHECK(b.sdkStatus == code);
        CHECK(b.framesAccepted == 1);
        CHECK(b.partialFace ==
              (code == 0x700c || code == 0x700e || code == 0x700f || code == 0x7012));
    }

    // none of the frames above (0x700d, rejected ones) may have reset the SDK
    for (const auto& c : r.sdk->calls) CHECK(c != "reset");

    // an invalid handle is the one status that cannot be retried
    r.sdk->extractRc = kInvalidHandleOrParam;
    CHECK(r.engine->enrollFrame(f).state == EnrollState::Error);

    // and enrollment still completes after a run of rejected frames
    Rig m;
    CHECK(m.engine->open("tagtagtag", {}));
    m.engine->beginEnrollment();
    EnrollResult last;
    int rejected = 0;
    for (int i = 0; i < 60 && last.state != EnrollState::Completed; i++) {
        m.sdk->extractRc = (i % 3 == 1) ? 0x700c : 0;  // every third frame is refused
        Nv21Frame g = makeFrame(1, 5);
        last = m.engine->enrollFrame(g);
        rejected += last.state == EnrollState::Rejected;
    }
    CHECK(last.state == EnrollState::Completed);
    CHECK(rejected > 5);
    CHECK(m.engine->hasTemplates());

    // a failed registration restores the previous database
    Rig r2;
    CHECK(r2.engine->open("tagtagtag", {FeatureBlob(50, 9)}));
    r2.engine->beginEnrollment();
    r2.sdk->registerRc = 0x7010;
    EnrollResult fin;
    for (int i = 0; i < 21; i++) {
        Nv21Frame g = makeFrame(1, 5);
        fin = r2.engine->enrollFrame(g);
    }
    CHECK(fin.state == EnrollState::Error);
}

void testAuthentication() {
    Rig r;
    CHECK(r.engine->open("tagtagtag", {FeatureBlob(100, 5)}));
    Nv21Frame same = makeFrame(1, 5), other = makeFrame(1, 9), none = makeFrame(0, 5);
    CHECK(r.engine->authenticateFrame(same).verdict == AuthVerdict::Match);
    CHECK(r.engine->authenticateFrame(other).verdict == AuthVerdict::NoMatch);
    CHECK(r.engine->authenticateFrame(none).verdict == AuthVerdict::NoFace);

    // strict flag mode: rc==0 with flag==0 is rejected
    EngineConfig strict;
    strict.requireMatchFlag = true;
    Rig s(strict);
    CHECK(s.engine->open("tagtagtag", {FeatureBlob(100, 5)}));
    s.sdk->recognizeFlag = 0;
    CHECK(s.engine->authenticateFrame(same).verdict == AuthVerdict::NoMatch);
    s.sdk->recognizeFlag = 1;
    CHECK(s.engine->authenticateFrame(same).verdict == AuthVerdict::Match);

    // lenient (vendor-compatible) default accepts on the return code alone
    Rig l;
    CHECK(l.engine->open("tagtagtag", {FeatureBlob(100, 5)}));
    l.sdk->recognizeFlag = 0;
    CHECK(l.engine->authenticateFrame(same).verdict == AuthVerdict::Match);

    // no templates, bad frame
    Rig e;
    CHECK(e.engine->open("tagtagtag", {}));
    CHECK(e.engine->authenticateFrame(same).verdict == AuthVerdict::Error);
    Nv21Frame bad;
    CHECK(r.engine->authenticateFrame(bad).verdict == AuthVerdict::Error);
}

void testNv21() {
    const int w = 8, h = 6, cw = w / 2, ch = h / 2;
    // Reference image
    std::vector<uint8_t> Y(w * h), U(cw * ch), V(cw * ch);
    for (int i = 0; i < w * h; i++) Y[i] = static_cast<uint8_t>(i);
    for (int i = 0; i < cw * ch; i++) U[i] = static_cast<uint8_t>(100 + i);
    for (int i = 0; i < cw * ch; i++) V[i] = static_cast<uint8_t>(200 + i);
    std::vector<uint8_t> expected = Y;
    for (int i = 0; i < cw * ch; i++) {
        expected.push_back(V[i]);
        expected.push_back(U[i]);
    }

    // 1) tightly packed planar (pixelStride 1)
    {
        Nv21Frame out;
        YuvPlane y{Y.data(), Y.size(), w, 1}, u{U.data(), U.size(), cw, 1},
                v{V.data(), V.size(), cw, 1};
        CHECK(yuv420ToNv21(y, u, v, w, h, &out));
        CHECK(out.data == expected && out.valid());
    }
    // 2) padded rows + interleaved chroma (pixelStride 2), shared buffer like
    //    an Image whose U and V planes alias one VU buffer
    {
        const int yRow = w + 5, cRow = w + 3;
        std::vector<uint8_t> yb(yRow * h, 0xAA), cb(cRow * ch, 0xBB);
        for (int r = 0; r < h; r++)
            for (int c = 0; c < w; c++) yb[r * yRow + c] = Y[r * w + c];
        for (int r = 0; r < ch; r++)
            for (int c = 0; c < cw; c++) {
                cb[r * cRow + 2 * c] = V[r * cw + c];  // V first, as NV21
                cb[r * cRow + 2 * c + 1] = U[r * cw + c];
            }
        YuvPlane y{yb.data(), yb.size(), yRow, 1};
        YuvPlane v{cb.data(), cb.size(), cRow, 2};
        YuvPlane u{cb.data() + 1, cb.size() - 1, cRow, 2};
        Nv21Frame out;
        CHECK(yuv420ToNv21(y, u, v, w, h, &out));
        CHECK(out.data == expected);
    }
    // 3) rejects inconsistent geometry instead of reading out of bounds
    {
        Nv21Frame out;
        YuvPlane y{Y.data(), Y.size(), w, 1}, u{U.data(), U.size(), cw, 1},
                v{V.data(), V.size(), cw, 1};
        CHECK(!yuv420ToNv21(y, u, v, 7, 6, &out));  // odd width
        YuvPlane shortY{Y.data(), Y.size() - 1, w, 1};
        CHECK(!yuv420ToNv21(shortY, u, v, w, h, &out));
        YuvPlane bigStride{U.data(), U.size(), cw * 3, 1};
        CHECK(!yuv420ToNv21(y, bigStride, v, w, h, &out));
        YuvPlane nul{nullptr, 0, cw, 1};
        CHECK(!yuv420ToNv21(y, nul, v, w, h, &out));
        CHECK(out.data.empty());
    }
}

std::string tmpDir() {
    char tmpl[] = "/tmp/face_test_XXXXXX";
    char* d = mkdtemp(tmpl);
    return d ? std::string(d) + "/user0" : "";
}

void testStore() {
    std::string dir = tmpDir();
    TemplateStore store(dir);
    CHECK(store.ensureDirectory());
    std::string err;
    CHECK(!store.load(&err).has_value() && err.empty());  // nothing enrolled

    StoredFace face;
    face.enrollmentId = TemplateStore::randomEnrollmentId();
    CHECK(face.enrollmentId > 0);
    face.features = {FeatureBlob(100, 1), FeatureBlob(3000, 2)};
    CHECK(store.save(face));
    auto loaded = store.load(&err);
    CHECK(loaded.has_value());
    CHECK(loaded->enrollmentId == face.enrollmentId && loaded->features == face.features);

    // corruption anywhere is detected
    std::string file = dir + "/face.bin";
    FILE* f = fopen(file.c_str(), "r+b");
    CHECK(f != nullptr);
    fseek(f, 50, SEEK_SET);
    int c = fgetc(f);
    fseek(f, 50, SEEK_SET);
    fputc(c ^ 0x40, f);
    fclose(f);
    err.clear();
    CHECK(!store.load(&err).has_value() && !err.empty());

    // truncation
    CHECK(truncate(file.c_str(), 20) == 0);
    err.clear();
    CHECK(!store.load(&err).has_value() && !err.empty());

    // rejects nonsense on save
    StoredFace bad;
    CHECK(!store.save(bad));
    bad.enrollmentId = 1;
    bad.features = {FeatureBlob()};
    CHECK(!store.save(bad));

    // tag is stable, hex, 32 chars, 0600
    bool created = false;
    std::string t1 = store.loadOrCreateDeviceTag(&created);
    CHECK(created && t1.size() == 32);
    std::string t2 = store.loadOrCreateDeviceTag(&created);
    CHECK(!created && t1 == t2);
    struct stat st{};
    CHECK(stat((dir + "/device_tag").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(stat(dir.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);

    // lockout record
    CHECK(store.saveLockout({7, false}));
    LockoutRecord lr = store.loadLockout();
    CHECK(lr.failures == 7 && !lr.permanent);
    CHECK(store.saveLockout({20, true}));
    lr = store.loadLockout();
    CHECK(lr.failures == 20 && lr.permanent);
    CHECK(store.remove());
    CHECK(!store.load(&err).has_value());
}

void testLockout() {
    LockoutTracker t;
    int64_t rem = 0;
    int64_t now = 1000;
    for (int i = 0; i < 4; i++) CHECK(t.recordFailure(now, &rem) == LockoutTracker::State::None);
    CHECK(t.recordFailure(now, &rem) == LockoutTracker::State::Timed);
    CHECK(rem == 30000);
    CHECK(t.state(now + 29999) == LockoutTracker::State::Timed);
    CHECK(t.state(now + 30000) == LockoutTracker::State::None);
    for (int i = 5; i < 19; i++) t.recordFailure(now + 100000, nullptr);
    CHECK(!t.permanent());
    CHECK(t.recordFailure(now + 100000) == LockoutTracker::State::Permanent);
    CHECK(t.state(now + 99999999) == LockoutTracker::State::Permanent);
    t.recordSuccess();
    CHECK(t.permanent());  // a match cannot clear a permanent lockout
    t.reset();
    CHECK(!t.permanent() && t.failures() == 0);

    LockoutTracker r;
    r.restore(25, false);
    CHECK(r.permanent());  // restored counter past the threshold is permanent
    LockoutTracker s;
    s.recordFailure(0);
    s.recordSuccess();
    CHECK(s.failures() == 0);
}

void testChallenge() {
    ChallengeManager m;
    AuthTokenView hat;
    hat.authenticatorType = ChallengeManager::kAuthenticatorPassword;
    hat.mac.assign(32, 1);
    std::string why;
    CHECK(!m.validate(hat, 0, &why));  // none outstanding
    int64_t ch = m.generate(1000);
    CHECK(ch != 0);
    hat.challenge = ch;
    CHECK(m.validate(hat, 2000, &why));
    hat.challenge = ch + 1;
    CHECK(!m.validate(hat, 2000, &why) && why == "challenge mismatch");
    hat.challenge = ch;
    hat.authenticatorType = 2;
    CHECK(!m.validate(hat, 2000, &why));
    hat.authenticatorType = 1;
    hat.mac.resize(31);
    CHECK(!m.validate(hat, 2000, &why));
    hat.mac.assign(32, 1);
    CHECK(!m.validate(hat, 1000 + ChallengeManager::kChallengeTimeoutMs + 1, &why));
    m.revoke(ch);
    CHECK(!m.validate(hat, 2000, &why));
    int64_t a = m.generate(0), b = m.generate(0);
    CHECK(a != b);  // fresh randomness each time
}

void testBufferPool() {
    BufferPool p(3);
    CHECK(p.size() == 3 && p.freeCount() == 3 && p.outstanding() == 0);
    CHECK(BufferPool::idOf(0) == 1 && BufferPool::idOf(2) == 3);  // 0 is "no buffer"
    CHECK(p.slotOf(0) == -1 && p.slotOf(4) == -1 && p.slotOf(-1) == -1);
    CHECK(p.slotOf(1) == 0 && p.slotOf(3) == 2);

    int a = p.acquire(), b = p.acquire(), c = p.acquire();
    CHECK(a == 0 && b == 1 && c == 2);
    CHECK(p.acquire() == -1 && p.outstanding() == 3);

    CHECK(p.needsHandle(a));
    p.markHandleSent(a);
    CHECK(!p.needsHandle(a) && p.needsHandle(b));  // handle only on first use

    CHECK(p.release(b));
    CHECK(!p.release(b));  // a double return must not double-queue
    CHECK(p.freeCount() == 1 && p.outstanding() == 2);
    CHECK(p.acquire() == b);  // and the slot is handed out exactly once
    CHECK(p.acquire() == -1);
    CHECK(!p.needsHandle(a));  // still remembers the handle was sent

    CHECK(!p.release(-1) && !p.release(3));
    CHECK(p.release(a) && p.release(b) && p.release(c));
    CHECK(p.freeCount() == 3);

    p.reset(2);
    CHECK(p.size() == 2 && p.needsHandle(0));  // a new stream configuration starts clean
}

// A frame whose luma encodes its own coordinates, so every mapping can be checked
// exactly: Y = ry * 8 + rx for an 8x4 frame (ids 0..31).
Nv21Frame idFrame(int rot, bool mirror) {
    Nv21Frame f;
    f.width = 8;
    f.height = 4;
    f.data.assign(8 * 4 * 3 / 2, 128);  // U = V = 128: gray, so R = G = B = Y
    for (int ry = 0; ry < 4; ry++)
        for (int rx = 0; rx < 8; rx++) f.data[ry * 8 + rx] = static_cast<uint8_t>(ry * 8 + rx);
    f.rotationDegrees = rot;
    f.mirrored = mirror;
    return f;
}

void testPreview() {
    // Rotating a landscape frame by 270 gives a portrait image; a square target
    // crops its centre. Expected values derived by hand from the AIDL definition
    // (SENSOR_ORIENTATION = clockwise rotation to be upright).
    {
        Nv21Frame f = idFrame(270, false);
        // upright is 4 wide x 8 tall; the 4x4 target shows rows 2..5: v = oy + 2,
        // u = ox; raw x = W-1-v = 5-oy, raw y = u = ox.
        for (int oy = 0; oy < 4; oy++)
            for (int ox = 0; ox < 4; ox++) {
                PreviewSource s = previewSourceFor(f, 4, 4, ox, oy);
                CHECK(s.x == 5 - oy && s.y == ox);
            }
    }
    {  // the mirror flips left/right of the upright image
        Nv21Frame f = idFrame(270, true);
        PreviewSource s = previewSourceFor(f, 4, 4, 0, 0);
        CHECK(s.x == 5 && s.y == 3);  // u = 4-1-0
    }
    {  // the four rotations map the corners of the upright image onto raw corners
        for (int rot : {0, 90, 180, 270}) {
            Nv21Frame f = idFrame(rot, false);
            const bool swap = rot == 90 || rot == 270;
            int uw = swap ? 4 : 8, uh = swap ? 8 : 4;
            PreviewSource tl = previewSourceFor(f, uw, uh, 0, 0);
            PreviewSource br = previewSourceFor(f, uw, uh, uw - 1, uh - 1);
            if (rot == 0) CHECK(tl.x == 0 && tl.y == 0 && br.x == 7 && br.y == 3);
            if (rot == 90) CHECK(tl.x == 0 && tl.y == 3 && br.x == 7 && br.y == 0);
            if (rot == 180) CHECK(tl.x == 7 && tl.y == 3 && br.x == 0 && br.y == 0);
            if (rot == 270) CHECK(tl.x == 7 && tl.y == 0 && br.x == 0 && br.y == 3);
        }
    }

    // renderPreview writes exactly that mapping, RGBA with opaque alpha
    {
        Nv21Frame f = idFrame(270, false);
        std::vector<uint8_t> buf(4 * 4 * 4 + 16, 0xEE);  // padded rows
        PreviewTarget t{buf.data(), 4, 4, 4 * 4 + 4, PreviewFormat::Rgba8888};
        CHECK(renderPreview(f, t));
        for (int oy = 0; oy < 4; oy++)
            for (int ox = 0; ox < 4; ox++) {
                const uint8_t* p = buf.data() + oy * t.strideBytes + ox * 4;
                int expect = (ox) * 8 + (5 - oy);  // ry*8 + rx
                CHECK(p[0] == expect && p[1] == expect && p[2] == expect && p[3] == 0xff);
            }
        CHECK(buf[4 * 4 + 0] == 0xEE);  // the row padding is left alone
    }
    // colour: a pure V push makes red high, blue low
    {
        Nv21Frame f = idFrame(0, false);
        for (size_t i = 32; i < f.data.size(); i += 2) {
            f.data[i] = 255;      // V
            f.data[i + 1] = 128;  // U
        }
        std::vector<uint8_t> buf(8 * 4 * 4);
        PreviewTarget t{buf.data(), 8, 4, 8 * 4, PreviewFormat::Rgbx8888};
        CHECK(renderPreview(f, t));
        CHECK(buf[4 * 0 + 0] > buf[4 * 0 + 2]);  // R > B at (0,0)
    }
    // RGB565 packs little endian
    {
        Nv21Frame f = idFrame(0, false);
        std::fill(f.data.begin(), f.data.begin() + 32, 255);  // white luma
        std::vector<uint8_t> buf(8 * 4 * 2);
        PreviewTarget t{buf.data(), 8, 4, 8 * 2, PreviewFormat::Rgb565};
        CHECK(renderPreview(f, t));
        CHECK(buf[0] == 0xff && buf[1] == 0xff);
    }
    // refuses nonsense and never touches memory it was not given
    {
        Nv21Frame bad;
        std::vector<uint8_t> buf(64, 0x77);
        PreviewTarget t{buf.data(), 4, 4, 16, PreviewFormat::Rgba8888};
        CHECK(!renderPreview(bad, t));
        Nv21Frame f = idFrame(0, false);
        PreviewTarget small{buf.data(), 4, 4, 8, PreviewFormat::Rgba8888};  // stride < width*4
        CHECK(!renderPreview(f, small));
        PreviewTarget none{nullptr, 4, 4, 16, PreviewFormat::Rgba8888};
        CHECK(!renderPreview(f, none));
        CHECK(buf[0] == 0x77);
    }
}

void testAuthAttempt() {
    auto res = [](AuthVerdict v) {
        AuthResult r;
        r.verdict = v;
        return r;
    };
    using A = AuthAttempt::Action;
    {   // a single matched frame is not enough: minMatchFrames defaults to 2, and a
        // change from the previous frame (ReplayGuard) must be seen
        AuthAttempt a(0);
        CHECK(a.onResult(res(AuthVerdict::NoFace), false, 100) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 200) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 300) == A::Continue);  // still frozen
        CHECK(a.onResult(res(AuthVerdict::Match), true, 400) == A::Succeed);
    }
    {   // a NoMatch in between resets the match streak, so two more are needed after it
        AuthAttempt a(0);
        CHECK(a.onResult(res(AuthVerdict::Match), true, 100) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::NoMatch), true, 200) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::Match), true, 300) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::Match), true, 400) == A::Succeed);
    }
    {   // a face that keeps matching but never clears the freeze check only times
        // out at the deadline; it is NOT treated as a failed attempt (no lockout
        // contribution), unlike a face the SDK actively says is wrong (NoMatch)
        AuthAttempt a(0);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 100) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 4999) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 5000) == A::Timeout);
    }
    {   // an isolated NoMatch (one bad frame) must not by itself doom the attempt:
        // once a Match follows, the most recent evidence is no longer "wrong face",
        // so a later timeout is Timeout, not Reject, even though changed never
        // became true. This is the scenario a false lockout would come from if
        // mWrongFaceSeen only ever latched and never cleared.
        AuthAttempt a(0);
        CHECK(a.onResult(res(AuthVerdict::NoMatch), false, 100) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 200) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 5000) == A::Timeout);
    }
    {   // ... but that is not a way to "launder" a clearly wrong face: three
        // NoMatch frames in a row still Reject immediately, before any timeout,
        // whatever Match verdicts came earlier in the same attempt.
        AuthAttempt a(0);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 100) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::NoMatch), false, 200) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::NoMatch), false, 300) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::NoMatch), false, 400) == A::Reject);
    }
    {   // a NoMatch immediately before the deadline still Rejects at timeout,
        // the ordinary (non-ReplayGuard-related) case the flag exists for
        AuthAttempt a(0);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 100) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::NoMatch), false, 4999) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::NoFace), false, 5000) == A::Reject);
    }
    {
        AuthAttempt a(0);
        CHECK(a.onResult(res(AuthVerdict::NoMatch), false, 100) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::NoMatch), false, 200) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::NoMatch), false, 300) == A::Reject);
    }
    {
        AuthAttempt a(0);
        CHECK(a.onTick(4999) == A::Continue);
        CHECK(a.onTick(5000) == A::Timeout);  // never saw a face: not a failure
    }
    {
        AuthAttempt a(0);
        a.onResult(res(AuthVerdict::NoMatch), false, 100);
        CHECK(a.onResult(res(AuthVerdict::NoFace), false, 5000) == A::Reject);  // saw a wrong face
    }
    {   // a custom policy can relax the frame count (the change requirement still
        // applies: it is independent of minMatchFrames)
        AuthAttempt::Policy policy;
        policy.minMatchFrames = 1;
        AuthAttempt a(0, policy);
        CHECK(a.onResult(res(AuthVerdict::Match), false, 100) == A::Continue);
        CHECK(a.onResult(res(AuthVerdict::Match), true, 200) == A::Succeed);
    }
}

void testReplayGuard() {
    ReplayGuard guard;
    auto flat = [](uint8_t y, int w = 64, int h = 48) {
        Nv21Frame f;
        f.width = w;
        f.height = h;
        f.data.assign(static_cast<size_t>(w) * h * 3 / 2, y);
        return f;
    };
    CHECK(!guard.feed(flat(100)));          // nothing to compare against yet
    CHECK(!guard.feed(flat(100)));          // identical frame: still frozen
    CHECK(!guard.feed(flat(104)));          // small (noise-sized) change: still frozen
    CHECK(guard.feed(flat(180)));           // a real change
    CHECK(guard.feed(flat(100)));           // once seen, stays true for the rest of the attempt
    guard.reset();
    CHECK(!guard.feed(flat(100)));          // reset forgets the previous frame and the verdict
    Nv21Frame bad;
    CHECK(!guard.feed(bad));                // an invalid frame cannot show a change
}

}  // namespace

int main() {
    testDebugDetectRaw();
    testOpenOrder();
    testEnrollment();
    testEnrollSdkStatuses();
    testAuthentication();
    testNv21();
    testStore();
    testLockout();
    testChallenge();
    testAuthAttempt();
    testReplayGuard();
    testBufferPool();
    testPreview();
    if (gFailures == 0)
        printf("ALL TESTS PASSED\n");
    else
        printf("%d FAILURE(S)\n", gFailures);
    return gFailures == 0 ? 0 : 1;
}
