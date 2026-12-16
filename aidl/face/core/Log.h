/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

// Logging shim so the portable core builds both in the Android tree
// (android-base) and on a development host (unit tests, no Android headers).

#ifdef __ANDROID__
#include <android-base/logging.h>
#define FLOG(severity) LOG(severity)
#else
#include <cstdio>
#include <sstream>

namespace motoface::host_log {
enum Level { INFO, WARNING, ERROR };
class Message {
  public:
    explicit Message(Level level) : mLevel(level) {}
    ~Message() {
        static const char* names[] = {"I", "W", "E"};
        fprintf(stderr, "[%s] %s\n", names[mLevel], mStream.str().c_str());
    }
    template <typename T>
    Message& operator<<(const T& v) {
        mStream << v;
        return *this;
    }

  private:
    Level mLevel;
    std::ostringstream mStream;
};
}  // namespace motoface::host_log

#define FLOG(severity) ::motoface::host_log::Message(::motoface::host_log::severity)
#endif
