# Motorola AIDL face HAL (ArcSoft, no vendor APK)

`android.hardware.biometrics.face-service.arcsoft.motorola` is an AIDL V5
`android.hardware.biometrics.face.IFace` implementation that drives the ArcSoft
FaceID SDK Motorola ships (`libarcsoft_faceid.so` + `libmpbase.so`) directly. It
replaces `MotoFaceUnlockArcSoft.apk`, `libarcsoft-lib.so` (the vendor JNI bridge)
and the Binder bridge in front of them.

Status: working on rtwo (Moto X40) with SELinux enforcing: the front camera opens, real
640x480 frames reach ArcSoft, enrollment (with the live preview), authentication and removal
succeed, and no avc denial is left. Templates are not wrapped with a KeyMint key (a
deliberate decision, see "Security model").

## Building it

Add `android.hardware.biometrics.face-service.arcsoft.motorola` to `PRODUCT_PACKAGES`
on a device that ships the ArcSoft SDK, and the bring-up tool `face-arcfi-tool` to
`PRODUCT_PACKAGES_DEBUG` (debug builds only). There is no build-time switch: this
directory builds the ArcSoft implementation only, so a device with a vendor HIDL face
engine needs a HAL of its own rather than a flag here.

## What the vendor APK did, and where it lives now

Established by disassembling the APK (dex) and `libarcsoft-lib.so` (aarch64).

| Vendor path | Here |
|---|---|
| `FaceAuthService` state machine, timers, `onEnrolled/onAuthenticated` | `Session.cpp` (`Operation` worker threads) |
| `Camera2Helper`, `ImageUtils.image2NV21` | `FrameSource` (to do), `core/Nv21.cpp` |
| `ArcImpl` + `libarcsoft-lib.so` (`arcInit/saveFeature/compare`) | `core/ArcEngine.cpp` |
| `SaveRegisterData/GetRegisterData`, AES-GCM via Java `MotoUnlockEncryptor` | `core/TemplateStore.cpp` |
| lockout (`SharedPreferences`, alarms) | `core/Policy.h` `LockoutTracker` + persisted record |
| `generateChallenge` (`java.util.Random`), stored/replayed HAT | `ChallengeManager`, kernel RNG, **no HAT replay** |

## SDK ABI (recovered, not documented by ArcSoft)

Layouts are in `core/ArcSdk.h` with `static_assert`s. Call order, as the vendor
bridge does it:

* open: `ARC_FI_Init(&ctx, 1)` -> `SetDeviceUniqueTag(ctx, tag, strlen)` ->
  `SetRegisterData(ctx, records, n)` (stored templates) -> `SetProcessDataType(ctx, 1)`
* enroll, per frame (**no `ARC_FI_Reset` between frames**: the vendor bridge calls it
  once, after a successful registration; a per-frame reset would wipe the
  extractor's cross-frame state): `DetectFace` (needs `face_count` at offset 64 != 0) ->
  `ExtractFeaturesForRegister(ctx, img, &detect, &set88)`; the frame counter must
  exceed 20 (21st accepted frame) before the features are registered; every call
  that answers 0 or 0x700d counts. Registered with `SetRegisterData` as 24-byte
  records `{ptr, i32 size, 0, 1}`.
* authenticate: `DetectFace` -> `Recognize(ctx, img, &detect, &res24)` -> `Reset`.
  The verdict is the return code (0 match, 0x700d no match). The vendor bridge
  reads the int32 at offset 20 of `res24` but only to choose a log line.
* `SetRegisterData(ctx, NULL, 0)` clears the SDK database; otherwise records are
  *appended*. Re-enrolment must clear first (done in `ArcEngine::registerLocked`).
* Frames are contiguous NV21 (`type 0x802`), **unrotated** 640x480: the vendor
  JNI drops the rotation argument the Java side passes.
* The tag (1..128 bytes) is device-wide and must stay stable: templates are
  bound to it. A new tag means every stored template must be re-enrolled
  (sessions then report `REENROLL_REQUIRED`).

## SDK status codes: what is known

Sources: the vendor APK's `ArcImpl.convertErrorCode` and `FaceAuthService`
bytecode, the JNI bridge, and the first on-device `face-arcfi-tool` run.

| SDK status | Seen from | What we know |
|---|---|---|
| `0` | all | success |
| `0x700d` | Extract (enroll), Recognize | Extract: frame accepted, more needed (APK result 19 = "continue", `remaining=1`). Recognize: no match |
| `0x7002` | DetectFace | no usable face in the frame (fast: 1-5 ms); also an early parameter check inside Recognize |
| `0x700a`, `0x7013` | DetectFace | frame not usable; no further meaning known |
| `0x7008` | Extract (enroll) | APK result 18; meaning unknown. Treated as a rejected frame |
| `0x700c` | Extract (enroll) | APK result 29, which it stores in a flag named `mPartialFace` (shared with `0x700e`, `0x700f`, `0x7012`). Treated as a rejected frame |
| `0x7010` | SetRegisterData | registering the templates failed |
| `2` | SetRegisterData | invalid handle |

The APK's enrollment frame handler reacts to exactly two results: 0 (finished)
and 19 (`0x700d`, progress). **Every other status is ignored: no callback, no stop**;
only the 75 s timeout ends an attempt. `ArcEngine` does the same (`Rejected`), so a
refused frame costs nothing but is not counted towards the 21 frames. The APK
never aborts on an SDK status; only an invalid handle is treated as fatal here.

"Partial face" is the vendor's own variable name for a group of four statuses,
not documentation; the exact cause of each is unproven. On authentication the APK
used the same flag only to choose a vendor error message at timeout.

## Security model

* Sensor strength `CONVENIENCE`. 2D RGB matching has no attestation. The SDK links
  a liveness component (`ArcSoft_LiveFace`), but it is not among the ten functions
  the SDK exports, and control-flow analysis of the binary found no direct call
  from any exported function into it, so there is no supported way for this HAL to
  ask the SDK whether a face is live; no anti-spoofing claim is made for the
  vendor matcher itself. `ReplayGuard` (`core/ReplayGuard.h`) adds a frozen-input
  check of our own in `AuthAttempt`: authentication requires at least two matched
  frames and a real change between some pair of them, which stops the simplest
  attack (replaying one fixed image) and nothing more — a held photo, a moved
  photo or a video all vary from frame to frame and pass exactly like a real face.
  It must not be described as liveness detection or anti-spoofing to a person,
  and it cannot tell a real change in the scene from a uniform shift in ambient
  light (`core/ReplayGuard.h` documents this).
* `AuthenticateSuccess.hat` must be empty for a non-strong sensor, so the
  HAL sends none. The framework still passes that empty token to Keystore
  (`AuthenticationClient` calls `addAuthToken` for every non-BiometricPrompt
  authentication; the strength only gates `resetLockoutTimeBound`); a token without a
  valid MAC cannot be used for any key, which is the intended effect.
* Enrollment needs a token for a challenge this HAL issued (kernel RNG, 10 min).
  The HAT **MAC cannot be verified** here (key is in the TEE); only challenge,
  credential type and MAC length are checked. This is stricter than the vendor APK,
  which stored whatever it was given.
* Templates: `/data/vendor_de/<user>/facedata/face.bin`, 0600 in a 0700 dir, atomic
  writes, CRC-32 per record and per file (integrity, not authenticity). The stored
  feature blob is the raw SDK output (a real file: 1150 bytes, entropy about 4.9
  bits/byte, so structured data, not ciphertext). Protection is FBE + SELinux. They are **not** wrapped with a KeyMint key; that is the
  natural hardening step and the `TemplateStore` boundary is where it goes.
* Lockout: 5 failures -> 30 s, 4 such rounds -> permanent until `resetLockout`.
  Counter persisted; removing the face does not reset it.
* Deliberately **not** ported from the vendor APK: the
  `persist.faceunlock.authentication.skip` test bypass (accepts any face on
  non-production builds), the `isMotoDevice()` manufacturer gate, failed-face image
  dumps (`persist.debug.face.unlock`), HAT replay, `java.util.Random`.

## What AOSP itself offers for liveness (none of it is "liveness")

Checked directly in the `android.hardware.biometrics.face` and
`android.hardware.biometrics.common` AIDL sources: there is no "liveness" or
"spoof" concept anywhere in the contract (a text search for both words across
the whole tree returns nothing). Liveness, if any, is entirely the vendor
HAL's own business; AOSP only sees the self-declared `sensorStrength`
(`CONVENIENCE`/`WEAK`/`STRONG`), which it does not verify. The three things in
the AIDL that sound adjacent, and what they actually are:

* `ISession::detectInteraction()` — detects that *something face-shaped* is in
  front of the sensor, for attention-aware features (e.g. keeping the screen
  on); it does not authenticate and gives no liveness signal. `getSensorProps`
  reports `supportsDetectInteraction = false` here, so the framework never
  calls it.
* `Feature.REQUIRE_DIVERSE_POSES` — "Require a diverse set of poses during
  **enrollment**." Enrollment-time only; it asks for several head angles so
  the stored template is more robust, which makes a single flat photo less
  likely to satisfy every angle, but a short video or a few photos defeat it
  exactly as easily as a real multi-pose enrollment.
* `Feature.REQUIRE_ATTENTION` — "Require the user to look at the device during
  enrollment and authentication." The closest thing to an anti-spoof control
  AOSP defines, but it is a **gaze** check (is the user looking at the
  camera), not a liveness check: a printed photo held up facing the camera
  satisfies "looking at the device" exactly as well as the person it is a
  photo of.

Both `Feature` values are accessibility-overridable (for limited vision or
limited mobility) and are surfaced in Settings as the "Require attention" /
diverse-pose prompts; this HAL answers `getFeatures()` with an empty list and
fails `setFeature()`, i.e. it declares neither supported. That is a normal,
already-handled AOSP degradation path, not a bug: Settings'
`FaceSettingsAttentionPreferenceController` already reverts its toggle
without error when `setFeature()` fails, which is the expected behaviour for
any HAL that does not support the feature.

### Could we back `REQUIRE_ATTENTION` with something real from the SDK?

Investigated by disassembling `ARC_FI_DetectFace`'s own implementation (not
just tracing calls into it, but reading what it writes into the caller's
`ArcDetectResult*`), to see whether gaze, eye state or any per-face landmark
data is available to read.

Findings, in order of confidence:

* **The struct layout is more specific than previously documented.** The 64
  reserved bytes before `face_count` (offset 64, confirmed again here) are
  written as **up to four 16-byte per-face records** (`face_count` itself caps
  how many are valid), not an opaque `int64_t[8]`; `core/ArcSdk.h`'s comment
  undersold what is known here and should say so.
* **What those 16 bytes hold is not established.** They are copied verbatim
  from an internal per-face table elsewhere in the SDK's own state (not
  computed in `DetectFace` itself), which would need tracing several more,
  deeper internal functions to identify; a face detector's per-face record is
  conventionally a bounding box, but that is a guess, not a finding.
* **No gaze or eye-state computation was found.** The function does compute
  several unnamed floating-point threshold checks (pose angle and
  brightness/quality gates, by the shape of the comparisons), but they map onto
  the already-known generic statuses (`0x7008`/`0x700a`/`0x700f`, see the table
  above), not a separate signal this HAL could read out.

Pushed one step further: searched every function `ARC_FI_DetectFace` reaches
by a direct call (247 of them) for a write to the specific offset the 16-byte
per-face record is copied from (`ctx+260`, `+276`, `+292`, `+308`); none of
them writes there. That table is filled through one of the ~140 indirect
(register-based) calls in `DetectFace`'s reachable code, which static
analysis alone cannot resolve, so this is the honest end of what reading the
binary can establish without executing it.

Conclusion: there is no field in `ArcDetectResult` we can point to with
confidence as eye or gaze state. Implementing `REQUIRE_ATTENTION` against a
guessed field would mean shipping a security-adjacent check backed by a
guess about an undocumented vendor struct, which is worse than not having it:
a wrong guess could silently pass exactly the inputs the feature exists to
catch. Until the per-face record's contents are established with real
evidence, the correct, honest behaviour is the one already implemented:
report the feature as unsupported and change nothing else.

`face-arcfi-tool dumpdetect` (debug builds; see its usage comment in
`tools/arcfi_tool.cpp`) hex-dumps the raw 72 bytes of `ArcDetectResult` for
real frames, through a diagnostic-only `ArcEngine::debugDetectRaw()` that
Session/the HAL never calls. Comparing dumps of the same person, same pose
and lighting, with eyes open versus closed is the one way left to settle this
with evidence instead of more guessing about an undocumented struct; a single
diff proves nothing (pose and lighting move the same bytes for unrelated
reasons), so only a difference that repeats across several such pairs, and
does not appear between two "eyes open" pairs, is worth treating as a real
candidate.


## Camera backend

`ProviderFrameSource.cpp` talks to the camera provider HAL like cameraserver
does: `ICameraProvider -> ICameraDevice -> ICameraDeviceSession`. camera2ndk is not
used: it goes through cameraserver, and `system/sepolicy/private/cameraserver.te` has
`binder_call()` into `binderservicedomain`, `appdomain` and HAL clients but not into a
vendor domain like this one, so its callbacks could not reach the HAL. The provider is
the interface vendor policy covers (`hal_camera.te` lets it call its clients).

* Provider: the first declared non-external `ICameraProvider` instance
  (`vendor_qti/0` on rtwo); `vendor.face.motorola.camera_provider` overrides it.
* Camera: the first device with `LENS_FACING_FRONT` that lists 640x480
  YUV_420_888, preferring id `1` (`vendor.face.motorola.camera_id`), the way the
  vendor app picked by facing rather than by fixed id. All candidates are logged.
* One 640x480 YUV_420_888 output stream, 2-4 `AHardwareBuffer`s (CPU read), the
  `PREVIEW` template, repeated requests; each result is converted with
  `yuv420ToNv21()` (real plane/pixel strides from `AHardwareBuffer_lockPlanes`)
  and handed to the engine unrotated.
* Vendor tag `com.lenovo.moto.clientapp.is_mot_faceunlock` (byte 1; `0x811a0003` on
  rtwo, resolved by name through `getVendorTags()`) is set as a **session parameter**
  and on the request settings, because it is listed in both `availableSessionKeys`
  and `availableRequestKeys`. It is used only when the HAL lists it: a tag id belongs
  to one camera HAL build, so an id from another device is never written; a HAL
  without the tag is simply used without it.
* `ICameraProvider::setCallback()` is never called: the contract reserves it for
  cameraserver, and calling it would take over cameraserver's status callback.
* Result metadata sent through the FMQ is drained and discarded.

### Camera contract points (from the AIDL sources) and what the first device run showed

* A buffer is sent with **both** `bufferId` and its handle the first time; afterwards
  with **only** `bufferId` and an **empty** handle. `ProviderFrameSource` does this.
* An empty `settings` means "same as the previous request" and may not be the first
  request after `configureStreams`. Only the first request carries settings here.
* **Who owns the buffers** is decided by `ANDROID_INFO_SUPPORTED_BUFFER_MANAGEMENT_VERSION`
  in the static metadata (the rule the AIDL VTS applies): value 0 (`AIDL_DEVICE`)
  means **every output stream is HAL managed and `HalStream.enableHalBufferManager`
  is ignored**; 1 (`SESSION_CONFIGURABLE`) means per stream via that flag; absent
  means the client supplies buffers. rtwo's front camera reports **0**.
  * HAL managed: requests carry `{streamId, bufferId 0, empty handle}`; the HAL pulls
    buffers with `ICameraDeviceCallback::requestStreamBuffers` (answer `OK` /
    `FAILED_PARTIAL` with `buffers`, or per-stream `error`), a result returns the
    buffer with its `bufferId`, and `returnStreamBuffers` hands back unused ones.
    A buffer's handle is sent only the first time its id is given out.
  * Client managed: buffers travel with the request; the result is matched by
    **frame number + stream id** (its `bufferId` may be 0).
  The first device runs answered `requestStreamBuffers` with `FAILED_UNKNOWN`
  because the code only looked at `enableHalBufferManager`; CamX logged
  `requestStreamBuffers: expect 1 buffer requests returned, only got 0` and
  `GetStreamBuffer() Can't get buffer for stream ...: (0, 0, 0)`.
* `ICameraDevice::constructDefaultRequestSettings` exists only in newer device
  versions; this HAL answers it with `UNKNOWN_TRANSACTION`. The template is taken
  from `ICameraDeviceSession`, before `configureStreams`, and the session
  parameters are derived from it (so they keep the HAL's metadata vendor id).
* `ErrorCode`: `ERROR_DEVICE=1`, `ERROR_REQUEST=2`, `ERROR_RESULT=3`,
  `ERROR_BUFFER=4`. rtwo first answered every request with RESULT (stream -1) and
  BUFFER (stream 0) errors: the HAL could not produce metadata or fill the buffer.
  That does not say why; that needs the CamX log.

Bring-up switches (no rebuild), read at the start of each operation. **They are honoured only
on builds with `ro.debuggable=1`** (`DebugProperties.h`); on a user build the defaults always
apply, so no property can change how the camera or the matcher is driven, and none of them
needs a property context:
```
setprop vendor.face.motorola.camera_vendor_tag 0     # no is_mot_faceunlock anywhere
setprop vendor.face.motorola.camera_hal_bufmgr 0     # force client-managed (1 = HAL-managed)
setprop vendor.face.motorola.camera_width 1280       # and ..._height 720
setprop vendor.face.motorola.camera_id 1
```
Logs worth reading with the HAL's: `HalStream: ... producerUsage= consumerUsage=
overrideFormat= overrideDataSpace=`, `PREVIEW template: N bytes`, `Session
parameters: N bytes`, `First frame delivered`. What to collect on a failure:
```
adb logcat -b all -d | grep -iE "face-motorola-camera|camx|chi|camera.provider|gralloc"
adb shell dmesg | grep -iE "cam|smmu|iommu|dma|ion"
adb shell dumpsys media.camera      # run while Aperture holds the front camera, to
                                    # compare its stream usage/dataspace with ours
```

Buffer allocation uses `AHardwareBuffer_allocate` (the same gralloc allocator the
AIDL VTS reaches through `GraphicBufferAllocator`), with usage = producer | consumer
| CPU_READ_OFTEN. `android_convertGralloc1To0Usage` is not applied and
`HalStream.additionalOptions` (gralloc extras) cannot be passed; the second is logged
as a warning when a HAL sets any. If a HAL rejects the buffers, that is the next thing
to change; frames would then be read with `GraphicBufferMapper::lockYCbCr`
(`android_ycbcr` maps straight onto `YuvPlane`).

Known risks, to be settled with logs:
* No arbitration with cameraserver or app-ops: if an app owns the front camera,
  `open()` fails and enroll/authenticate report no frames; there is also no
  camera-privacy indicator for this path.
* The HAL may refuse the stream (usage bits, format override, buffer manager);
  each case is logged and fails closed.
* SELinux: see the "SELinux" section.

`DirectoryFrameSource` (debug builds, `setprop vendor.face.motorola.frame_source
dir`) replays `.nv21` files from `/data/vendor/face_motorola_test/frames`, so the
enroll/unlock UI and lockout can be exercised without the camera. The HAL domain has no
rule for that directory (a debug-only path does not belong in the shipped policy), so with
SELinux enforcing use `setenforce 0` or a local rule while testing with it.

## Enrollment preview

Lineage's Settings (`config_face_enroll_hal_owns_camera = true`) creates a
SurfaceView pinned to `face_preview_width x face_preview_height` (default 1080x1080)
and passes its Surface to the HAL. Since AIDL V5 it arrives as
`FaceEnrollOptions.surfacePreview` (an `ANativeWindow`; `nativeHandlePreview` is
deprecated and not used). A device with one front camera must report
`SensorProps.halControlsPreview = true` (AIDL doc), so the HAL draws it:

* `Session::enrollWithOptions` takes the window, `PreviewRenderer` (own thread)
  draws copies of the camera frames into it: `ANativeWindow_lock` / copy /
  `unlockAndPost`, RGBA_8888 (RGBX_8888 and RGB_565 also handled), newest frame
  only, about 30 fps at most. The camera and ArcSoft paths are untouched: the
  renderer gets a copy and can only drop frames, never delay them.
* The picture is the frame rotated by SENSOR_ORIENTATION (270 on rtwo), mirrored
  (selfie style), scaled to cover a square and centre-cropped. The mapping is unit
  tested against hand-derived coordinates (`core/Preview.cpp`).
* The preview stops before the terminal enrollment callback, because the framework
  releases the surface right after it. A surface that cannot be locked makes the
  renderer give up after about two seconds; the enrollment itself is never affected.
* Size: the renderer asks for a 480x480 buffer (`vendor.face.motorola.preview_size`,
  0 keeps the surface's own size) and the compositor scales it. Overlaying
  `face_preview_width/height` to 480 in the device tree makes the two agree.
* Not handled: a device rotated away from its natural orientation during enrollment.

## SELinux

The policy is in `hardware/motorola/sepolicy/qti/`, not here, because the domain is shared by
every device using that directory:

* `vendor-face-arcsoft/hal_face_motorola_arcsoft.te`: the `hal_face_motorola_arcsoft` domain,
  `hal_server_domain(..., hal_face)` and the camera, allocator, GPU and SurfaceFlinger rules.
  It is self-contained, so `SEPolicy.mk` adds the directory unconditionally and there is no
  make variable to set and no Soong switch to keep in sync with it.

Evidence for every rule (rtwo, enforcing run, then a permissive run to see all denials):

| Observation | Rule |
|---|---|
| camera provider and allocator worked with no denial | `typeattribute ... hal_camera_client` and `hal_graphics_allocator_client` |
| preview black: `denied { read }` then `{ open }`, `{ write }`, `{ map }` on `kgsl-3d0` (`gpu_device`), then `validateBufferSize failed`, `registerBuffer failed`, `ANativeWindow_lock failed: 3` | `allow ... gpu_device:chr_file { getattr open read write ioctl map }` |
| `denied { use } path="anon_inode:sync_file" tcontext=surfaceflinger` | `allow ... surfaceflinger:fd use` |

Those are the only denials for the domain in the permissive run, which covered enrollment with
the preview, several unlocks and a removal; no `audit_lost` / `rate limit exceeded` line falls
inside it, and nothing denies anyone else access to this domain.

* The GPU node is needed because Qualcomm's gralloc client code (`libadreno_utils`, `libgsl`, both
  mapped into this process) validates an imported RGBA buffer by opening and mapping it. Anything
  that produces RGB buffers for another process ends there (`rs` and `gpu_sphal_domain` have the
  same access in system/sepolicy). It is the GPU driver's ioctl surface, so it is an explicit
  set and not `rw_file_perms`. `getattr` and `ioctl` were granted during the run that revealed
  `write` and `map`, so they were never shown to be unneeded; the node is driven through ioctl.
* The sync fence rule is the one stock `hal_camera` has, for the same reason: this process is the
  producer of the consumer's BufferQueue.
* `hal_client_domain(hal_face_motorola, hal_camera)` must not be used: in the recovery policy
  (`target_full_treble` not `true`) it also does `typeattribute $1 hal_camera`, which violates
  `neverallow { halserverdomain -hal_camera_server } camera_device:chr_file *`.
* The earlier `setattr` denial on the data directory was a `chmod()` in this code, not a
  missing rule; the stock `hal_face` policy gives `rw_dir_perms`, which has no `setattr`.
* No neverallow in system/sepolicy covers this domain for these rules (the `gpu_device`
  neverallows name specific app and zygote domains).

To check for new denials after a change, put `permissive hal_face_motorola_arcsoft;` in the
ArcSoft file temporarily (never commit it), exercise enroll/unlock/remove/reboot, and collect
`adb logcat -b all -d | grep "avc: .*hal_face_motorola_arcsoft"` plus the same from `dmesg`.

A rename like `hal_face_motorola` -> `hal_face_motorola_arcsoft`, or of the service binary
(`android.hardware.biometrics.face-service.arcsoft.motorola` here), only works end to end if
every one of these three agrees: the domain name in the `.te` file, the `file_contexts` (or
equivalent) entry that maps the *exact* installed binary path to that domain's `_exec` type, and
the service name in the `.rc` file. The first and third are in this directory; the second
typically lives in the device tree and is not part of this series, so it has to be checked and,
if it still names the old binary path, updated by hand — a mismatch here does not fail the build,
it just makes the binary run in the wrong (and much less permissive) domain, which looks exactly
like the camera/GPU/preview failures this section is about.

## Bring-up on a device

1. Engine only, no camera, no framework:
   ```
   python3 tools/jpg_to_nv21.py photo.jpg frames --augment 24
   adb root
   adb push frames /data/vendor/face_motorola_test/frames
   adb shell face-arcfi-tool enroll /data/vendor/face_motorola_test/frames 640 480
   adb shell face-arcfi-tool auth   /data/vendor/face_motorola_test/frames 640 480
   adb shell face-arcfi-tool auth   /path/to/another_person 640 480
   ```
   Every SDK status is printed in decimal and hex. Send that output: it is how
   the unnamed 0x70xx codes, the meaning of the offset-20 flag, and whether
   `Recognize` rejects spoofs are going to be settled.
2. Through the framework: `adb shell setprop ctl.start vendor.face-hal-motorola-arcsoft`
   (needs the VINTF fragment and SELinux; send `adb logcat -b all | grep -E
   "avc: +denied|face"`).

## Tests (host, no Android tree)

```
cd tests
make test             # core: SDK call order/ABI shape, enrollment, store, NV21, policy
make harness          # real Session/Operation against fake V5-shaped AIDL headers
make harness_tsan     # same under ThreadSanitizer
```
The harness needs stub AIDL headers (`tests/fake_aidl`); they only
mirror the signatures used and are not part of the tree. They check this code's
logic and threading, **not** AOSP integration or the real SDK.

## Known unknowns

* the exact cause of `0x700c`/`0x700e`/`0x700f`/`0x7012` and of the Detect-side
  `0x700a`/`0x7013`; whether `0x700d` from Extract means "need more" or "accepted"
* whether `Recognize` enforces liveness beyond what ReplayGuard adds independently of
  the SDK; the real match threshold
* the exact feature size/count the SDK returns (buffers in the vendor app were
  10 000 / 40 000 bytes)
* what the 16-byte per-face record in `ArcDetectResult` holds (see the AOSP/
  liveness section above); whether a genuine ArcSoft liveness or attention
  component with its own exported API exists for this device at all
* the camera path on a real device (see above); sepolicy for the HAL domain and
  `/data/vendor_de/*/facedata`
* the exact legacy lockout thresholds (the vendor decode was ambiguous; 5/30 s is
  the AOSP convention)
