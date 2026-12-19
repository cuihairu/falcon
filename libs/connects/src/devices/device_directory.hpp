// 内部模块：设备目录（DLC-071）。仅作为 connects 内部实现，不安装到公共头。
#pragma once

#include <falcon/connects/identity.hpp>

#include <cstdint>
#include <string>
#include <unordered_map>

namespace falcon::connects::detail {

/// 已知设备记录（内存态；持久化与同步由后续 DLC-072/076 接入）。
struct DeviceRecord {
    std::array<std::uint8_t, kIdentityKeyBytes> public_key{};
    std::string label;
    bool trusted = false;
};

/// devices 仅作为内部模块：按公钥去重，不自动建立信任。
class DeviceDirectory {
public:
    bool add(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key,
             const std::string& label);
    bool trust(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key);
    bool remove(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key);
    const DeviceRecord* find(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key) const;
    std::size_t size() const noexcept { return devices_.size(); }

private:
    std::unordered_map<std::string, DeviceRecord> devices_;
};

}  // namespace falcon::connects::detail
