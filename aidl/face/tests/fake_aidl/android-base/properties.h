#pragma once
#include <string>
namespace android::base {
inline std::string GetProperty(const std::string&, const std::string& d) {
    return d;
}
inline bool GetBoolProperty(const std::string&, bool d) {
    return d;
}
inline int GetIntProperty(const std::string&, int d) {
    return d;
}
}  // namespace android::base
