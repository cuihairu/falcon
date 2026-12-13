#pragma once

/**
 * @file device_connection_service.hpp
 * @brief 设备连接状态服务（todo DDC-005a）
 *
 * daemon 侧的每设备连接状态表：在线/直连/中继/断开（online+direct /
 * online+relay / offline），供 falcon.connectionStatus /
 * falcon.connectionProbe 查询。数据源两条：
 *  - **直连腿（真实测量）**：service 自带一次 UDP 回声探活——发 16 字节
 *    随机令牌、select 等回声、令牌逐字节比对（PeerPunch 探测同款形态，
 *    两平台 select 而非 MSG_DONTWAIT）；falcon.connectionProbe 显式给
 *    出候选地址触发。DDC-003a 信令候选交换落地前，候选由调用方携带。
 *  - **中继腿（渠道观察缝）**：report_channel() 接收设备通道层的实测
 *    结论（生产侧 = falcon::swarm::SwarmDeviceChannel 的 direct_up() /
 *    using_relay() 快照——using_relay 只能由实际发送路径声明，与 DDC-003
 *    同纪律）；测试注入同一入口驱动状态机。
 *
 * 状态机（iroh 连接模型，docs/design/device-direct-connection.md §2）：
 *   可达 + 直连探活健康  → online/direct（直连优先）
 *   可达 + 仅中继在位    → online/relay（兜底；直连探活失败不裁掉中继）
 *   可达但两条路径皆无   → offline（无可声明路径 = 不可达）
 *   stale_seconds 无观察 → offline（惰性清扫：查询与探活路径顺手刷）
 *
 * 设备清单与配对台账（PairingService）同源：每次查询/探活先以台账为准
 * 增删（新设备 offline 起步、已移除设备不再出现），状态表纯内存——连接
 * 状态是瞬时事实，不落盘。
 *
 * 线程安全：RPC 工作线程并发调用，全部入口一把互斥；探活的网络 I/O 在
 * 锁外（持锁取目标 → 释放 → send/recv → 重锁应用）。
 *
 * @author Falcon Team
 * @date 2026-12-04
 */

#include <nlohmann/json.hpp>

#include "rpc_dispatch_result.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {

class PairingService;

/// 一次渠道观察（通道层实测快照；测试注入同形）
struct ChannelObservation {
    bool reachable = false;    ///< 渠道层判定可达（至少一条路径成帧）
    bool direct_up = false;    ///< 直连探活最近结论
    bool using_relay = false;  ///< relay 会话在位（实际发送路径声明）
    std::int64_t at = 0;       ///< 观察时刻（epoch 秒；0 = 服务内取 now()）
    std::string detail;        ///< 观察附注（可空；逐条覆盖式记录）
};

class DeviceConnectionService {
public:
    /// @param now epoch 秒时钟源（测试注入驱动超时路径；缺省系统时钟）
    /// @param stale_seconds 在线设备无新观察的判断开窗（秒）
    /// @param probe_timeout_ms 单次 UDP 回声探活等待回声上限（毫秒）
    explicit DeviceConnectionService(std::function<std::int64_t()> now = {},
                                     int stale_seconds = 30,
                                     int probe_timeout_ms = 700);
    ~DeviceConnectionService();

    DeviceConnectionService(const DeviceConnectionService&) = delete;
    DeviceConnectionService& operator=(const DeviceConnectionService&) = delete;

    /// 注入配对台账（设备清单数据源）；可空——无台账时状态表独立运作
    void set_pairing_service(PairingService* service);

    /// falcon.connectionStatus：params[0] 可选设备 id 过滤。返回
    /// {devices: [{id, name, state, path, last_seen, last_change_at,
    /// seconds_since_seen, detail}], summary: {online, direct, relay,
    /// offline}}；过滤 id 未知报 -32000。
    RpcDispatchOutcome connection_status(const nlohmann::json& params);

    /// falcon.connectionProbe：params[0]=设备 id、params[1]=host、
    /// params[2]=port → 发起一次真实 UDP 回声探活并按结论翻转状态
    ///（探活成功 = online/direct；失败保住中继腿则 online/relay，否则
    /// offline）。未知设备 -32000；参数形状 -32602；返回该设备状态行。
    RpcDispatchOutcome probe_device(const nlohmann::json& params);

    /// RPC 可达性探针缝（UI-D2D-001）：输入对端 RPC 基址，返回是否可达。
    /// 生产 = JsonRpcClient system.listMethods 短超时（main 接线）；测试
    /// 注入假探针。未配置时 connectionCheck 报 -32000
    using RpcProbe = std::function<bool(const std::string& endpoint)>;

    /// 注入 RPC 探针缝（connectionCheck 前必须就位）
    void set_rpc_probe(RpcProbe probe);

    /// falcon.connectionCheck：params[0]=设备 id → 按台账 endpoint 发起
    /// 一次真实 RPC 可达性探活并按结论翻转状态（成功 = online/direct、
    /// detail 记测量方式；失败 = offline 带原因；台账无 endpoint = offline
    /// + "no endpoint known"，不报错——UI 置灰带原因的数据源）。未知设备
    /// -32000；返回该设备状态行（含 endpoint 字段）。
    RpcDispatchOutcome check_device(const nlohmann::json& params);

    /// 渠道观察缝：设备通道层（生产）与测试共用同一入口，按状态机应用
    void report_channel(const std::string& device_id,
                        const ChannelObservation& observation);

    /// 通道层观察批注（生产接线缝：SwarmDeviceChannel 快照 → 批量上报）
    void report_channel_batch(
        const std::vector<std::pair<std::string, ChannelObservation>>& batch);

private:
    struct Entry {
        std::string id;
        std::string name;
        std::string state = "offline";  ///< online | offline
        std::string path;               ///< direct | relay | ""（断开无路径）
        std::int64_t last_seen = 0;     ///< 最近一次可达观察（epoch 秒）
        std::int64_t last_change_at = 0;  ///< 最近一次 state/path 翻转
        std::string detail;
        std::string endpoint;  ///< 台账对端 RPC 基址（空 = 未知，随行返回）
    };;

    /// 以配对台账为准增删状态行（新设备 offline 起步、已移除的删除）
    void sync_devices_locked();
    /// 应用一次观察：状态机四分支 + last_seen/last_change_at 纪律
    void apply_locked(const std::string& device_id,
                      const ChannelObservation& observation,
                      const std::string& name);
    /// 惰性超时清扫：在线设备 stale_seconds 无观察 → offline
    void sweep_locked(std::int64_t now);
    /// 状态行 → JSON（查询响应与探活响应共用一个形状）
    static nlohmann::json entry_to_json(const Entry& e, std::int64_t now);

    std::function<std::int64_t()> now_;
    int stale_seconds_;
    int probe_timeout_ms_;
    PairingService* pairing_ = nullptr;
    RpcProbe rpc_probe_;  ///< RPC 可达性探针缝（UI-D2D-001；可空）
    mutable std::mutex mutex_;
    std::map<std::string, Entry> entries_;  ///< 设备 id → 状态行
};

} // namespace falcon::daemon::rpc
