/**
 * @file device_claim_wire.hpp
 * @brief 设备声明的线上编码（todo ACC-SRV-006）：请求头
 *        `X-Falcon-Device` 的值。
 *
 * 形如 `claim.<payload>.<signature>`：
 *   - payload = 紧凑 JSON `{"device_id","public_key","fingerprint","nonce"}`
 *     的 base64url；
 *   - signature = Ed25519(sha256(nonce)) 的 base64url。
 * 主体是完整性之外的约定，并不保密；旧白色值（不经由 `.` 分隔的裸设备
 * id）保持既有形制，由 daemon 决定是否在强身份模式下拒绝。
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#pragma once

#include "falcon/accountd/device_attestation_verifier.hpp"

#include <optional>
#include <string>

namespace falcon::accountd {

/// 声明头前缀；与 `claim.` 之后的部分一起构成完整头值
inline constexpr const char* kDeviceClaimHeaderPrefix = "claim.";

/// 编码声明头值
std::string encode_device_claim(const DeviceClaim& claim);

/// 解码声明头值；不是 claim 形（旧自报值/格式错）一律 nullopt
std::optional<DeviceClaim> decode_device_claim(const std::string& header);

} // namespace falcon::accountd
