/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "face-motorola-camera"

// Front camera frames straight from the camera HAL, without cameraserver.
//
// camera2ndk is not an option for a vendor HAL: it goes through cameraserver, whose
// sepolicy has binder_call() into binderservicedomain, appdomain and HAL clients, but
// not into a vendor domain like this one, so its callbacks could not reach us. The
// camera provider HAL is the interface vendor policy covers (hal_camera.te lets the
// provider call its clients), so this talks to it the way cameraserver itself does:
//
//   ICameraProvider -> ICameraDevice -> ICameraDeviceSession
//
// Deliberate differences from cameraserver:
//  * ICameraProvider::setCallback() is NEVER called. The contract gives it to
//    cameraserver; calling it would steal cameraserver's status callback.
//  * No arbitration with cameraserver or app-ops. If an app holds the front
//    camera, open() fails (CAMERA_IN_USE) and no frames are produced.
//  * Frames are fed unrotated, like the vendor app did.
//
// Not yet run on a device: expect to iterate on this file with real logs.

#include "FrameSource.h"

#include "DebugProperties.h"

#include "core/BufferPool.h"

#include <android-base/logging.h>
#include <android-base/properties.h>

#include <aidl/android/hardware/camera/common/CameraMetadataType.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceCallback.h>
#include <aidl/android/hardware/camera/device/ICameraDevice.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/StreamBufferRequestError.h>
#include <aidl/android/hardware/camera/device/StreamBuffersVal.h>
#include <aidl/android/hardware/camera/provider/ICameraProvider.h>
#include <aidl/android/hardware/common/fmq/SynchronizedReadWrite.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <android/binder_manager.h>
#include <android/hardware_buffer.h>
#include <fmq/AidlMessageQueue.h>
#include <poll.h>
#include <system/camera_metadata.h>
#include <system/camera_vendor_tags.h>
#include <vndk/hardware_buffer.h>  // AHardwareBuffer_getNativeHandle (VNDK-only)

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

namespace aidl::android::hardware::biometrics::face {

namespace {

namespace cam = aidl::android::hardware::camera;
using aidl::android::hardware::common::NativeHandle;
using aidl::android::hardware::common::fmq::MQDescriptor;
using aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using aidl::android::hardware::graphics::common::BufferUsage;
using aidl::android::hardware::graphics::common::Dataspace;
using aidl::android::hardware::graphics::common::PixelFormat;
using cam::common::CameraMetadataType;
using cam::device::BnCameraDeviceCallback;
using cam::device::BufferRequest;
using cam::device::BufferRequestStatus;
using cam::device::BufferStatus;
using cam::device::CameraMetadata;
using cam::device::CaptureRequest;
using cam::device::CaptureResult;
using cam::device::ErrorCode;
using cam::device::HalStream;
using cam::device::ICameraDevice;
using cam::device::ICameraDeviceSession;
using cam::device::NotifyMsg;
using cam::device::RequestTemplate;
using cam::device::Stream;
using cam::device::StreamBuffer;
using cam::device::StreamBufferRequestError;
using cam::device::StreamBufferRet;
using cam::device::StreamBuffersVal;
using cam::device::StreamConfiguration;
using cam::device::StreamConfigurationMode;
using cam::device::StreamRotation;
using cam::device::StreamType;
using cam::provider::ICameraProvider;
using ResultMQ = ::android::AidlMessageQueue<int8_t, SynchronizedReadWrite>;

// What the vendor app asked for; camera1-characteristics.bin lists 640x480
// YUV_420_888 as a supported output (16.6 ms min frame duration, no stall).
constexpr int kDefaultWidth = 640;
constexpr int kDefaultHeight = 480;
constexpr int kMaxConsecutiveErrors = 30;
constexpr int kMinBuffers = 2;
constexpr int kMaxBuffers = 4;            // framework-managed: buffers sent with requests
constexpr int kMaxBuffersHalManaged = 8;  // HAL-managed: pool the HAL draws from
constexpr int kHalManagedInflight = 4;    // requests kept in flight when the HAL owns buffers
// ANDROID_INFO_SUPPORTED_BUFFER_MANAGEMENT_VERSION values (byte).
constexpr int kBufMgmtAidlDevice = 0;           // every output stream is HAL managed
constexpr int kBufMgmtSessionConfigurable = 1;  // per stream, HalStream.enableHalBufferManager
constexpr int kStreamId = 0;
constexpr int kFenceTimeoutMs = 1000;
constexpr int kInflightDrainMs = 1000;
constexpr int kMaxSubmitFailures = 10;
constexpr int kYuv420888 = 0x23;
// camera_metadata_t is opaque, and the libcamera_metadata calls return 0 on
// success. Anything smaller than the oldest header cannot be a valid buffer.
constexpr int kMetadataOk = 0;
constexpr size_t kMinMetadataBytes = 40;

// The vendor tag the Motorola camera app sets so the HAL selects its face unlock
// pipeline (0x811a0003 on rtwo). Its id is resolved by name from the HAL and used only when
// the HAL lists it: a tag id is specific to a camera HAL build, so an id taken from another
// device must never be written to this one.
constexpr char kFaceTagSection[] = "com.lenovo.moto.clientapp";
constexpr char kFaceTagName[] = "is_mot_faceunlock";

// --- vendor tag ops (process global; required to write vendor tags) --------------

struct VendorTagState {
    uint32_t tag = 0;
    int type = TYPE_BYTE;
    std::string section = kFaceTagSection;
    std::string name = kFaceTagName;
};
VendorTagState gVendorTag;

int vtCount(const vendor_tag_ops_t*) {
    return 1;
}
void vtAll(const vendor_tag_ops_t*, uint32_t* out) {
    out[0] = gVendorTag.tag;
}
const char* vtSection(const vendor_tag_ops_t*, uint32_t tag) {
    return tag == gVendorTag.tag ? gVendorTag.section.c_str() : nullptr;
}
const char* vtName(const vendor_tag_ops_t*, uint32_t tag) {
    return tag == gVendorTag.tag ? gVendorTag.name.c_str() : nullptr;
}
int vtType(const vendor_tag_ops_t*, uint32_t tag) {
    return tag == gVendorTag.tag ? gVendorTag.type : -1;
}
vendor_tag_ops_t gVendorOps = {vtCount, vtAll, vtSection, vtName, vtType, {}};

// --- metadata helpers ----------------------------------------------------------

// camera_metadata_t needs alignment; an int8_t vector from the AIDL layer does
// not promise it, so every read goes through an aligned copy.
struct AlignedMetadata {
    std::vector<uint64_t> storage;
    const camera_metadata_t* get() const {
        return reinterpret_cast<const camera_metadata_t*>(storage.data());
    }
};

bool alignMetadata(const CameraMetadata& md, AlignedMetadata* out) {
    const size_t size = md.metadata.size();
    if (size < kMinMetadataBytes) return false;
    out->storage.assign((size + 7) / 8, 0);
    memcpy(out->storage.data(), md.metadata.data(), size);
    return validate_camera_metadata_structure(out->get(), &size) == kMetadataOk;
}

bool supportsStream(const AlignedMetadata& ch, int format, int w, int h) {
    camera_metadata_ro_entry_t e;
    if (find_camera_metadata_ro_entry(ch.get(), ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS,
                                      &e) != 0) {
        return false;
    }
    for (size_t i = 0; i + 3 < e.count; i += 4) {
        // {format, width, height, direction}; direction 0 = output
        if (e.data.i32[i] == format && e.data.i32[i + 1] == w && e.data.i32[i + 2] == h &&
            e.data.i32[i + 3] == ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT) {
            return true;
        }
    }
    return false;
}

// Copies `base` (if any) and sets the byte tag `tag` to 1.
bool withFaceUnlockTag(const CameraMetadata* base, uint32_t tag, CameraMetadata* out) {
    AlignedMetadata src;
    const bool haveBase = base != nullptr && alignMetadata(*base, &src);
    const size_t entries = (haveBase ? get_camera_metadata_entry_count(src.get()) : 0) + 1;
    const size_t data = (haveBase ? get_camera_metadata_data_count(src.get()) : 0) + 16;

    camera_metadata_t* dst = allocate_camera_metadata(entries, data);
    if (dst == nullptr) return false;
    if (haveBase && append_camera_metadata(dst, src.get()) != kMetadataOk) {
        free_camera_metadata(dst);
        return false;
    }

    const uint8_t one = 1;
    camera_metadata_entry_t existing;
    int rc;
    if (find_camera_metadata_entry(dst, tag, &existing) == kMetadataOk) {
        rc = update_camera_metadata_entry(dst, existing.index, &one, 1, nullptr);
    } else {
        rc = add_camera_metadata_entry(dst, tag, &one, 1);
    }
    if (rc != kMetadataOk) {
        LOG(ERROR) << "Cannot set the face unlock vendor tag " << std::hex << tag << ": " << rc;
        free_camera_metadata(dst);
        return false;
    }
    const size_t size = get_camera_metadata_size(dst);
    const int8_t* p = reinterpret_cast<const int8_t*>(dst);
    out->metadata.assign(p, p + size);
    free_camera_metadata(dst);
    return true;
}

// Session parameters carrying only the face unlock tag, derived from the HAL's
// own template so the buffer keeps the vendor id the HAL stamped on it (a buffer
// built from nothing carries CAMERA_METADATA_INVALID_VENDOR_ID, which cameraserver
// never sends for session parameters).
bool sessionParamsFromTemplate(const CameraMetadata& tmpl, uint32_t tag, CameraMetadata* out) {
    AlignedMetadata src;
    if (!alignMetadata(tmpl, &src)) return false;
    camera_metadata_t* dst = clone_camera_metadata(src.get());
    if (dst == nullptr) return false;
    while (get_camera_metadata_entry_count(dst) > 0) {
        if (delete_camera_metadata_entry(dst, 0) != kMetadataOk) {
            free_camera_metadata(dst);
            return false;
        }
    }
    const uint8_t one = 1;
    if (add_camera_metadata_entry(dst, tag, &one, 1) != kMetadataOk) {
        LOG(ERROR) << "Cannot set the face unlock tag in the session parameters";
        free_camera_metadata(dst);
        return false;
    }
    const size_t size = get_camera_metadata_size(dst);
    const int8_t* p = reinterpret_cast<const int8_t*>(dst);
    out->metadata.assign(p, p + size);
    free_camera_metadata(dst);
    return true;
}

const char* errorName(ErrorCode c) {
    switch (c) {
        case ErrorCode::ERROR_DEVICE:
            return "ERROR_DEVICE";
        case ErrorCode::ERROR_REQUEST:
            return "ERROR_REQUEST";
        case ErrorCode::ERROR_RESULT:
            return "ERROR_RESULT";
        case ErrorCode::ERROR_BUFFER:
            return "ERROR_BUFFER";
        default:
            return "ERROR_?";
    }
}

bool waitFence(const NativeHandle& fence) {
    if (fence.fds.empty()) return true;
    const int fd = fence.fds[0].get();
    if (fd < 0) return true;
    pollfd p{fd, POLLIN, 0};
    int rc;
    do {
        rc = poll(&p, 1, kFenceTimeoutMs);
    } while (rc < 0 && errno == EINTR);
    return rc > 0;  // a signalled sync fence is readable
}

struct Collector {
    std::vector<std::string> instances;
};
void collectInstance(const char* instance, void* ctx) {
    static_cast<Collector*>(ctx)->instances.push_back(instance);
}

}  // namespace

class ProviderFrameSource : public FrameSource {
  public:
    ~ProviderFrameSource() override { stop(); }

    bool start(Callback callback) override;
    void stop() override;

  private:
    class DeviceCallback;
    friend class DeviceCallback;

    bool connectProvider();
    bool selectCamera();
    bool resolveVendorTag();
    bool openAndConfigure();
    bool allocateBuffers(const HalStream& halStream);
    void submitLoop();
    void onResult(const CaptureResult& result);
    void giveUp();
    bool isRunning() {
        std::lock_guard lock(mMutex);
        return mRunning;
    }
    void deliver(int slot, const NativeHandle& fence);
    void releaseSlot(int slot);
    void completeFrame(int32_t frame);
    BufferRequestStatus handleBufferRequests(const std::vector<BufferRequest>& reqs,
                                             std::vector<StreamBufferRet>* rets);
    void handleReturnedBuffers(const std::vector<StreamBuffer>& buffers);

    Callback mConsumer;
    std::shared_ptr<ICameraProvider> mProvider;
    std::shared_ptr<ICameraDevice> mDevice;
    std::shared_ptr<ICameraDeviceSession> mSession;
    std::shared_ptr<DeviceCallback> mDeviceCallback;
    std::unique_ptr<ResultMQ> mResultQueue;
    CameraMetadata mSettings;

    int mWidth = kDefaultWidth;
    int mHeight = kDefaultHeight;
    bool mUseVendorTag = true;
    int mBufMgmtVersion = -1;        // static metadata value, -1 when absent
    bool mHalBufferManager = false;  // the HAL pulls buffers through requestStreamBuffers
    int mMaxBuffers = 0;             // HalStream.maxBuffers
    int mSensorOrientation = 0;      // degrees clockwise, from the characteristics
    std::atomic<int> mConsecutiveErrors{0};
    std::atomic<bool> mGaveUp{false};
    std::atomic<int64_t> mDelivered{0};
    std::map<int32_t, int> mFrameSlots;  // frame number -> slot; guarded by mMutex

    std::mutex mMutex;
    std::condition_variable mCv;
    std::vector<AHardwareBuffer*> mBuffers;  // by slot; immutable while running
    motoface::BufferPool mPool;              // guarded by mMutex
    int mInflight = 0;
    bool mRunning = false;
    bool mStarted = false;
    bool mSettingsSent = false;
    int32_t mFrameNumber = 0;
    std::thread mSubmitter;
};

class ProviderFrameSource::DeviceCallback : public BnCameraDeviceCallback {
  public:
    explicit DeviceCallback(ProviderFrameSource* owner) : mOwner(owner) {}

    // Waits for any callback in flight, so the owner may be destroyed afterwards.
    void detach() {
        std::unique_lock lock(mMutex);
        mOwner = nullptr;
    }

    ndk::ScopedAStatus notify(const std::vector<NotifyMsg>& msgs) override {
        std::shared_lock lock(mMutex);
        for (const NotifyMsg& m : msgs) {
            if (m.getTag() == NotifyMsg::Tag::error) {
                const auto& e = m.get<NotifyMsg::Tag::error>();
                // flush() at the end of an operation makes the HAL fail whatever is
                // still in flight; that is expected and not an error.
                const bool stopping = mOwner != nullptr && !mOwner->isRunning();
                if (stopping) {
                    LOG(INFO) << "Camera " << errorName(e.errorCode) << " frame " << e.frameNumber
                              << " (while stopping)";
                } else {
                    LOG(ERROR) << "Camera " << errorName(e.errorCode) << " ("
                               << static_cast<int>(e.errorCode) << ") frame " << e.frameNumber
                               << " stream " << e.errorStreamId;
                }
                if (e.errorCode == ErrorCode::ERROR_DEVICE && mOwner != nullptr) {
                    mOwner->giveUp();
                }
            }
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus processCaptureResult(const std::vector<CaptureResult>& results) override {
        std::shared_lock lock(mMutex);
        if (mOwner == nullptr) return ndk::ScopedAStatus::ok();
        for (const CaptureResult& r : results) mOwner->onResult(r);
        return ndk::ScopedAStatus::ok();
    }

    // Used when the HAL manages the buffers (see ProviderFrameSource.cpp, "HAL buffer
    // manager"): the HAL asks for buffers synchronously and hands unused ones back.
    ndk::ScopedAStatus requestStreamBuffers(const std::vector<BufferRequest>& reqs,
                                            std::vector<StreamBufferRet>* rets,
                                            BufferRequestStatus* _aidl_return) override {
        std::shared_lock lock(mMutex);
        *_aidl_return = mOwner != nullptr ? mOwner->handleBufferRequests(reqs, rets)
                                          : BufferRequestStatus::FAILED_UNKNOWN;
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus returnStreamBuffers(const std::vector<StreamBuffer>& buffers) override {
        std::shared_lock lock(mMutex);
        if (mOwner != nullptr) mOwner->handleReturnedBuffers(buffers);
        return ndk::ScopedAStatus::ok();
    }

  private:
    // Callbacks hold it shared so they can run concurrently (a result waiting on a
    // fence must not stall a requestStreamBuffers); detach() takes it exclusively.
    std::shared_mutex mMutex;
    ProviderFrameSource* mOwner;
};

bool ProviderFrameSource::connectProvider() {
    std::string name = debugString("vendor.face.motorola.camera_provider", "");
    if (name.empty()) {
        Collector c;
        AServiceManager_forEachDeclaredInstance(ICameraProvider::descriptor, &c, collectInstance);
        for (const std::string& inst : c.instances) {
            // "external/N" serves USB cameras; the built-in camera is the one we want.
            if (inst.rfind("external", 0) == 0) continue;
            const std::string candidate = std::string(ICameraProvider::descriptor) + "/" + inst;
            ndk::SpAIBinder binder(AServiceManager_checkService(candidate.c_str()));
            if (binder.get() == nullptr) continue;
            mProvider = ICameraProvider::fromBinder(binder);
            if (mProvider != nullptr) {
                LOG(INFO) << "Camera provider " << candidate;
                return true;
            }
        }
        LOG(ERROR) << "No camera provider instance is declared and running";
        return false;
    }
    ndk::SpAIBinder binder(AServiceManager_checkService(name.c_str()));
    mProvider = binder.get() != nullptr ? ICameraProvider::fromBinder(binder) : nullptr;
    return mProvider != nullptr;
}

bool ProviderFrameSource::selectCamera() {
    std::vector<std::string> names;
    if (!mProvider->getCameraIdList(&names).isOk() || names.empty()) {
        LOG(ERROR) << "getCameraIdList failed";
        return false;
    }

    // The vendor app picked the first camera whose LENS_FACING is FRONT, not a
    // fixed id; id "1" on rtwo. The property lets a device override the choice.
    const std::string preferred = debugString("vendor.face.motorola.camera_id", "1");
    std::string chosenName;
    std::shared_ptr<ICameraDevice> chosen, firstFront;
    std::string firstFrontName;
    int chosenBufMgmt = -1, firstFrontBufMgmt = -1;
    int chosenOrientation = 0, firstFrontOrientation = 0;
    for (const std::string& name : names) {
        std::shared_ptr<ICameraDevice> dev;
        if (!mProvider->getCameraDeviceInterface(name, &dev).isOk() || dev == nullptr) {
            LOG(WARNING) << "No device interface for " << name;
            continue;
        }
        CameraMetadata ch;
        AlignedMetadata aligned;
        if (!dev->getCameraCharacteristics(&ch).isOk() || !alignMetadata(ch, &aligned)) {
            LOG(WARNING) << "No usable characteristics for " << name;
            continue;
        }
        camera_metadata_ro_entry_t facing;
        if (find_camera_metadata_ro_entry(aligned.get(), ANDROID_LENS_FACING, &facing) != 0 ||
            facing.count < 1) {
            continue;
        }
        const bool front = facing.data.u8[0] == ANDROID_LENS_FACING_FRONT;
        const bool ok640 = supportsStream(aligned, kYuv420888, mWidth, mHeight);
        LOG(INFO) << "Camera " << name << " front=" << front << " yuv640x480=" << ok640;
        if (!front || !ok640) continue;

        // How buffers are owned for this camera. The AIDL contract: AIDL_DEVICE means
        // every output stream is HAL managed (HalStream.enableHalBufferManager is then
        // ignored), SESSION_CONFIGURABLE decides per stream, absent means the client.
        int bufMgmt = -1;
        camera_metadata_ro_entry_t bm;
        if (find_camera_metadata_ro_entry(
                    aligned.get(), ANDROID_INFO_SUPPORTED_BUFFER_MANAGEMENT_VERSION, &bm) == 0 &&
            bm.count == 1) {
            bufMgmt = bm.data.u8[0];
        }
        LOG(INFO) << "Camera " << name << " buffer management version=" << bufMgmt;
        // SENSOR_ORIENTATION: clockwise rotation that makes the frame upright on a
        // device in its natural orientation. Only the preview needs it.
        int orientation = 0;
        camera_metadata_ro_entry_t so;
        if (find_camera_metadata_ro_entry(aligned.get(), ANDROID_SENSOR_ORIENTATION, &so) == 0 &&
            so.count == 1) {
            orientation = so.data.i32[0];
        }
        if (firstFront == nullptr) {
            firstFront = dev;
            firstFrontName = name;
            firstFrontBufMgmt = bufMgmt;
            firstFrontOrientation = orientation;
        }
        if (name.size() > preferred.size() &&
            name.compare(name.size() - preferred.size() - 1, std::string::npos, "/" + preferred) ==
                    0) {
            chosen = dev;
            chosenName = name;
            chosenBufMgmt = bufMgmt;
            chosenOrientation = orientation;
        }
    }
    if (chosen == nullptr) {
        chosen = firstFront;
        chosenName = firstFrontName;
        chosenBufMgmt = firstFrontBufMgmt;
        chosenOrientation = firstFrontOrientation;
    }
    if (chosen == nullptr) {
        LOG(ERROR) << "No front camera offers YUV_420_888 " << mWidth << "x" << mHeight;
        return false;
    }
    LOG(INFO) << "Using camera " << chosenName;
    mDevice = chosen;
    mBufMgmtVersion = chosenBufMgmt;
    mSensorOrientation = chosenOrientation;
    LOG(INFO) << "Sensor orientation " << chosenOrientation;
    return true;
}

// True when the HAL lists the face unlock tag. The tag ops are registered only then, since
// they exist to let the metadata library write that one vendor tag.
bool ProviderFrameSource::resolveVendorTag() {
    std::vector<cam::common::VendorTagSection> sections;
    if (mProvider->getVendorTags(&sections).isOk()) {
        for (const auto& s : sections) {
            for (const auto& t : s.tags) {
                if (s.sectionName == kFaceTagSection && t.tagName == kFaceTagName) {
                    gVendorTag.tag = static_cast<uint32_t>(t.tagId);
                    gVendorTag.type = static_cast<int>(t.tagType);
                    LOG(INFO) << "Vendor tag " << kFaceTagSection << "." << kFaceTagName << " = 0x"
                              << std::hex << gVendorTag.tag;
                    set_camera_metadata_vendor_ops(&gVendorOps);
                    return true;
                }
            }
        }
    }
    LOG(WARNING) << "The camera HAL does not list " << kFaceTagSection << "." << kFaceTagName
                 << "; using the camera without it";
    return false;
}

bool ProviderFrameSource::allocateBuffers(const HalStream& hs) {
    if (static_cast<int>(hs.overrideFormat) != kYuv420888) {
        LOG(ERROR) << "HAL overrides the format to " << static_cast<int>(hs.overrideFormat)
                   << "; only YUV_420_888 is handled";
        return false;
    }
    // Who owns the buffers (see selectCamera). "vendor.face.motorola.camera_hal_bufmgr"
    // = 0/1 forces a mode for experiments.
    if (mBufMgmtVersion == kBufMgmtAidlDevice) {
        mHalBufferManager = true;
    } else if (mBufMgmtVersion == kBufMgmtSessionConfigurable) {
        mHalBufferManager = hs.enableHalBufferManager;
    } else {
        mHalBufferManager = false;
    }
    const int forced = debugInt("vendor.face.motorola.camera_hal_bufmgr", -1);
    if (forced == 0 || forced == 1) mHalBufferManager = forced == 1;
    mMaxBuffers = hs.maxBuffers;
    LOG(INFO) << "Buffer management: version=" << mBufMgmtVersion
              << " halStream.enableHalBufferManager=" << hs.enableHalBufferManager << " => "
              << (mHalBufferManager ? "HAL managed" : "client managed");
    if (hs.additionalOptions.has_value()) {
        for (const auto& opt : *hs.additionalOptions) {
            if (opt.has_value()) {
                LOG(WARNING) << "HalStream additionalOption " << opt->name << "=" << opt->value
                             << " (AHardwareBuffer_allocate cannot pass gralloc extras)";
            }
        }
    }
    LOG(INFO) << "HalStream: id=" << hs.id << " overrideFormat=0x" << std::hex
              << static_cast<int>(hs.overrideFormat) << " overrideDataSpace=0x"
              << static_cast<int>(hs.overrideDataSpace) << " producerUsage=0x"
              << static_cast<uint64_t>(hs.producerUsage) << " consumerUsage=0x"
              << static_cast<uint64_t>(hs.consumerUsage) << std::dec
              << " maxBuffers=" << hs.maxBuffers;
    const int count = std::clamp(hs.maxBuffers, kMinBuffers,
                                 mHalBufferManager ? kMaxBuffersHalManaged : kMaxBuffers);
    const uint64_t usage = static_cast<uint64_t>(hs.producerUsage) |
                           static_cast<uint64_t>(hs.consumerUsage) |
                           AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN;
    LOG(INFO) << "Stream: " << count << " buffers, usage 0x" << std::hex << usage;

    mBuffers.assign(count, nullptr);
    mPool.reset(count);
    for (int i = 0; i < count; i++) {
        AHardwareBuffer_Desc desc{};
        desc.width = mWidth;
        desc.height = mHeight;
        desc.layers = 1;
        desc.format = AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420;
        desc.usage = usage;
        if (AHardwareBuffer_allocate(&desc, &mBuffers[i]) != 0) {
            LOG(ERROR) << "AHardwareBuffer_allocate failed (usage 0x" << std::hex << usage << ")";
            return false;
        }
    }
    return true;
}

bool ProviderFrameSource::openAndConfigure() {
    if (mUseVendorTag) mUseVendorTag = resolveVendorTag();

    mDeviceCallback = ndk::SharedRefBase::make<DeviceCallback>(this);
    auto st = mDevice->open(mDeviceCallback, &mSession);
    if (!st.isOk() || mSession == nullptr) {
        LOG(ERROR) << "open() failed: " << st.getDescription();
        return false;
    }

    // The template comes from the session, not from ICameraDevice: the device level
    // call was added in a newer camera device version and this HAL answers it with
    // UNKNOWN_TRANSACTION. It is taken before configureStreams, as cameraserver does,
    // so the session parameters can be derived from it.
    CameraMetadata tmpl;
    {
        auto ts = mSession->constructDefaultRequestSettings(RequestTemplate::PREVIEW, &tmpl);
        if (!ts.isOk()) {
            LOG(ERROR) << "constructDefaultRequestSettings(PREVIEW) failed: " << ts.getDescription()
                       << " (service-specific=" << ts.getServiceSpecificError() << ")";
            return false;
        }
        LOG(INFO) << "PREVIEW template: " << tmpl.metadata.size() << " bytes";
    }

    CameraMetadata sessionParams;  // stays empty when the tag is switched off
    if (mUseVendorTag && !sessionParamsFromTemplate(tmpl, gVendorTag.tag, &sessionParams)) {
        return false;
    }
    LOG(INFO) << "Session parameters: " << sessionParams.metadata.size() << " bytes";

    Stream s;
    s.id = kStreamId;
    s.streamType = StreamType::OUTPUT;
    s.width = mWidth;
    s.height = mHeight;
    s.format = PixelFormat::YCBCR_420_888;
    s.usage = static_cast<BufferUsage>(AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN);
    s.dataSpace = Dataspace::UNKNOWN;
    s.rotation = StreamRotation::ROTATION_0;
    s.physicalCameraId = "";
    s.bufferSize = 0;
    s.groupId = -1;
    s.sensorPixelModesUsed = {cam::metadata::SensorPixelMode::ANDROID_SENSOR_PIXEL_MODE_DEFAULT};
    s.dynamicRangeProfile = cam::metadata::RequestAvailableDynamicRangeProfilesMap::
            ANDROID_REQUEST_AVAILABLE_DYNAMIC_RANGE_PROFILES_MAP_STANDARD;
    s.useCase = cam::metadata::ScalerAvailableStreamUseCases::
            ANDROID_SCALER_AVAILABLE_STREAM_USE_CASES_DEFAULT;
    s.colorSpace = -1;  // unspecified

    StreamConfiguration cfg;
    cfg.streams = {s};
    cfg.operationMode = StreamConfigurationMode::NORMAL_MODE;
    cfg.sessionParams = sessionParams;
    cfg.streamConfigCounter = 1;
    cfg.multiResolutionInputImage = false;

    std::vector<HalStream> halStreams;
    st = mSession->configureStreams(cfg, &halStreams);
    if (!st.isOk() || halStreams.size() != 1) {
        LOG(ERROR) << "configureStreams failed: " << st.getDescription();
        return false;
    }
    if (!allocateBuffers(halStreams[0])) return false;

    // The HAL may deliver result metadata through a FMQ; it has to be drained.
    MQDescriptor<int8_t, SynchronizedReadWrite> desc;
    if (mSession->getCaptureResultMetadataQueue(&desc).isOk()) {
        auto queue = std::make_unique<ResultMQ>(desc, false /* resetPointers */);
        if (queue->isValid()) mResultQueue = std::move(queue);
    }

    if (!mUseVendorTag) {
        mSettings = tmpl;
        return true;
    }
    return withFaceUnlockTag(&tmpl, gVendorTag.tag, &mSettings);
}

bool ProviderFrameSource::start(Callback callback) {
    if (mStarted) return false;
    mConsumer = std::move(callback);
    // Experiment switches, so a different combination can be tried without a rebuild.
    mWidth = debugInt("vendor.face.motorola.camera_width", kDefaultWidth);
    mHeight = debugInt("vendor.face.motorola.camera_height", kDefaultHeight);
    mUseVendorTag = debugBool("vendor.face.motorola.camera_vendor_tag", true);
    mGaveUp = false;
    mConsecutiveErrors = 0;
    LOG(INFO) << "Camera setup: " << mWidth << "x" << mHeight << " vendor_tag=" << mUseVendorTag;
    if (!connectProvider() || !selectCamera() || !openAndConfigure()) {
        stop();
        return false;
    }
    {
        std::lock_guard lock(mMutex);
        mRunning = true;
        mStarted = true;
    }
    mSubmitter = std::thread([this] { submitLoop(); });
    return true;
}

void ProviderFrameSource::submitLoop() {
    int failures = 0;
    while (true) {
        int slot = -1;  // stays -1 when the HAL owns the buffers
        {
            std::unique_lock lock(mMutex);
            mCv.wait(lock, [this] {
                if (!mRunning || mGaveUp) return true;
                return mHalBufferManager ? mInflight < kHalManagedInflight : mPool.freeCount() > 0;
            });
            if (!mRunning) return;
            if (mGaveUp) {
                LOG(ERROR) << "Camera keeps failing; no more requests are submitted";
                return;
            }
            if (!mHalBufferManager) slot = mPool.acquire();
            mInflight++;
        }

        CaptureRequest req;
        const int32_t frame = mFrameNumber++;
        req.frameNumber = frame;
        {
            // Remember the request: results identify it by frame number (and, when the
            // client owns the buffers, that is also how the slot is found again).
            std::lock_guard lock(mMutex);
            mFrameSlots[frame] = slot;
        }
        req.fmqSettingsSize = 0;
        // Settings are sent once; an empty request reuses the previous settings.
        if (!mSettingsSent) req.settings = mSettings;
        req.inputBuffer = {
                -1, 0, NativeHandle(), BufferStatus::ERROR, NativeHandle(), NativeHandle()};

        StreamBuffer out;
        out.streamId = kStreamId;
        out.status = BufferStatus::OK;
        if (mHalBufferManager) {
            // HAL managed stream: the request carries no buffer (bufferId 0, empty
            // handle); the HAL asks for one through requestStreamBuffers().
            out.bufferId = 0;
        } else {
            out.bufferId = slot + 1;        // 0 means "no buffer"
            if (mPool.needsHandle(slot)) {  // first use of this buffer: id + handle
                out.buffer = ::android::dupToAidl(AHardwareBuffer_getNativeHandle(mBuffers[slot]));
            }
        }
        req.outputBuffers.push_back(std::move(out));

        // CaptureRequest owns file descriptors and cannot be copied, so it must be
        // moved into the vector rather than passed as an initializer list.
        std::vector<CaptureRequest> requests;
        requests.push_back(std::move(req));
        int32_t processed = 0;
        auto st = mSession->processCaptureRequest(requests, {}, &processed);
        if (!st.isOk() || processed != 1) {
            LOG(ERROR) << "processCaptureRequest failed: " << st.getDescription();
            {
                std::lock_guard lock(mMutex);
                mFrameSlots.erase(frame);
                mInflight--;
                if (slot >= 0) mPool.release(slot);
                mCv.notify_all();
            }
            if (++failures >= kMaxSubmitFailures) {
                LOG(ERROR) << "Giving up on the camera";
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }
        failures = 0;
        mSettingsSent = true;
        if (slot >= 0) {
            std::lock_guard lock(mMutex);
            mPool.markHandleSent(slot);
        }
    }
}

void ProviderFrameSource::giveUp() {
    std::lock_guard lock(mMutex);
    mGaveUp = true;
    mCv.notify_all();
}

void ProviderFrameSource::onResult(const CaptureResult& result) {
    if (result.fmqResultSize > 0 && mResultQueue != nullptr) {
        std::vector<int8_t> discard(static_cast<size_t>(result.fmqResultSize));
        mResultQueue->read(discard.data(), discard.size());
    }
    for (const StreamBuffer& sb : result.outputBuffers) {
        if (sb.streamId != kStreamId) continue;

        int slot = -1;
        bool running, pending = false;
        {
            std::lock_guard lock(mMutex);
            running = mRunning;
            auto it = mFrameSlots.find(result.frameNumber);
            if (it != mFrameSlots.end()) {
                pending = true;
                slot = it->second;  // client managed: the slot sent with the request
                mFrameSlots.erase(it);
            }
        }
        if (mHalBufferManager) {
            // HAL managed: the buffer is the one this client handed out through
            // requestStreamBuffers; its bufferId comes back (0 = the HAL never got one).
            slot = mPool.slotOf(sb.bufferId);
        }
        // (Client managed, the bufferId of a result may legitimately be 0: the contract
        // identifies the buffer by frame number + stream id there.)
        if (!pending) {
            LOG(ERROR) << "Result for frame " << result.frameNumber << " has no pending request";
        }

        const bool ok = sb.status == BufferStatus::OK;
        if (ok) {
            mConsecutiveErrors = 0;
        } else if (running) {  // errors while stopping (flush) are expected
            const int n = ++mConsecutiveErrors;
            if (n <= 5 || n % 50 == 0) {
                LOG(ERROR) << "Buffer for frame " << result.frameNumber
                           << " returned with an error (" << n << " in a row)";
            }
            if (n >= kMaxConsecutiveErrors) giveUp();
        }
        if (slot >= 0 && running && ok) deliver(slot, sb.releaseFence);
        if (slot >= 0) releaseSlot(slot);
        if (pending) completeFrame(result.frameNumber);
    }
}

BufferRequestStatus ProviderFrameSource::handleBufferRequests(
        const std::vector<BufferRequest>& reqs, std::vector<StreamBufferRet>* rets) {
    std::lock_guard lock(mMutex);
    if (!mHalBufferManager) return BufferRequestStatus::FAILED_ILLEGAL_ARGUMENTS;
    if (!mRunning) return BufferRequestStatus::FAILED_UNKNOWN;  // stopping
    for (const BufferRequest& r : reqs) {
        if (r.streamId != kStreamId || r.numBuffersRequested <= 0) {
            LOG(ERROR) << "Illegal buffer request: stream " << r.streamId << " x "
                       << r.numBuffersRequested;
            return BufferRequestStatus::FAILED_ILLEGAL_ARGUMENTS;
        }
    }

    rets->resize(reqs.size());
    bool all = true, any = false;
    for (size_t i = 0; i < reqs.size(); i++) {
        const BufferRequest& r = reqs[i];
        StreamBufferRet& ret = (*rets)[i];
        ret.streamId = r.streamId;

        if (static_cast<int64_t>(mPool.outstanding()) + r.numBuffersRequested > mMaxBuffers) {
            ret.val.set<StreamBuffersVal::Tag::error>(
                    StreamBufferRequestError::MAX_BUFFER_EXCEEDED);
            all = false;
            continue;
        }
        if (mPool.freeCount() < static_cast<size_t>(r.numBuffersRequested)) {
            ret.val.set<StreamBuffersVal::Tag::error>(
                    StreamBufferRequestError::NO_BUFFER_AVAILABLE);
            all = false;
            continue;
        }

        std::vector<StreamBuffer> out;
        out.reserve(r.numBuffersRequested);
        for (int k = 0; k < r.numBuffersRequested; k++) {
            const int slot = mPool.acquire();
            StreamBuffer sb;
            sb.streamId = r.streamId;
            sb.bufferId = motoface::BufferPool::idOf(slot);
            sb.status = BufferStatus::OK;
            if (mPool.needsHandle(slot)) {
                // First time this buffer goes to the HAL: id + handle. Afterwards only
                // the id, with an empty handle (the HAL keeps the id -> buffer map).
                sb.buffer = ::android::dupToAidl(AHardwareBuffer_getNativeHandle(mBuffers[slot]));
                mPool.markHandleSent(slot);
            }
            out.push_back(std::move(sb));
        }
        ret.val.set<StreamBuffersVal::Tag::buffers>(std::move(out));
        any = true;
    }
    return all ? BufferRequestStatus::OK
               : (any ? BufferRequestStatus::FAILED_PARTIAL : BufferRequestStatus::FAILED_UNKNOWN);
}

// Buffers the HAL hands back unused (flush, stream teardown).
void ProviderFrameSource::handleReturnedBuffers(const std::vector<StreamBuffer>& buffers) {
    for (const StreamBuffer& sb : buffers) {
        int slot;
        {
            std::lock_guard lock(mMutex);
            slot = mPool.slotOf(sb.bufferId);
        }
        if (slot >= 0) releaseSlot(slot);
    }
}

void ProviderFrameSource::deliver(int slot, const NativeHandle& fence) {
    if (!waitFence(fence)) {
        LOG(WARNING) << "Buffer fence did not signal";
        return;
    }
    AHardwareBuffer* buffer = mBuffers[slot];
    AHardwareBuffer_Planes planes{};
    if (AHardwareBuffer_lockPlanes(buffer, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, -1, nullptr,
                                   &planes) != 0) {
        LOG(ERROR) << "lockPlanes failed";
        return;
    }
    motoface::Nv21Frame frame;
    bool ok = false;
    if (planes.planeCount >= 3) {
        auto make = [&](int i, int rows, int cols) {
            motoface::YuvPlane p;
            p.data = static_cast<const uint8_t*>(planes.planes[i].data);
            p.rowStride = static_cast<int>(planes.planes[i].rowStride);
            p.pixelStride = static_cast<int>(planes.planes[i].pixelStride);
            p.size = static_cast<size_t>(rows - 1) * p.rowStride +
                     static_cast<size_t>(cols - 1) * p.pixelStride + 1;
            return p;
        };
        ok = motoface::yuv420ToNv21(make(0, mHeight, mWidth), make(1, mHeight / 2, mWidth / 2),
                                    make(2, mHeight / 2, mWidth / 2), mWidth, mHeight, &frame);
    } else {
        LOG(ERROR) << "Unexpected plane count " << planes.planeCount;
    }
    AHardwareBuffer_unlock(buffer, nullptr);
    if (!ok) return;
    frame.timestampNs = std::chrono::steady_clock::now().time_since_epoch().count();
    // For the preview only; ArcSoft still gets the raw frame. Only front cameras are
    // selected, and a front preview is mirrored.
    frame.rotationDegrees = mSensorOrientation;
    frame.mirrored = true;
    if (mDelivered++ == 0) {
        LOG(INFO) << "First frame delivered: " << frame.width << "x" << frame.height;
    }
    mConsumer(std::move(frame));
}

void ProviderFrameSource::releaseSlot(int slot) {
    std::lock_guard lock(mMutex);
    if (mPool.release(slot)) mCv.notify_all();  // refuses a slot that is already free
}

// A request is finished once its output buffer came back, whatever its status.
void ProviderFrameSource::completeFrame(int32_t) {
    std::lock_guard lock(mMutex);
    if (mInflight > 0) mInflight--;
    mCv.notify_all();
}

void ProviderFrameSource::stop() {
    {
        std::lock_guard lock(mMutex);
        mRunning = false;
        mCv.notify_all();
    }
    if (mSubmitter.joinable()) mSubmitter.join();

    if (mSession != nullptr) {
        mSession->flush();
        {
            std::unique_lock lock(mMutex);
            mCv.wait_for(lock, std::chrono::milliseconds(kInflightDrainMs),
                         [this] { return mInflight == 0; });
        }
        mSession->close();
    }
    if (mDeviceCallback != nullptr) mDeviceCallback->detach();

    mResultQueue.reset();
    mSession.reset();
    mDevice.reset();
    mProvider.reset();
    mDeviceCallback.reset();
    for (AHardwareBuffer* b : mBuffers) {
        if (b != nullptr) AHardwareBuffer_release(b);
    }
    mBuffers.clear();
    mPool.reset(0);
    mHalBufferManager = false;
    mBufMgmtVersion = -1;
    mMaxBuffers = 0;
    mInflight = 0;
    mFrameSlots.clear();
    mDelivered = 0;
    mStarted = false;
    mSettingsSent = false;
}

std::unique_ptr<FrameSource> createProviderFrameSource() {
    return std::make_unique<ProviderFrameSource>();
}

}  // namespace aidl::android::hardware::biometrics::face
