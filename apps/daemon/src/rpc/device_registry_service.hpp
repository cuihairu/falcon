#pragma once

/**
 * @file device_registry_service.hpp
 * @brief 设备组注册中心：成员表副本与授权表的落盘层（todo DDC-011）
 *
 * daemon 常驻持有两份复制态（libs/protocols/net）：设备组成员表副本
 *（DeviceGroupStore）与按设备授权表（DevicePermissionStore），并在每次
 * 变更后把快照落盘到配置目录台账（falcon-device-registry.json）。构造即
 * 重读恢复——服务重启后成员、权限及变更版本回到重启前状态（验收项）。
 *
 * 「Relay 不作为组成员/权限数据的唯一存储方」由数据面保证：每台设备
 * 各持一份本地副本并各自落盘，中继只做传输不经手状态。
 *
 * 形状不符/半截 JSON 按空注册中心处理（损坏文件不致命，同
 * falcon-pairing.json 姿态）；逐条目导入走 import_snapshot 的结构校验，
 * 非法条目幂等跳过。落盘失败不回滚内存态（下次变更再试，同姿态）。
 *
 * RPC 接线（组管理/授权方法）随 DDC-007c 同步协议批落地；本服务先钉
 * 「重启恢复 + 每变更落盘」的持久化语义。
 *
 * 线程安全：RPC 工作线程并发调用；两个 store 各持内部互斥，本服务一把
 * 互斥串行化落盘与重读。
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "rpc/connects_group_store.hpp"
#include "rpc/connects_permission_store.hpp"
#include "falcon/protocols/net/device_permission.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {

class DeviceRegistryService {
public:
    /// @param store_path 台账文件路径（父目录不存在则创建；构造即 load）
    /// @param now epoch 秒时钟源（透传两个 store；测试注入驱动）
    explicit DeviceRegistryService(std::string store_path,
                                   std::function<std::int64_t()> now = {});
    ~DeviceRegistryService() = default;

    DeviceRegistryService(const DeviceRegistryService&) = delete;
    DeviceRegistryService& operator=(const DeviceRegistryService&) = delete;

    /* 设备组成员表（透传 DeviceGroupStore；生效变更即落盘） */

    /// 非法输入 → std::invalid_argument（透传；不变更不落盘）
    falcon::net::DeviceGroupState create_group(const std::string& name,
                                               const std::string& creator_id,
                                               const std::string& creator_name);

    falcon::net::GroupChange add_member(const std::string& group_id,
                                        const falcon::net::GroupMember& member,
                                        const std::string& actor_id);

    falcon::net::GroupChange remove_member(const std::string& group_id,
                                           const std::string& device_id,
                                           const std::string& actor_id);

    /// 仅 kApplied 落盘（duplicate/gap/malformed 不变更内存态）
    falcon::net::ApplyChangeStatus apply_group_change(
        const falcon::net::GroupChange& change);

    /// 仅导入成功（true）落盘
    bool import_group_snapshot(const falcon::net::DeviceGroupState& state);

    std::vector<falcon::net::DeviceGroupState> groups() const;

    /// 快照导出（锁内拷贝；给 DDC-007c 补档 / 上层展示用）
    bool group_snapshot(const std::string& group_id,
                        falcon::net::DeviceGroupState& out) const;

    /* 按设备授权表（透传 DevicePermissionStore；生效变更即落盘） */

    falcon::net::PermissionChange grant(const std::string& peer_id,
                                        falcon::net::DeviceCapability capability,
                                        const std::string& actor_id);

    falcon::net::PermissionChange revoke(const std::string& peer_id,
                                         falcon::net::DeviceCapability capability,
                                         const std::string& actor_id);

    /// default-deny 鉴权门（只读，不落盘）
    bool check_permission(const std::string& peer_id,
                          falcon::net::DeviceCapability capability) const;

    /// 仅 kApplied 落盘
    falcon::net::ApplyPermissionStatus apply_permission_change(
        const falcon::net::PermissionChange& change);

    std::vector<falcon::net::DeviceGrant> grants() const;

    /// 立即落盘（变更方法成功后自动调用；测试/停机钩子可显式触发）。
    /// 恒返回 true（落盘失败不回滚内存态，姿态见类注释）。
    bool save();

private:
    void load();
    /// 序列化两份 store 的当前快照并写台账（调用方持 file_mutex_）
    void save_locked();

    std::string store_path_;
    std::function<std::int64_t()> now_;
    ConnectsGroupStore groups_;
    ConnectsPermissionStore permissions_;
    mutable std::mutex file_mutex_;  ///< mutable：groups() 快照入口不落盘，仅串行化落盘/重读
};

} // namespace falcon::daemon::rpc
