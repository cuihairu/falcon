/**
 * @file device_group_recovery.hpp
 * @brief 无可信设备时的设备组恢复流程（todo DDC-013 模块级）
 * @author Falcon Team
 * @date 2026-12-05
 *
 * 场景（function-plans/03-devices「暂行决定」明确留待实现阶段验证的
 * 条款）：组内全部成员丢失/失信（没有任何在册成员能签发普通邀请，
 * DDC-007a 的 redeem 要求签发者仍在册），账号持有人须凭**账号身份**
 * 重建管理面。
 *
 * 语义裁决（模块级拍板，见 changelog 同日条目）：
 *   - 「恢复管理权」= **重建新组**而非复活旧表。无可信设备时任何残存
 *     成员表都无法辨别真伪（失信设备手里的副本同样带版本、自洽），
 *     以它为真等于把仲裁权交还给不可信方；新组是干净的权威起点，旧
 *     组内的幸存设备经普通邀请（DDC-007a/b）重新加入。
 *   - 「恢复不自动开放已有 NAS 能力」= 结构性保证：本服务根本不持有
 *     权限表（DDC-008 DevicePermissionStore），恢复产出的新组零授权，
 *     NAS 能力只能由目标设备显式重授。用例钉死 default-deny 不变。
 *   - 邮箱验证码路径（账号模式）：发码经 RecoveryCodeSender 缝（生产=
 *     账号后端邮件面，随 UI-ACC 族接线；测试=假缝），时效/尝试上限/
 *     一次性/重发作废旧码。
 *   - 自托管模式**独立恢复步骤**：部署侧配置恢复口令（本模块只比对与
 *     限速）；未配置口令 = 自托管恢复路径关闭（安全默认）。
 *
 * 身份纪律与 join_with_invite 同款：核销先做占有性证明（私钥须推出所
 * 声称 device_id），**错误不烧码**。全部入口一把互斥。
 */

#pragma once

#include <falcon/protocols/net/device_group.hpp>
#include <falcon/protocols/net/device_id.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace falcon::net {

/// 恢复验证码投递缝：把验证码送达账号持有人邮箱（生产=账号后端邮件
/// 面，UI-ACC 族接线前测试注入假缝）
using RecoveryCodeSender = std::function<bool(const std::string& email,
                                              const std::string& code)>;

enum class RecoveryStartError {
    kNone = 0,
    kBadInput,      ///< 邮箱空 / ttl 或尝试上限非正
    kSenderFailed,  ///< 投递缝返回 false（邮件面故障）
    kDisabled,      ///< 自托管口令未配置（恢复路径关闭）
};

struct RecoveryStartResult {
    RecoveryStartError error = RecoveryStartError::kNone;
    /// 验证码失效时刻（epoch 秒；kNone 时有定义，供 UI 展示倒计时）
    std::int64_t expires_at = 0;
    bool ok() const { return error == RecoveryStartError::kNone; }
};

enum class RecoveryRedeemError {
    kNone = 0,
    kMalformed,          ///< 字段缺失/组名为空
    kBadKey,             ///< 占有性证明失败（私钥推不出所声称 device_id）——不烧码
    kNoRequest,          ///< 该邮箱无在途恢复请求
    kWrongCode,          ///< 验证码不符（消耗一次尝试）
    kWrongPassphrase,    ///< 自托管口令不符（消耗一次尝试）
    kExpired,            ///< 超过时效（不烧码，可重新发起）
    kUsed,               ///< 已核销（一次性，重放拒绝）
    kAttemptsExhausted,  ///< 尝试上限耗尽（请求锁定，重发起或重启解锁）
    kDisabled,           ///< 自托管口令未配置
};

struct RecoveryOutcome {
    /// kNone 时有定义：重建的新组（恢复者为唯一首成员、版本 1；与普通
    /// 组无字段差异——权威性来自「账号验证者创建」这一带外事实）
    DeviceGroupState group;
    RecoveryRedeemError error = RecoveryRedeemError::kNone;
    bool ok() const { return error == RecoveryRedeemError::kNone; }
};

/**
 * @brief 设备组恢复服务：邮箱验证码路径 + 自托管口令路径，核销后在新
 *        组内重建账号持有人的管理面。
 *
 * 核销判定次序（确定序，测试钉死）：结构 → 身份占有性证明 → 请求在册
 * → 过期 → 已用 → 码比对（不符扣尝试，扣尽锁定）。全部通过才烧码并
 * 建组；任何前置失败不烧码不建组。
 */
class GroupRecoveryService {
public:
    /// @param groups 新组落地的成员表副本（DDC-011 持久化在其上层）
    /// @param now epoch 秒时钟源（时效判定；测试注入）
    explicit GroupRecoveryService(DeviceGroupStore& groups,
                                  std::function<std::int64_t()> now = {});

    /// 自托管模式独立恢复步骤的部署侧配置：空口令 = 关闭该路径（安全
    /// 默认）。ttl/attempts 语义与邮箱路径一致；重启进程即重置锁定。
    RecoveryStartError configure_selfhosted(const std::string& passphrase,
                                            int max_attempts);

    /// 邮箱验证码恢复：生成随机码经缝投递；同邮箱重发作废旧码、重置
    /// 尝试额度。
    RecoveryStartResult start_email_recovery(const std::string& email,
                                             const RecoveryCodeSender& sender,
                                             int ttl_seconds,
                                             int max_attempts);

    /// 邮箱码核销（次序见类注释）：通过即烧码并重建新组。
    RecoveryOutcome redeem_email_recovery(const std::string& email,
                                          const std::string& code,
                                          const std::string& group_name,
                                          const std::string& device_id,
                                          const std::array<uint8_t, kDeviceSecretBytes>& device_secret,
                                          const std::string& device_name);

    /// 自托管口令核销：口令比对（不符扣尝试）→ 同一建组路径。
    RecoveryOutcome redeem_selfhosted_recovery(const std::string& passphrase,
                                               const std::string& group_name,
                                               const std::string& device_id,
                                               const std::array<uint8_t, kDeviceSecretBytes>& device_secret,
                                               const std::string& device_name);

private:
    struct Request {
        std::string code;
        std::int64_t expires_at = 0;
        int attempts_left = 0;
        bool used = false;
    };

    DeviceGroupStore& groups_;
    std::function<std::int64_t()> now_;
    std::mutex mutex_;
    std::map<std::string, Request> by_email_;  ///< 归一小写邮箱 → 在途请求
    bool selfhosted_configured_ = false;
    std::string selfhosted_passphrase_;
    int selfhosted_attempts_left_ = 0;
};

} // namespace falcon::net
