/**
 * @file device_id.hpp
 * @brief Hardware-derived device identity (stable across OS reinstall /
 *        disk / RAM swap; changes only on motherboard replacement)
 * @author Falcon Team
 * @date 2026-12-02
 *
 * 设计（docs/design/device-direct-connection.md §3）：
 *   L1  TPM 2.0 EK 公钥（最稳；部分老机器/VM 没有）
 *   L2  DMI/SMBIOS 元组：board_serial + chassis_serial + board_vendor
 *       （Linux /sys/class/dmi/id/ 下同名文件，Windows SMBIOS 表，
 *        macOS IOPlatformUUID）
 *   规范化元组（带字段存在标志）→ HKDF-SHA256 → Ed25519 密钥对
 *   DeviceId = Ed25519 公钥（32 字节，iroh 式按公钥寻址）
 *
 * 兜底：L1/L2 都取不到（部分 VM）时生成随机密钥落盘，身份在重装后
 * 丢失（需重新配对）——设备码 UI 须明示此降级。
 *
 * 隐私红线：原始序列号永不出设备——只有派生公钥与展示码出门。
 *
 * 展示码：Crockford Base32(公钥) 前 10 位 + 2 位校验，分组成
 *   FLCN-XXXXX-XXXXX-XX
 * 校验字符捕获单字符替换/相邻交换错误，手动输入有兜底；二维码携带
 * 完整公钥。
 */

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon::net {

/// Ed25519 公钥长度（RFC 8032）
inline constexpr std::size_t kDeviceIdBytes = 32;
/// Ed25519 私钥（种子）长度
inline constexpr std::size_t kDeviceSecretBytes = 32;

/// 原始身份来源权重（收集顺序即优先级）
enum class HardwareSource {
    kNone = 0,
    kDmiTuple = 1,   ///< L2: DMI/SMBIOS 元组
    kTpmEk = 2,      ///< L1: TPM 2.0 EK 公钥（DDC-001；Linux 默认探测见
                     ///<  probe_tpm_ek_default——TPM 存在且 EK 已
                     ///<  provisioned 时命中，否则逐层降级）
    kDiskFallback = 3, ///< 兜底：随机密钥落盘（重装即失）
};

/// 一次硬件指纹采集结果
struct HardwareFingerprint {
    /// 规范化输入字节（已含字段存在标志；实现内定，不做跨版本承诺）
    std::vector<uint8_t> normalized;
    /// 命中的最高优先级来源
    HardwareSource source = HardwareSource::kNone;
    /// 人类可读说明（日志/UI 降级提示用）
    std::string description;
};

/// TPM 2.0 EK 采集结果（DDC-001 L1）
struct TpmEk {
    /// EK 公钥（TPMT_PUBLIC 规范序列化原样；二进制安全，规范元组里
    /// 以 tag 0x06 + 16 位长度编码）
    std::vector<uint8_t> ek_public;
    /// 人类可读说明（来源工具/路径，日志用）
    std::string description;
};

/// EK 采集器接缝：默认实现 probe_tpm_ek_default；测试注入替身用。
/// 返回 nullopt 或空 ek_public 一律视为不可用（调用方降级 DMI 层）。
using TpmEkProvider = std::function<std::optional<TpmEk>()>;

/// 派生出的设备身份
struct DeviceIdentity {
    std::array<uint8_t, kDeviceIdBytes> public_key{};
    std::array<uint8_t, kDeviceSecretBytes> secret_key{};
    HardwareSource source = HardwareSource::kNone;
};

/**
 * @brief 平台默认 TPM 2.0 EK 探测（同步，有界耗时，绝不阻塞、非交互）。
 *
 * Linux：/sys/class/tpm/tpmrm0|tpm0 判 TPM 存在；EK 公钥经 tpm2-tools
 * 的 tpm2_readpublic 只读 EK 持久句柄 0x81010001（工具缺席 / EK 未
 * provisioned / 超时 / 任何失败一律 nullopt）。Windows/macOS：EK 采集
 * 未接（Windows NCrypt/PCP 与 macOS 无独立 TPM，随平台验证批补），
 * 恒 nullopt。本函数只读系统接口，不创建/改写任何 TPM 对象。
 */
std::optional<TpmEk> probe_tpm_ek_default();

/**
 * @brief 注入式指纹采集（DDC-001 测试接缝）：TPM EK（provider 返回非空
 *        ek_public 时命中 L1，normalized 追加 tag 0x06 字段并置存在位）
 *        + DMI/SMBIOS 字段照常并入；EK 缺失/空公钥/provider 抛异常 →
 *        既有 DMI 层行为不变。
 */
HardwareFingerprint collect_hardware_fingerprint_with(
    const TpmEkProvider& tpm_ek);

/**
 * @brief 采集本机硬件指纹（同步，有界耗时；失败逐层降级）。
 *
 * L1 TPM EK（probe_tpm_ek_default 命中时）→ L2 DMI/SMBIOS。返回值恒
 * 非空 normalized（全空平台返回仅含平台标志的占位元组），source 标明
 * 实际命中层级。只读系统接口，不联网。
 */
HardwareFingerprint collect_hardware_fingerprint();

/**
 * @brief 由硬件指纹派生 Ed25519 设备身份（HKDF-SHA256 种子 → 密钥对）。
 *
 * 同一指纹在同一 falcon 版本上派生同一密钥对（确定性）；指纹为空
 * normalized 时返回 std::nullopt（调用方走落盘兜底）。
 */
struct DerivedKey {
    std::array<uint8_t, kDeviceSecretBytes> seed{};
};
std::unique_ptr<DerivedKey> derive_seed(const HardwareFingerprint& fp);

/**
 * @brief 由种子构造 Ed25519 密钥对（OpenSSL EVP 后端；不可用时返回 false）。
 */
bool ed25519_keypair_from_seed(const std::array<uint8_t, kDeviceSecretBytes>& seed,
                               DeviceIdentity& out);

/**
 * @brief 一步到位：采集 + 派生 + Ed25519。has_identity()==false 表示本机
 *        走落盘兜底路径（调用方自行持久化）。
 */
bool derive_device_identity(DeviceIdentity& out, HardwareFingerprint* fp_out = nullptr);

/**
 * @brief 从给定指纹派生（测试注入与远端指纹迁移共用接缝；kNone 指纹
 *        返回 false）。
 */
bool derive_device_identity_from(const HardwareFingerprint& fp, DeviceIdentity& out);

/**
 * @brief Ed25519 签名（RFC 8032 一步式 EVP，无摘要语义；消息任意字节
 *        → 恒 64 字节签名）。OpenSSL 任一步失败返回 false。
 */
bool ed25519_sign(const std::array<uint8_t, kDeviceSecretBytes>& secret_key,
                  const std::vector<uint8_t>& message,
                  std::array<uint8_t, 64>& signature_out);

/**
 * @brief Ed25519 验签（公钥/签名/消息不匹配或形状不符一律 false）。
 */
bool ed25519_verify(const std::array<uint8_t, kDeviceIdBytes>& public_key,
                    const std::vector<uint8_t>& message,
                    const std::array<uint8_t, 64>& signature);

/**
 * @brief 展示码：Crockford Base32(公钥前 16 字节) 前 10 位 + 2 位校验。
 *        形态 FLCN-XXXXX-XXXXX-XX（不含连字符共 12 字符）。
 */
std::string device_display_code(const std::array<uint8_t, kDeviceIdBytes>& public_key);

/**
 * @brief 校验展示码（校验位验证 + 格式）；合法返回公钥前 16 字节。
 *
 * @note 展示码只携带公钥前缀（80 bit），完整身份交换走配对协议；
 *       本函数仅用于手动输入路径的格式/错字兜底。
 */
bool parse_display_code(const std::string& code, std::array<uint8_t, 16>& prefix_out);

} // namespace falcon::net
