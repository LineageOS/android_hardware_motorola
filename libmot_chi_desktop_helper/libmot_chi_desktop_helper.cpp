/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <cstdint>
#include <functional>
#include <memory>

#include <ui/GraphicBuffer.h>
#include <utils/StrongPointer.h>

struct AImage;
struct DesktopCaptureMetadata;

enum DesktopCamIdType : uint8_t {};

class MotChiDesktopHelper {
  public:
    static MotChiDesktopHelper* getInstance();

    bool isDesktopMode(uint32_t cameraId, DesktopCamIdType type);
    android::sp<android::GraphicBuffer> getFrameToFill();
    bool connectProducer(uint32_t width, uint32_t height, uint32_t format);
    bool queueFilledFrame(int64_t frame);
    bool disconnectProducer();
    bool ImgSubNodeDisconnect();
    bool sendImgSubHalReadyToApp();
    bool onHalClose(uint32_t cameraId);
    bool needsCameraIdSwitch(uint32_t cameraId, uint32_t& newCameraId);
    uint32_t getCurrentOverrideId(uint32_t cameraId);
    void setVendorTagCallback(std::function<bool(const char*, const char*, uint32_t&)> callback);
    bool updateCameraIdOnHalOpen(uint32_t& cameraId, bool isDesktopMode);
    bool updateCameraIdOnHalOpen(uint32_t& cameraId, bool isDesktopMode, unsigned long extra);
    void handleCaptureMetadata(DesktopCaptureMetadata& metadata, uint32_t cameraId);

    virtual ~MotChiDesktopHelper() = default;

  private:
    // Callers read a few fields directly through the original class layout.
    uint8_t reserved_[0x1000] = {};
};

class MotImgSubHelper {
  public:
    android::sp<android::GraphicBuffer> imgSubGetOutputFrameToFill(uint32_t frameId);
    bool imgSubQueueOutputFrame(uint32_t frameId, int64_t frame);
    android::sp<android::GraphicBuffer> imgSubAcquireFrame(uint32_t frameId,
                                                           std::shared_ptr<AImage>& frame);
    bool imgSubReleaseFrame(uint32_t frameId, std::shared_ptr<AImage> frame);
};

MotChiDesktopHelper* MotChiDesktopHelper::getInstance() {
    static MotChiDesktopHelper instance;
    return &instance;
}

bool MotChiDesktopHelper::isDesktopMode(uint32_t, DesktopCamIdType) {
    return false;
}

android::sp<android::GraphicBuffer> MotChiDesktopHelper::getFrameToFill() {
    return {};
}

bool MotChiDesktopHelper::connectProducer(uint32_t, uint32_t, uint32_t) {
    return false;
}

bool MotChiDesktopHelper::queueFilledFrame(int64_t) {
    return false;
}

bool MotChiDesktopHelper::disconnectProducer() {
    return false;
}

bool MotChiDesktopHelper::ImgSubNodeDisconnect() {
    return false;
}

bool MotChiDesktopHelper::sendImgSubHalReadyToApp() {
    return false;
}

bool MotChiDesktopHelper::onHalClose(uint32_t) {
    return false;
}

bool MotChiDesktopHelper::needsCameraIdSwitch(uint32_t, uint32_t&) {
    return false;
}

uint32_t MotChiDesktopHelper::getCurrentOverrideId(uint32_t cameraId) {
    return cameraId;
}

void MotChiDesktopHelper::setVendorTagCallback(
        std::function<bool(const char*, const char*, uint32_t&)>) {}

bool MotChiDesktopHelper::updateCameraIdOnHalOpen(uint32_t&, bool) {
    return false;
}

bool MotChiDesktopHelper::updateCameraIdOnHalOpen(uint32_t&, bool, unsigned long) {
    return false;
}

void MotChiDesktopHelper::handleCaptureMetadata(DesktopCaptureMetadata&, uint32_t) {}

android::sp<android::GraphicBuffer> MotImgSubHelper::imgSubGetOutputFrameToFill(uint32_t) {
    return {};
}

bool MotImgSubHelper::imgSubQueueOutputFrame(uint32_t, int64_t) {
    return false;
}

android::sp<android::GraphicBuffer> MotImgSubHelper::imgSubAcquireFrame(uint32_t,
                                                                        std::shared_ptr<AImage>&) {
    return {};
}

bool MotImgSubHelper::imgSubReleaseFrame(uint32_t, std::shared_ptr<AImage>) {
    return false;
}
