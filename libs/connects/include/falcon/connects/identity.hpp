/**
 * @file identity.hpp
 * @brief 设备身份（DLC-071）：配置作用域的持久化 Ed25519 身份
 *
 * 同一台硬件上两个独立配置（不同身份文件路径）生成不同密钥；同一配置
 * 重启后复用同一密钥。身份是随机生成并落盘的，不由硬件指纹派生——
 * 因此克隆硬件不会共享签名身份。devices 目录是本库内部模块，不在此暴露。
 */

#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace falcon::connects {

inline constexpr std::size_t kIdentityKeyBytes = 32;
inline constexpr std::size_t kIdentitySignatureBytes = 64;

struct DeviceIdentity {
    std::array<std::uint8_t, kIdentityKeyBytes> public_key{};
    std::array<std::uint8_t, kIdentityKeyBytes> secret_key{};
};

struct IdentityLoadResult {
    DeviceIdentity identity;
    bool created = false;  ///< 文件不存在，本次现场生成
    bool rotated = false;  ///< 文件损坏，已重新生成（旧身份作废）
    std::string note;
};

/**
 * 载入或创建配置作用域身份。path 为空或落盘失败返回 false（内存身份仍有效，
 * 但重启不保，调用方不得视为已持久化）。文件损坏（形状不对或公钥与种子
 * 不匹配）时重新生成并置 rotated=true。
 */
bool load_or_create_identity(const std::string& path, IdentityLoadResult& out);

/// Rebuild an identity from a fixed 32-byte seed (deterministic tests).
bool identity_from_seed(const std::array<std::uint8_t, kIdentityKeyBytes>& seed,
                        DeviceIdentity& out);

/// Ed25519 签名（消息任意字节 → 64 字节签名）。
bool identity_sign(const DeviceIdentity& id, const std::uint8_t* message,
                   std::size_t message_size,
                   std::array<std::uint8_t, kIdentitySignatureBytes>& signature);

/// Ed25519 验签。
bool identity_verify(const std::array<std::uint8_t, kIdentityKeyBytes>& public_key,
                     const std::uint8_t* message, std::size_t message_size,
                     const std::array<std::uint8_t, kIdentitySignatureBytes>& signature);

}  // namespace falcon::connects
