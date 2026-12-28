/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "TemplateStore.h"

#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

#include "Log.h"

namespace motoface {

namespace {

constexpr char kFaceFile[] = "face.bin";
constexpr char kTagFile[] = "device_tag";
constexpr char kLockoutFile[] = "lockout.bin";

constexpr uint8_t kFaceMagic[4] = {'M', 'F', 'T', '1'};
constexpr uint8_t kLockoutMagic[4] = {'M', 'F', 'L', '1'};
constexpr uint32_t kVersion = 1;
constexpr size_t kMaxFileBytes = 8u << 20;
constexpr size_t kMaxFeatures = 16;
constexpr size_t kMaxFeatureBytes = 1u << 20;
constexpr size_t kTagLength = 32;

void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; i++) v.push_back(static_cast<uint8_t>(x >> (8 * i)));
}

bool get32(const std::vector<uint8_t>& v, size_t* off, uint32_t* x) {
    if (*off + 4 > v.size()) return false;
    *x = 0;
    for (int i = 0; i < 4; i++) *x |= static_cast<uint32_t>(v[*off + i]) << (8 * i);
    *off += 4;
    return true;
}

bool randomBytes(uint8_t* buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = getrandom(buf + done, len - done, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        done += static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

uint32_t TemplateStore::crc32(const uint8_t* data, size_t size, uint32_t seed) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    uint32_t c = ~seed;
    for (size_t i = 0; i < size; i++) c = table[(c ^ data[i]) & 0xff] ^ (c >> 8);
    return ~c;
}

int32_t TemplateStore::randomEnrollmentId() {
    uint32_t v = 0;
    do {
        if (!randomBytes(reinterpret_cast<uint8_t*>(&v), sizeof(v))) return 1;
        v &= 0x7fffffff;
    } while (v == 0);
    return static_cast<int32_t>(v);
}

bool TemplateStore::ensureDirectory() {
    // Create every missing component; the leaf gets 0700.
    std::string cur;
    for (size_t i = 0; i <= mDir.size(); i++) {
        if (i == mDir.size() || mDir[i] == '/') {
            if (!cur.empty() && mkdir(cur.c_str(), 0700) != 0 && errno != EEXIST) {
                FLOG(ERROR) << "TemplateStore: mkdir " << cur << ": " << strerror(errno);
                return false;
            }
        }
        if (i < mDir.size()) cur += mDir[i];
    }
    // Only touch the mode when it is wrong. The stock face HAL policy grants
    // rw_dir_perms on the data dir, which has no setattr, so an unconditional chmod
    // is both unnecessary and a denial on every session.
    struct stat st{};
    if (stat(mDir.c_str(), &st) == 0 && (st.st_mode & 07777) != 0700 &&
        chmod(mDir.c_str(), 0700) != 0) {
        FLOG(WARNING) << "TemplateStore: cannot set the mode of " << mDir << ": "
                      << strerror(errno);
    }
    return true;
}

bool TemplateStore::readAll(const std::string& file, std::vector<uint8_t>* out, size_t maxBytes) {
    int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    struct stat st{};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || static_cast<size_t>(st.st_size) > maxBytes) {
        close(fd);
        return false;
    }
    out->resize(static_cast<size_t>(st.st_size));
    size_t done = 0;
    while (done < out->size()) {
        ssize_t n = read(fd, out->data() + done, out->size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            close(fd);
            return false;
        }
        done += static_cast<size_t>(n);
    }
    close(fd);
    return true;
}

bool TemplateStore::writeAtomic(const std::string& file, const std::vector<uint8_t>& bytes) {
    const std::string tmp = file + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        FLOG(ERROR) << "TemplateStore: open " << tmp << ": " << strerror(errno);
        return false;
    }
    size_t done = 0;
    while (done < bytes.size()) {
        ssize_t n = write(fd, bytes.data() + done, bytes.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            FLOG(ERROR) << "TemplateStore: write: " << strerror(errno);
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        done += static_cast<size_t>(n);
    }
    if (fsync(fd) != 0) {
        FLOG(ERROR) << "TemplateStore: fsync: " << strerror(errno);
        close(fd);
        unlink(tmp.c_str());
        return false;
    }
    close(fd);
    if (rename(tmp.c_str(), file.c_str()) != 0) {
        FLOG(ERROR) << "TemplateStore: rename: " << strerror(errno);
        unlink(tmp.c_str());
        return false;
    }
    int dfd = open(mDir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        fsync(dfd);
        close(dfd);
    }
    return true;
}

bool TemplateStore::save(const StoredFace& face) {
    if (face.features.empty() || face.features.size() > kMaxFeatures || face.enrollmentId <= 0) {
        return false;
    }
    if (!ensureDirectory()) return false;

    std::vector<uint8_t> buf(kFaceMagic, kFaceMagic + 4);
    put32(buf, kVersion);
    put32(buf, static_cast<uint32_t>(face.enrollmentId));
    put32(buf, static_cast<uint32_t>(face.features.size()));
    for (const auto& f : face.features) {
        if (f.empty() || f.size() > kMaxFeatureBytes) return false;
        put32(buf, static_cast<uint32_t>(f.size()));
        put32(buf, crc32(f.data(), f.size()));
        buf.insert(buf.end(), f.begin(), f.end());
    }
    put32(buf, crc32(buf.data(), buf.size()));
    return writeAtomic(path(kFaceFile), buf);
}

std::optional<StoredFace> TemplateStore::load(std::string* error) {
    std::vector<uint8_t> buf;
    if (access(path(kFaceFile).c_str(), F_OK) != 0) return std::nullopt;
    auto fail = [&](const char* why) -> std::optional<StoredFace> {
        if (error != nullptr) *error = why;
        return std::nullopt;
    };
    if (!readAll(path(kFaceFile), &buf, kMaxFileBytes)) return fail("unreadable");
    if (buf.size() < 4 + 4 + 4 + 4 + 4) return fail("truncated");

    size_t trailer = buf.size() - 4;
    size_t off = trailer;
    uint32_t fileCrc = 0;
    get32(buf, &off, &fileCrc);
    if (crc32(buf.data(), trailer) != fileCrc) return fail("file checksum mismatch");
    if (memcmp(buf.data(), kFaceMagic, 4) != 0) return fail("bad magic");

    off = 4;
    uint32_t version = 0, id = 0, count = 0;
    if (!get32(buf, &off, &version) || version != kVersion) return fail("unsupported version");
    if (!get32(buf, &off, &id) || id == 0 || id > 0x7fffffffu) return fail("bad enrollment id");
    if (!get32(buf, &off, &count) || count == 0 || count > kMaxFeatures) return fail("bad count");

    StoredFace face;
    face.enrollmentId = static_cast<int32_t>(id);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t size = 0, crc = 0;
        if (!get32(buf, &off, &size) || !get32(buf, &off, &crc)) return fail("truncated record");
        if (size == 0 || size > kMaxFeatureBytes || off + size > trailer) {
            return fail("bad record size");
        }
        if (crc32(buf.data() + off, size) != crc) return fail("record checksum mismatch");
        face.features.emplace_back(buf.begin() + off, buf.begin() + off + size);
        off += size;
    }
    if (off != trailer) return fail("trailing data");
    return face;
}

bool TemplateStore::remove() {
    bool ok = true;
    for (const char* name : {kFaceFile, kLockoutFile}) {
        if (unlink(path(name).c_str()) != 0 && errno != ENOENT) ok = false;
    }
    return ok;
}

std::string TemplateStore::loadOrCreateDeviceTag(bool* created) {
    if (created != nullptr) *created = false;
    std::vector<uint8_t> buf;
    if (readAll(path(kTagFile), &buf, 256) && buf.size() == kTagLength) {
        bool hex = true;
        for (uint8_t c : buf) hex &= (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (hex) return std::string(buf.begin(), buf.end());
    }
    if (!ensureDirectory()) return {};
    uint8_t raw[kTagLength / 2];
    if (!randomBytes(raw, sizeof(raw))) return {};
    static const char* digits = "0123456789abcdef";
    std::string tag;
    for (uint8_t b : raw) {
        tag += digits[b >> 4];
        tag += digits[b & 15];
    }
    if (!writeAtomic(path(kTagFile), std::vector<uint8_t>(tag.begin(), tag.end()))) return {};
    if (created != nullptr) *created = true;
    return tag;
}

LockoutRecord TemplateStore::loadLockout() {
    std::vector<uint8_t> buf;
    LockoutRecord rec;
    if (!readAll(path(kLockoutFile), &buf, 64) || buf.size() != 4 + 4 + 4 + 4) return rec;
    if (memcmp(buf.data(), kLockoutMagic, 4) != 0) return rec;
    size_t off = 4;
    uint32_t failures = 0, permanent = 0, crc = 0;
    get32(buf, &off, &failures);
    get32(buf, &off, &permanent);
    get32(buf, &off, &crc);
    if (crc32(buf.data(), 12) != crc) return rec;
    rec.failures = failures;
    rec.permanent = permanent != 0;
    return rec;
}

bool TemplateStore::saveLockout(const LockoutRecord& record) {
    if (!ensureDirectory()) return false;
    std::vector<uint8_t> buf(kLockoutMagic, kLockoutMagic + 4);
    put32(buf, record.failures);
    put32(buf, record.permanent ? 1 : 0);
    put32(buf, crc32(buf.data(), buf.size()));
    return writeAtomic(path(kLockoutFile), buf);
}

}  // namespace motoface
