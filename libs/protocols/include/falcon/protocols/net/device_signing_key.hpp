/**
 * @file device_signing_key.hpp
 * @brief Independent persisted signing key (DDC-001a) — separate from the
 *        hardware-derived device identity
 * @author Falcon Team
 * @date 2026-12-05
 *
 * 设计（todo DDC-001a；分歧裁决注记见 todo 行）：
 *   设备码（device_id，DDC-001）保持「硬件指纹确定性派生」——寻址与
 *   展示身份。本模块提供与之**分离**的独立签名密钥：本机随机生成一次
 *   落盘（0600、tmp+rename 原子替换），重启原样载回。
 *
 *   验收三条对应：
 *   1. 重启后签名密钥保持   → load-or-create 幂等（同文件同钥）
 *   2. 重复指纹不能冒充原设备 → 签名钥与指纹无关（随机源）；同指纹
 *      双机各持不同签名钥，克隆机的签名过不了原机公钥验证
 *   3. 无可靠硬件标识时可保留随机设备码 → 模块不依赖任何指纹输入，
 *      kNone 指纹机器同样持有稳定随机身份
 *
 *   损坏语义：文件存在但不可用（非 JSON / 形状不对 / 公钥与种子不
 *   匹配——防文件冒认身份）→ 重新生成并标 rotated=true：旧签名钥即废，
 *   基于它的既有授权/邀请按密钥轮换语义失效，调用方须明示。
 */

#pragma once

#include <falcon/protocols/net/device_id.hpp>  // kDeviceIdBytes / ed25519

#include <array>
#include <cstdint>
#include <string>

namespace falcon::net {

/// 独立签名密钥记录（与设备码派生链无关）
struct SigningKeyRecord {
    std::array<uint8_t, kDeviceIdBytes> public_key{};
    std::array<uint8_t, kDeviceSecretBytes> secret_key{};
    /// 本机首次生成时刻（epoch 秒；审计/展示用，非安全属性）
    std::int64_t created_at = 0;
};

/// load_or_create_signing_key 的结果（created/rotated 组合语义见函数注释）
struct SigningKeyLoadResult {
    SigningKeyRecord record;
    bool created = false;  ///< 本次现场生成（首跑，或原文件不存在）
    bool rotated = false;  ///< 原文件存在但不可用 → 已重新生成（旧钥即废）
    std::string note;      ///< 人类可读说明（日志/UI 降级提示用）
};

/**
 * @brief 载入或生成本机独立签名密钥（同步；幂等）。
 *
 * - 文件不存在 → 生成新 Ed25519 密钥对（OpenSSL RAND），JSON 落盘
 *   （tmp + rename 原子替换；POSIX 0600，父目录不存在则创建），
 *   created=true。
 * - 文件存在且合法（version/形状/公钥与种子重推一致）→ 原样载入。
 * - 文件存在但不可用 → 重新生成落盘，rotated=true（旧钥即废，调用方
 *   须把既有授权/邀请按轮换失效处理并向用户明示）。
 * - path 为空 / 落盘彻底失败（目录不可写等）→ 返回 false（内存态
 *   record 仍有效但重启不保——调用方不得视为已持久化）。
 */
bool load_or_create_signing_key(const std::string& path,
                                SigningKeyLoadResult& out);

} // namespace falcon::net
