#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
namespace ndk {
struct ScopedAStatus {
    static ScopedAStatus ok() { return {}; }
};
struct SharedRefBase {
    template <class T, class... A>
    static std::shared_ptr<T> make(A&&... a) {
        return std::make_shared<T>(std::forward<A>(a)...);
    }
};
}  // namespace ndk
namespace aidl::android::hardware::common {
struct NativeHandle {};
}  // namespace aidl::android::hardware::common
namespace aidl::android::hardware::keymaster {
enum class HardwareAuthenticatorType : int32_t { NONE = 0, PASSWORD = 1, FINGERPRINT = 2 };
struct HardwareAuthToken {
    int64_t challenge = 0, userId = 0, authenticatorId = 0;
    HardwareAuthenticatorType authenticatorType{};
    std::vector<uint8_t> mac;
};
}  // namespace aidl::android::hardware::keymaster
namespace aidl::android::hardware::biometrics::common {
struct OperationContext {};
enum class SensorStrength { CONVENIENCE, WEAK, STRONG };
struct CommonProps {
    int32_t sensorId;
    SensorStrength sensorStrength;
    int32_t maxEnrollmentsPerUser;
};
struct ICancellationSignal {
    virtual ~ICancellationSignal() = default;
    virtual ndk::ScopedAStatus cancel() = 0;
};
struct BnCancellationSignal : ICancellationSignal {};
}  // namespace aidl::android::hardware::biometrics::common
