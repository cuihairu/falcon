/**
 * @file device_group.hpp
 * @brief 无主设备组：成员表复制态（todo DDC-007）
 * @author Falcon Team
 * @date 2026-12-05
 *
 * 设计（docs/design/device-direct-connection.md §2/§7.4 + DDC-009 暂行
 * 治理）：组没有「主设备」——每个成员各持一份**带版本的成员表副本**，
 * 任意在册成员都能扩展它（发起成员变更），变更以「应用后版本号」为序
 * 在副本间传播（传输面属 DDC-007c，本模块只定义复制语义）：
 *   - 版本等于本地版本 + 1 → 入账（kApplied）
 *   - 版本不高于本地      → 重投/旧包，幂等忽略（kDuplicate）
 *   - 版本跳档            → 本地缺前置变更，应向同伴拉快照（kGap）
 *   - 链上自相矛盾        → 拒绝且不推进版本（kMalformed）
 * 任一成员离线不阻塞其余成员的成员表操作——「不依赖某一台常在线的主
 * 设备」的验收即由副本收敛用例钉死。
 *
 * 成员表副本为纯内存态；持久化（DDC-011）在 snapshot()/
 * import_snapshot() 之上落盘。同一版本的并发分叉（两副本各自 +1）的
 * 仲裁属 DDC-007c 同步协议的职责，本模块按单写者假设实现并在 apply
 * 入口以版本门暴露冲突面。
 *
 * 接缝风格与 peer_punch 一致：时钟源可注入（测试驱动过期/时效路径），
 * 全部入口一把互斥（RPC 工作线程并发调用）。
 */

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::net {

/// 约定：成员 device_id 一律为 Ed25519 公钥的 64 位小写 hex（入口统一
/// 归一化，杜绝大小写双写导致的「同一设备两个身份」）
struct GroupMember {
    std::string device_id;       ///< 成员设备身份（64 hex 小写）
    std::string name;            ///< 显示名（可空）
    std::int64_t joined_at = 0;  ///< 入组时刻（epoch 秒）
    std::string added_by;        ///< 邀入成员 device_id（创建者自加入时同 device_id）
};

/// 一次成员变更（成员表复制的传播单元；DDC-007c 经传输面投递）
struct GroupChange {
    enum class Op { kAdd = 0, kRemove };

    Op op = Op::kAdd;
    std::string group_id;
    /// 本变更**应用后**的成员表版本（从 1 起；版本门以此为序）
    std::int64_t version = 0;
    /// kAdd：完整新成员；kRemove：只用 device_id
    GroupMember member;
    /// 发起变更的成员（无主模型：任意在册成员，不限角色）
    std::string actor_id;
};

enum class ApplyChangeStatus {
    kApplied = 0,    ///< 已入账，本地版本推进
    kDuplicate,      ///< 版本不高于本地（重投/旧包），幂等忽略
    kGap,            ///< 版本跳档，本地缺前置变更（向同伴拉快照补齐）
    kUnknownGroup,   ///< 本地无此组（可经快照导入种子补齐）
    kMalformed,      ///< 链上自相矛盾（加已在册成员/删不在册成员/字段缺失/非在册 actor）——不入账不推进版本
};

/// 一份组状态（成员表副本的完整内容）
struct DeviceGroupState {
    std::string group_id;
    std::string name;
    /// 成员表版本（每次成员变更 +1，创建即 1）
    std::int64_t version = 0;
    std::vector<GroupMember> members;
};

/**
 * @brief 本端持有的组状态集合（每组成员表副本；纯逻辑，可多组）。
 *
 * 本地操作（create/add/remove）直接推进本地副本版本并返回带版本的
 * 变更对象（调用方负责广播）；远端变更经 apply_remote_change 以版本
 * 门入账。末位成员被移除 = 组就地解散（本地与远端路径同一确定性规则）。
 */
class DeviceGroupStore {
public:
    /// @param now epoch 秒时钟源（joined_at 用；测试注入驱动）
    explicit DeviceGroupStore(std::function<std::int64_t()> now = {});

    /// 创建命名设备组：creator 成为首个成员、版本 1。组内不记录任何
    /// 「主设备/所有者」语义。空组名/空 creator → std::invalid_argument。
    DeviceGroupState create_group(const std::string& name,
                                  const std::string& creator_id,
                                  const std::string& creator_name);

    /// 本地视角发起「加入成员」：actor 必须在册（新设备自身尚未在册，
    /// 其入组由邀请流程的成员侧代为发起，DDC-007b）。返回带新版本的
    /// 变更对象（供广播）。
    /// 非法输入 / 非在册 actor / 目标已在册 → std::invalid_argument。
    GroupChange add_member(const std::string& group_id,
                           const GroupMember& member,
                           const std::string& actor_id);

    /// 本地视角发起「移除成员」（含自退组）。目标不在册 →
    /// std::invalid_argument；末位成员被移除即解散（组从本副本消失）。
    GroupChange remove_member(const std::string& group_id,
                              const std::string& device_id,
                              const std::string& actor_id);

    /// 对端变更入账（版本门 + 幂等去重；语义见 ApplyChangeStatus）。
    ApplyChangeStatus apply_remote_change(const GroupChange& change);

    /// 快照导出（复制种子 / 补 kGap 缺口 / DDC-011 持久化数据源）。
    /// 未知组返回 false。
    bool snapshot(const std::string& group_id, DeviceGroupState& out) const;

    /// 快照导入：本地无此组 → 种子；同组且版本更高 → 整表替换；
    /// 其余（旧快照/同版本/结构非法）幂等忽略返回 false。
    bool import_snapshot(const DeviceGroupState& state);

    /// 全部组的副本快照（锁内拷贝）
    std::vector<DeviceGroupState> groups() const;

private:
    std::function<std::int64_t()> now_;
    mutable std::mutex mutex_;  ///< mutable：const 快照入口（groups()）同锁
    std::map<std::string, DeviceGroupState> groups_;
};

} // namespace falcon::net
