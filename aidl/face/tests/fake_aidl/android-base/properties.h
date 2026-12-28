#pragma once
#include <string>
namespace android::base {
inline bool GetBoolProperty(const std::string&, bool d) {
    return d;
}
inline int GetIntProperty(const std::string&, int d) {
    return d;
}
}  // namespace android::base
