#include "device_directory.hpp"

#include <string>

namespace falcon::connects::detail {
namespace {

std::string key_of(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(public_key.size() * 2);
    for (auto byte : public_key) {
        out += digits[byte >> 4];
        out += digits[byte & 0x0F];
    }
    return out;
}  // GCOVR_EXCL_LINE

}  // namespace

bool DeviceDirectory::add(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key,
                          const std::string& label) {
    const std::string key = key_of(public_key);
    if (devices_.find(key) != devices_.end()) return false;  // 去重
    devices_.emplace(key, DeviceRecord{public_key, label, false});
    return true;
}

bool DeviceDirectory::trust(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key) {
    auto it = devices_.find(key_of(public_key));
    if (it == devices_.end()) return false;
    it->second.trusted = true;
    return true;
}

bool DeviceDirectory::remove(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key) {
    return devices_.erase(key_of(public_key)) > 0;
}

const DeviceRecord* DeviceDirectory::find(
    const std::array<std::uint8_t, kIdentityKeyBytes>& public_key) const {
    auto it = devices_.find(key_of(public_key));
    return it == devices_.end() ? nullptr : &it->second;
}

}  // namespace falcon::connects::detail
