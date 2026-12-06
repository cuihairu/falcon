/**
 * @file device_id_main.cpp
 * @brief 硬件设备码验收工具（DDC-006a）：采集本机硬件指纹 → 派生设备身份
 *        → 展示码，并做同进程二次派生确定性自检。
 *
 * 隐私红线：原始序列号永不出设备——本工具只输出来源层级/说明与派生码，
 * 不打印 normalized 元组字节。
 *
 * 输出行：
 *   SOURCE=<int> DESC=<人类可读说明>
 *   DEVICE=<64 hex 公钥> DISPLAY=<FLN 展示码>
 *   DETERMINISTIC=ok|fail   （同指纹二次派生与首派生逐字节一致）
 */
#include <falcon/protocols/net/device_id.hpp>

#include <iomanip>
#include <iostream>
#include <string>

namespace {
std::string to_hex(const uint8_t* data, std::size_t n)
{
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        out.push_back(kHex[data[i] >> 4]);
        out.push_back(kHex[data[i] & 0x0f]);
    }
    return out;
}
} // namespace

int main()
{
    const falcon::net::HardwareFingerprint fp =
        falcon::net::collect_hardware_fingerprint();
    std::cout << "SOURCE=" << static_cast<int>(fp.source)
              << " DESC=" << fp.description << std::endl;

    falcon::net::DeviceIdentity identity;
    if (!falcon::net::derive_device_identity(identity, nullptr)) {
        std::cout << "DEVICE=none DISPLAY=none" << std::endl;
        std::cout << "DETERMINISTIC=skip" << std::endl;
        return 3;  // 落盘兜底路径：本工具如实报 none（kNone 指纹）
    }
    std::cout << "DEVICE=" << to_hex(identity.public_key.data(),
                                     identity.public_key.size())
              << " DISPLAY="
              << falcon::net::device_display_code(identity.public_key)
              << std::endl;

    falcon::net::DeviceIdentity again;
    const bool deterministic =
        falcon::net::derive_device_identity_from(fp, again) &&
        again.public_key == identity.public_key &&
        again.secret_key == identity.secret_key;
    std::cout << "DETERMINISTIC=" << (deterministic ? "ok" : "fail")
              << std::endl;
    return deterministic ? 0 : 4;
}
