/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "ArcEngine.h"

namespace motoface {

struct StoredFace {
    int32_t enrollmentId = 0;
    std::vector<FeatureBlob> features;
};

struct LockoutRecord {
    uint32_t failures = 0;
    bool permanent = false;
};

// Per-user on-disk state: the face template(s), the device tag the SDK binds
// them to, and the persistent part of the lockout counter.
//
// Protection model (be explicit, this is a CONVENIENCE-class sensor): files are
// 0600 in a 0700 directory, are owned by the HAL's uid, are protected by
// SELinux, and live on /data/vendor_de, i.e. under file based encryption. They
// are not additionally wrapped with a KeyMint key. Every record carries a
// CRC-32 so a truncated or corrupted file is detected instead of being fed to
// the SDK; the CRC is an integrity check, not an authenticity check.
//
// Writes are atomic (temp file, fsync, rename, fsync of the directory).
class TemplateStore {
  public:
    explicit TemplateStore(std::string directory) : mDir(std::move(directory)) {}

    bool ensureDirectory();

    // nullopt when nothing is enrolled. *error is set when a file exists but is
    // unusable; the caller should then treat the user as not enrolled.
    std::optional<StoredFace> load(std::string* error);
    bool save(const StoredFace& face);
    bool remove();

    // Random 32 hex characters, created on first use and then stable. *created
    // tells the caller a new tag was minted, which invalidates old templates.
    std::string loadOrCreateDeviceTag(bool* created);

    LockoutRecord loadLockout();
    bool saveLockout(const LockoutRecord& record);

    // Exposed for tests.
    static uint32_t crc32(const uint8_t* data, size_t size, uint32_t seed = 0);
    static int32_t randomEnrollmentId();

  private:
    std::string path(const char* name) const { return mDir + "/" + name; }
    bool writeAtomic(const std::string& file, const std::vector<uint8_t>& bytes);
    static bool readAll(const std::string& file, std::vector<uint8_t>* out, size_t maxBytes);

    std::string mDir;
};

}  // namespace motoface
