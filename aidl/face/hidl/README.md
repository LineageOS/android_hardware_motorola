# Motorola AIDL face HAL (HIDL engine front-end)

> The ArcSoft implementation (`../README.md`) replaces this one on devices that ship
> ArcSoft's FaceID SDK; a device opts in with `MOTOROLA_FACE.HAS_ARCSOFT_FACE_UNLOCK`.
> This document describes the HIDL front-end, which stays the default.

`android.hardware.biometrics.face-service.motorola` is an AIDL V4
`android.hardware.biometrics.face.IFace` implementation for Motorola devices.

It is an AIDL front-end for the vendor's own face engine. On the devices this
package targets, that engine is a HIDL 1.0
`android.hardware.biometrics.face@1.0` service which owns the trusted-app
templates, the authenticator id and the lockout counter. The AIDL service
forwards the session lifecycle to it, so the enrollment data the vendor stored
before an upgrade keeps working and no algorithm has to be reimplemented.

## Why this is needed

LineageOS 24.0 only registers a face sensor when one of these is true:

* `config_biometric_sensors` contains a face modality (this selects the legacy
  HIDL path), or
* an AIDL `android.hardware.biometrics.face.IFace` instance is declared in the
  VINTF manifest.

The Motorola device overlays in this tree only declare the fingerprint sensor:

```xml
<string-array name="config_biometric_sensors" translatable="false">
    <item>0:2:15</item> <!-- ID0:Fingerprint:Strong -->
</string-array>
```

So on LineageOS these devices currently have no face sensor at all, even though
the vendor face HAL runs and works. Installing this package declares the AIDL
instance and the framework then talks to it, while the vendor HIDL service keeps
running underneath and still owns the templates.

### Why not the legacy HIDL bridge instead

The framework still carries the pre-AIDL path: a face entry in
`config_biometric_sensors` makes `AuthService` load
`HidlToAidlSensorAdapter`, which wraps `android.hardware.biometrics.face@1.0`
in the same AIDL interface, uses the same `/data/vendor_de/<user>/facedata`
store and the same enrollment limits. Registering the vendor engine that way
needed no new code at all: `android.hardware.biometrics.face@1.0` in
`PRODUCT_PACKAGES` plus `<item>1:1:4095</item>` (ID1:Face:Convenience) in each
device's `config_biometric_sensors` overlay.

It was rejected for these reasons:

* The bridge resolves the engine as `IBiometricsFace::getService()` with no
  instance name, so it only ever finds instance `default`. The Motorola shim's
  init script passes no argument and its binary contains no instance string, so
  whether it registers as `default` cannot be established without booting a
  device. This HAL tries `default` and then `faceauth` instead.
* It depends on the deprecated V1.0 bridge, which is scheduled to be removed
  from the framework, so the overlay would have to be undone again.
* The overlay advertises a face sensor unconditionally. On `xpeng`, `hiphi` and
  `rtwo`, which ship no engine, the framework would offer face unlock that can
  never work. This service registers only when the engine answers.
* One AIDL package covers every HIDL-engine device, instead of a per-device
  overlay edit plus a HIDL manifest entry.

None of this makes the bridge wrong; it is simply the shorter-lived option.

## Device families

`device/motorola` has trees for eight devices, and they split into three
groups: the `sm7325` devices that ship the HIDL 1.0 engine this AIDL front-end
drives, `rtwo` and `hiphi`, whose dumps ship the Face3D libraries but no face
engine service, and `vantage`, whose face engine is the AIDL one this package
would collide with. The split is *not* about ArcSoft: ArcSoft is the name of
the stock enrollment app (`MotoFaceUnlockArcSoft`), not the engine.

Devices without a tree there are out of scope, even where their dumps ship a
face engine: whoever ports one cherry-picks the `device/motorola` commits into
their own device and common trees and runs `extract-files` against their own
dumps. The tables and the audit below cover only the devices those trees
build, and `tools/face_readme_audit.py` fails when a tree there has no row.

### HIDL 1.0 face engine family

| Device | Codename | Vendor face service | Engine libraries |
| --- | --- | --- | --- |
| moto edge 20 | berlin | `face@1.0-service.faceauth` | `libFace3D_hlos.so`, `libFace3DTA.so`, `libface3d_dev.so`, from `sm7325-common` |
| moto edge (2021) | berlna | `face@1.0-service.faceauth` | `libFace3D_hlos.so`, `libFace3DTA.so`, `libface3d_dev.so`, from `sm7325-common` |
| moto edge 30 | dubai | `face@1.0-service.faceauth` | `libFace3D_hlos.so`, `libFace3DTA.so`, `libface3d_dev.so`, from `sm7325-common` |
| moto edge 40 pro | rtwo | none shipped in the RETUS/RETCN dumps | `libFace3D_hlos.so`, `libFace3DTA.so`, `libface3d_dev.so`, from `sm8550-common` |
| moto edge 30 pro | hiphi | none in the Android 12/13 dumps | `libFace3D_hlos.so`, `libFace3DTA.so`, `libface3d_dev.so` and the `face3d` model, own copy |
| moto edge 30 fusion | tundra | `face@1.0-service.faceauth` | `libFace3D_hlos.so`, `libFace3DTA.so`, `libface3d_dev.so`, from `sm7325-common` |
| moto g200 5G | xpeng | none in either Android 12 dump | `libFace3D_hlos.so`, `libFace3DTA.so`, `libface3d_dev.so`, from `sm7325-common` |

`libFace3D_hlos.so` is Qualcomm's Face3D engine
(`vendor/qcom/proprietary/biometrics/face3d-noship/.../FaceAuthManager_impl.cpp`
is in its strings). It loads encrypted QCNN models from `/vendor/etc/face3d` and
talks to `libFace3DTA.so` plus the QSEECom trusted app. The Motorola service is
a separate 47 KB HIDL shim that captures through the camera2 NDK and has no
Face3D dependency of its own; this HAL replaces only that shim.

`rtwo`'s blobs contain the Face3D libraries (shipped by `sm8550-common`) but no
face HAL service and no `/vendor/etc/face3d` models. The one face component they
do carry is the ArcSoft FaceID SDK: `device/motorola/rtwo/proprietary-files.txt`
extracts `libarcsoft_faceid.so` out of `MotoFaceUnlockArcSoft.apk`'s `lib/arm64`
into `/vendor/lib64`, where the dump already places `libmpbase.so`, its only
non-system dependency. That is the enrollment app's own pipeline, not a HIDL or
AIDL engine, so nothing in the framework drives it, and this HAL therefore finds
no HIDL service there and does not register a sensor.

### AIDL engine (do not install this HAL)

| Device | Codename | Vendor face service | Engine libraries |
| --- | --- | --- | --- |
| motorola signature | vantage | `face-service.face-isv` (AIDL 4) | `libFaceUnlock.so`, `/vendor/etc/tetras` |

`vantage` ships the Tetras AIDL service and `libFaceUnlock.so`, and no ArcSoft
face blobs: its face engine is Tetras.AI, and the `libarcsoft_*` libraries on
that device are camera post-processing only. Its AIDL `IFace` registers
`android.hardware.biometrics.face.IFace/default`, so installing this package
alongside it would make two services claim the same instance: it must not be
added to that product.

### `sm8475` (taro) family

`sm8475-common` devices set `TARGET_BOARD_PLATFORM := taro`. `hiphi` (moto edge
30 pro) is this repository's 24.0 product on that tree.

Its dump carries the Face3D libraries, the
`/vendor/etc/face3d/qcnn_concat_file_model-0324_2_encrypted` model, the
`vendor.qti.hardware.secureprocessor@1.0` service and
`MotoFaceUnlockArcSoft.apk` with `libarcsoft_faceid.so` inside the APK, but no
`face@1.0-service.faceauth`, no AIDL face service and no VINTF `IFace/default`
declaration. The device tree already extracts the Face3D libraries and the
model; this package would start, find no `IBiometricsFace` and exit
unregistered, leaving a VINTF fragment that advertises an instance which never
appears. It must not be added unless an engine binary and its rc turn up in
`hiphi`'s own dump.

The policy side is already in place:
`device/qcom/sepolicy_vndr/sm8450/qva/vendor/taro/hal_biometricsface.te` defines
`vendor_biometricsface_exec`, and `SEPolicy.mk` therefore adds
`vendor-face-engine` on `taro`. The missing piece is the engine and its init
script, not the label or domain, and since there is no AIDL face service to
conflict with, the failure mode is a dead advertised sensor rather than a
duplicate `IFace/default`.

## Blob requirements

The AIDL HAL is a front-end only. It registers a face sensor when the vendor
HIDL engine answers `IBiometricsFace::getService("default")` or
`getService("faceauth")`, and exits without registering when neither does. The
engine and its init script were missing from every blob list, and the
secureprocessor service it talks to was missing too, so before these entries a
Lineage image built from this tree had the AIDL HAL but no engine underneath it.

### Engine script and service

The engine is a 47 KB HIDL shim started by a stock init script:

```
/vendor/bin/hw/android.hardware.biometrics.face@1.0-service.faceauth
/vendor/etc/init/android.hardware.biometrics.face@1.0-service.faceauth.rc
```

The script needs no change (`class hal`, `user system`, `group camera system`)
and the binary is labelled `vendor_biometricsface_exec` by this repository's
`file_contexts`. That type is QTI's and only exists on the SoCs whose qva policy
defines it, so the label lives in
`hardware/motorola/sepolicy/qti/vendor-face-engine` and `SEPolicy.mk` adds that
directory only there. On `holi`, whose QTI policy has no such type, the sibling
`hardware/motorola/sepolicy/qti/vendor-face-engine-holi` supplies an equivalent
`hal_face_engine` domain instead. No other per-device sepolicy or product rule
is needed. The engine and its script go in the per-device list of every device
whose dump has them (`berlin`, `berlna`, `dubai` and `tundra`), because they
are tied to that device's AIDL package:

```make
# Face
vendor/bin/hw/android.hardware.biometrics.face@1.0-service.faceauth
vendor/etc/init/android.hardware.biometrics.face@1.0-service.faceauth.rc
```

Those entries are unpinned, so they come from each device's own dump (`berlin`
T1RGS33.135-109-9-29, `berlna` T1RMS33.1-110-17-12, `dubai`
U1RDS34.80-40-5-6, `tundra` U1SJS34.2-92-10-9). The binary and its script are
byte-identical on all four. The engine's `DT_NEEDED` lists
`android.hardware.biometrics.face@1.0.so` and the four
`vendor.qti.hardware.secureprocessor.*@1.0` client libraries. The face interface
library is not a blob: it is installed next to the AIDL HAL because the HAL
links it. The engine stays per device even though all four ship the same binary:
`xpeng` inherits the same common list but its dumps ship no engine for the TEE
app the engine would talk to, so a common entry would start a service that
device never had.

The secureprocessor init script and client libraries are common, so they live in
`sm7325-common/proprietary-files.txt` with the rest of the QTI plumbing, sourced
from the reference edge 30 dump the list header names. Its service binary is
*not* common: every device's dump ships a different build of
`vendor.qti.hardware.secureprocessor@1.0`, so each device lists its own copy
(`berlin`, `berlna`, `dubai`, `tundra` and `xpeng`).
`qva/vendor/common/file_contexts` already labels
`vendor.qti.hardware.secureprocessor@1.0` as
`vendor_hal_secureprocessor_qti_exec` on both SoC families, so that service only
needs to be listed.

The remaining `DT_NEEDED` libraries — `libQSEEComAPI.so`,
`libhidlbase`, `libui`, `libion` and the rest — are shipped by the common
device trees. `libcamera2ndk_vendor.so`, which is also in that `DT_NEEDED`
list, is the exception: no blob list in this tree provides it except
`hiphi`'s HIDL prebuilt. On `berlin`, `berlna`, `dubai` and `tundra` it
arrives through the install closure of prebuilts that list it in
`shared_libs` (`libface3d_dev` in `sm7325-common`, and the extracted engine),
which resolves to this tree's AIDL build in `frameworks/av/camera/ndk` - the
same resolution as vantage. The engine therefore starts, and it is its
capture that fails, for the binder-domain reason under "Camera access of the
vendor engine".

`ro.face.moto_unlock_service`, set by `MotoFaceUnlockArcSoft`'s own
`/product/etc/init` file, is not read by the engine and is not needed.

### Face3D libraries and models

The engine does not link the Face3D libraries and does not read
`/vendor/etc/face3d`; its `DT_NEEDED` list is HIDL base, the face 1.0 interface,
the secureprocessor clients and the camera2 NDK. `libFace3D_hlos.so` is what
reads `/vendor/etc/face3d/qcnn_concat_file_model-0324_2_encrypted` and
`..._QCNN_64_eye_liveness_i8_encrypted`, and it belongs to the stock camera/face
pipeline. Every sm7325 device ships the same three libraries, so `berlin`,
`berlna`, `dubai`, `tundra` and `xpeng` take them from `sm7325-common`; `rtwo`
ships the same files and takes them from `sm8550-common`; `hiphi` keeps its own
copy, which is a different build. Neither this HAL nor their camera HAL links
them. Missing models do not stop the engine from registering.

The shim is not Face3D: its `DT_NEEDED` list has no Face3D entry. Describing
that engine as a "Qualcomm Face3D HIDL shim", as this repository's sepolicy
comment used to, was wrong.

`MotoFaceUnlockArcSoft.apk` does carry ArcSoft's own JNI libraries
(`lib/arm64/libarcsoft_faceid.so`, `libarcsoft-lib.so`, `libmpbase.so`), but
they are the enrollment app's pipeline, not the framework biometric engine, and
LineageOS does not use that app.

### What the dumps actually contain

| Device | Engine + rc | `/vendor/etc/face3d` | secureprocessor |
| --- | --- | --- | --- |
| berlin | yes | no | yes |
| berlna | yes | no | yes |
| dubai | yes | no | yes |
| tundra | yes | no | yes |
| hiphi | no | `qcnn_concat_file_model-0324_2_encrypted` | yes |
| rtwo | no | no | no |
| xpeng | no | no | yes |

`hiphi`, `rtwo` and `xpeng` have neither the HIDL engine binary nor its init
script, so none of those products installs this package: with no
`IBiometricsFace` to talk to, the service would exit immediately and its VINTF
fragment would advertise an instance that never appears. Face unlock on them
needs a dump that ships the engine (or a verified copy of the engine and its
script from a matching Motorola build) before the package can be added. `rtwo`
additionally has no `/vendor/etc/face3d` directory, so even a native Face3D
backend would have no models to load.

## Integration

Add the package to the product that has the HIDL face service:

```make
PRODUCT_PACKAGES += \
    android.hardware.biometrics.face-service.motorola
```

The VINTF fragment is installed by the package; the device no longer needs a
HIDL face entry in its manifest. The vendor service is still started by its own
`/vendor/etc/init` script, and the HAL finds it through `hwservicemanager`.

The AIDL service's sepolicy domain and executable label live in
`hardware/motorola/sepolicy/qti/vendor`, so no per-device sepolicy is needed for
it. The vendor engine's label is separate: `vendor-face-engine` on platforms
whose QTI policy defines `vendor_biometricsface_exec`, and
`vendor-face-engine-holi` with the equivalent `hal_face_engine` domain on
`holi`, where it does not.

The framework already runs face in AIDL mode on these devices because
`config_biometric_sensors` has no face entry, so no overlay change is required.

### Camera access of the vendor engine

The vendor engine captures through the camera2 NDK. `camera2ndk_vendor` looks up
`android.frameworks.cameraservice.service.ICameraService/default`, which belongs
to `cameraserver` and not to the camera provider: a vendor binary resolves
`AServiceManager_*` through `/dev/vndbinder`, so it never sees that instance,
and `cameraserver`'s policy has no `binder_call()` into any vendor domain, so
its `ICameraDeviceCallback` transactions could not come back into this domain
either. A vendor process can instead read frames straight from the provider
(`android.hardware.camera.provider.ICameraProvider` / `ICameraDevice`), which
vendor policy covers - the provider instance is `hal_camera_service` and
`hal_camera.te` already grants the provider-to-client direction - but that means
owning the buffer allocation, stream configuration and capture result plumbing.

This HAL fronts that engine and inherits the limit: for vantage,
`libcamera2ndk_vendor` is this tree's AIDL build in `frameworks/av/camera/ndk`,
and because the engine prebuilt lists it in `shared_libs` the Make install
closure puts it in the vendor image along with the prebuilt, so the HAL starts
and registers - it is capture that fails.

## Limitations

* `detectInteraction` is not supported by the vendor engine and is reported as
  such in `SensorProps`.
* The preview is rendered by the framework (`halControlsPreview = false`), as it
  is for the stock HIDL HAL.
* `invalidateAuthenticatorId` cannot rotate the id in the vendor trusted app
  (HIDL 1.0 has no such call; the framework's own HIDL face adapter reports it
  as unsupported). It returns the engine's current id so the value the framework
  caches keeps matching the id the engine puts into authentication tokens.
* A native backend (driving `libFace3D_hlos.so` or `libFaceUnlock.so` directly)
  is not implemented. It would be needed for devices that ship the engine but no
  service, such as the `rtwo` dumps above, and would require the proprietary
  Face3D command-ticket and SCVE image ABI. On `rtwo` it would still have no
  models to load: the dumps ship no `/vendor/etc/face3d`.

## Layout

```
Face.cpp, Face.h    IFace: sensor props and session creation
Session.cpp, .h     ISession: AIDL lifecycle, lockout and enrollment callbacks
HidlFace.cpp, .h    client for the vendor HIDL 1.0 face service
Mapping.h           HIDL/AIDL enum mapping and hw_auth_token serialization
service.cpp         service entry point
android.hardware.biometrics.face-service.motorola.{rc,xml}
                    init script and VINTF fragment
```

This directory is `hidl/` under `aidl/face`; the sources are compiled by the
`android.hardware.biometrics.face-service.motorola` module in `../Android.bp`.
The AIDL plumbing follows the shape of the OnePlus face HAL
(`hardware/oneplus/aidl/face`) so the two can be compared.
