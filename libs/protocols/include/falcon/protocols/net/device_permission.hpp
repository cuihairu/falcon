/**
 * @file device_permission.hpp
 * @brief 按设备授权：敏感能力的授予/撤销门（todo DDC-008）
 * @author Falcon Team
 * @date 2026-12-05
 *
 * 治理（docs/design/device-direct-connection.md DDC-009 暂行方案）：敏感能
 * 力由**目标设备**逐项授权——每台设备各持一份「我允许哪些设备对我做什么」
 * 的授权表，默认拒绝（default-deny）：任何未在册授权的 (peer, capability)
 * 一律拒绝，授予是唯一的放行路径，撤销即刻生效（撤权后新的同步操作被拒）。
 *
 * 授权表是**带版本的复制态**（与设备组成员表同构，device_group.hpp）：
 * 本地 grant/revoke 直接推进本地版本并返回带版本的变更对象（调用方负责
 * 广播，DDC-007c 传输面）；共同持有终端（同一账号持有人已登录的多台设备）
 * 经 apply_remote_change 以版本门入账，重投/旧包幂等忽略。版本门语义：
 *   - 版本等于本地版本 + 1 → 入账（kApplied）
 *   - 版本不高于本地      → 重投/旧包，幂等忽略（kDuplicate）
 *   - 版本跳档            → 本地缺前置变更，应向同伴拉快照（kGap）
 *   - 链上自相矛盾        → 拒绝且不推进版本（kMalformed：授予已持有的
 *     授权 / 撤销不在册的授权 / peer 或 actor 字段非法）
 *
 * 能力枚举覆盖 DDC-008 家族四张门：同步（008 本单）、文件传送（008a）、
 * NAS 任务管理（008b）、存储浏览（008c）——各门在自己的服务边界查
 * check()；线面执行点（传输面绑定）随 DDC-002b/007c 批落地。
 *
 * 成员移除是否连带撤销其授权（撤销传播与离线恢复的安全策略）属
 * DDC-010/012 的职责，本模块只钉「授予/撤销/默认拒绝」的本地语义。
 *
 * 接缝风格与 device_group 一致：时钟源可注入（测试驱动），全部入口一把
 * 互斥（RPC 工作线程并发调用）。
 */

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace falcon::net {

/// 敏感能力面（DDC-009 暂行治理：目标设备逐项授权）
enum class DeviceCapability {
    kSync = 0,        ///< 成员表/状态同步（todo DDC-008）
    kFileTransfer,    ///< 文件传送（todo DDC-008a）
    kNasTaskManage,   ///< NAS 任务管理（todo DDC-008b）
    kStorageBrowse,   ///< 存储浏览（todo DDC-008c）
};

/// 一条在册授权（活授权；撤销后从表中消失，变更历史由版本链承载）
struct DeviceGrant {
    std::string peer_id;  ///< 获准设备（64 hex 小写）
    DeviceCapability capability = DeviceCapability::kSync;
    std::int64_t granted_at = 0;  ///< 授予时刻（epoch 秒）
    std::string granted_by;  ///< 授权发起方 device_id（目标设备自身或共同持有终端）
};

/// 一次授权变更（版本门复制的传播单元；投递面随 DDC-007c/010）
struct PermissionChange {
    enum class Op { kGrant = 0, kRevoke };

    Op op = Op::kGrant;
    std::string peer_id;
    DeviceCapability capability = DeviceCapability::kSync;
    /// 本变更**应用后**的授权表版本（从 1 起；版本门以此为序）
    std::int64_t version = 0;
    /// 发起变更的设备（目标设备自身或共同持有终端）
    std::string actor_id;
    std::int64_t at = 0;  ///< 变更时刻（epoch 秒）
};

enum class ApplyPermissionStatus {
    kApplied = 0,   ///< 已入账，本地版本推进
    kDuplicate,     ///< 版本不高于本地（重投/旧包），幂等忽略
    kGap,           ///< 版本跳档，本地缺前置变更（向同伴拉快照补齐）
    kMalformed,     ///< 字段非法 / 链上自相矛盾——不入账不推进版本
};

/**
 * @brief 本设备的按设备授权表（纯逻辑；default-deny 鉴权门）。
 *
 * 本地 grant/revoke 直接推进本地版本并返回带版本的变更对象；远端变更经
 * apply_remote_change 以版本门入账。快照导出/导入是 DDC-011 持久化与
 * kGap 补档的数据源。
 */
class DevicePermissionStore {
public:
    /// @param now epoch 秒时钟源（granted_at/at 用；测试注入驱动）
    explicit DevicePermissionStore(std::function<std::int64_t()> now = {});

    /// 授予 peer 一项能力。peer 须为合法设备码（64 hex，入参归一化小写）；
    /// 已持有同一能力授权 / peer 非法 / actor 空 → std::invalid_argument。
    PermissionChange grant(const std::string& peer_id,
                           DeviceCapability capability,
                           const std::string& actor_id);

    /// 撤销（默认拒绝即刻生效，撤权后的新操作被 check() 拒绝）。peer 未
    /// 持有该能力授权 → std::invalid_argument；重复撤销幂等报错（链上
    /// 不产生空转变更）。重授经再次 grant（新版本）。
    PermissionChange revoke(const std::string& peer_id,
                            DeviceCapability capability,
                            const std::string& actor_id);

    /// 鉴权门：default-deny——无在册授权一律 false（未知设备/未知能力/
    /// 已撤销同形）。peer 入参归一化小写。
    bool check(const std::string& peer_id, DeviceCapability capability) const;

    /// 在册活授权（持久化 / 审计数据源；锁内拷贝）
    std::vector<DeviceGrant> grants() const;

    /// 对端变更入账（版本门 + 幂等去重；语义见 ApplyPermissionStatus，
    /// 判定次序：结构 → 版本门 → 链自洽）。空表（version 0）可被远端
    /// version 1 直接种子。
    ApplyPermissionStatus apply_remote_change(const PermissionChange& change);

    /// 一份授权表快照（版本 + 全部活授权）
    struct Snapshot {
        std::int64_t version = 0;
        std::vector<DeviceGrant> grants;
    };

    /// 快照导出（DDC-011 持久化 / kGap 补档数据源）
    Snapshot snapshot() const;

    /// 快照导入：本地版本更高或相同 → 幂等忽略返回 false；结构非法
    ///（重复 (peer, capability) / peer 非 64 hex / 能力越界 / version<0
    /// / 有授权但 version<1）→ false；否则整表替换（含空表回落）返回 true。
    bool import_snapshot(const Snapshot& state);

private:
    /// (peer, capability) → 活授权；pair 的字典序即键序
    using GrantMap = std::map<std::pair<std::string, DeviceCapability>, DeviceGrant>;

    std::function<std::int64_t()> now_;
    mutable std::mutex mutex_;  ///< mutable：const 鉴权/快照入口同锁
    GrantMap grants_;
    std::int64_t version_ = 0;
};

} // namespace falcon::net
