#pragma once

/**
 * @file pairing_service.hpp
 * @brief NAS Web 端设备配对服务（todo NAS-012）
 *
 * daemon 侧的配对会话状态机 + 已配对设备台账，供 Web 控制台
 * 「发起配对 → 出示配对码 → 对端确认 → 设备入册」流程使用。全部入口
 * 走既有 /jsonrpc token 闸门（falcon.pairStart / falcon.pairStatus /
 * falcon.pairConfirm / falcon.pairCancel / falcon.pairRemoveDevice）。
 *
 * 职责边界（docs/design/device-direct-connection.md §5-§6）：本服务管
 * 会话与台账这两段「真实状态」——配对码生成/校验、有效期、确认入册、
 * 移除、持久化。DDC-005 起真实协议面（SPAKE2 密钥确认 + Ed25519 身份
 * 交换，falcon::net::PairingExchange）在本服务驱动：pairStart 生成码并
 * 挂起应答侧交换，pairExchange 泵协议帧，完成入册的设备身份取自**验签
 * 通过的对端公钥**（而非 NAS 本地流的 params 明文）。falcon.pairConfirm
 * 保留为 NAS Web 本地流（无协议面），两条入册路径并存。
 *
 * 线程安全：RPC 工作线程并发调用，全部入口一把互斥。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include <nlohmann/json.hpp>

#include "rpc_dispatch_result.hpp"

#include <falcon/connects/identity.hpp>
#include <falcon/connects/pairing.hpp>
#include "falcon/protocols/net/pairing_protocol.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {

/// 已入册的对端设备（持久化于配置目录 falcon-pairing.json）
struct PairedDevice {
    std::string id;         ///< 对端设备标识（对端携带；缺省现场生成）
    std::string name;       ///< 显示名（如「书房笔记本」）
    std::int64_t paired_at = 0;  ///< 入册时刻（epoch 秒）
    /// 对端 daemon RPC 基址（host:port 或完整 URL；DDC-003a 信令候选
    /// 交换落地前的临时寻址：发起侧存 pairEnter 拨过的基址，应答侧存
    /// pairExchange 帧调用自报的基址）。空 = 未知（旧台账/未带自报），
    /// 传送/在线探活的 UI 按此如实降级
    std::string endpoint;
};

class PairingService {
public:
    /// @param store_path 已配对设备台账文件路径（父目录不存在则创建）
    /// @param session_ttl_seconds 配对会话有效期（秒）
    /// @param now epoch 秒时钟源（测试注入驱动过期路径；缺省系统时钟）
    explicit PairingService(
        std::string store_path,
        int session_ttl_seconds = 300,
        std::function<std::int64_t()> now = {});
    ~PairingService();

    PairingService(const PairingService&) = delete;
    PairingService& operator=(const PairingService&) = delete;

    /// 发起配对：生成新配对码（取代旧会话）。返回
    /// {code, expires_at, ttl_seconds}
    RpcDispatchOutcome start_pairing(const nlohmann::json& params);

    /// 配对状态：{session: null | {code, expires_at, remaining_seconds,
    /// state}, devices: [...]}
    nlohmann::json pair_status(const nlohmann::json& params);

    /// 对端确认：params[0]=配对码、params[1]=设备名、params[2]=设备 id
    /// （可空，缺省现场生成）。码不符 / 会话缺失或过期分别报
    /// -32000 清晰错误；成功入册并持久化，重复 id 视为改名更新。
    RpcDispatchOutcome confirm_pairing(const nlohmann::json& params);

    /// DDC-005 协议帧泵：params[0]=对端（发起侧）投来的一个 hex 帧、
    /// params[1]=发起侧自报 RPC 基址（可空；完成入册时存入台账，
    /// UI-D2D-001 临时寻址——身份仍取验签公钥，自报基址只作寻址）。
    /// 码窗准入先行（未签发/已消费/过期/锁定各回 -32000 清晰原因），
    /// 然后喂给应答侧交换。成功返回 {frames, state}，state ∈
    /// pending | confirmed；失败由 RpcDispatchFailure 表达，终态原因仍
    /// 通过 pairStatus 暴露。完成 = 对端身份验签通过，以对端公钥入册
    ///（可复制的真实身份，非调用方自报名）。
    RpcDispatchOutcome pair_exchange(const nlohmann::json& params);

    /// DDC-004a 发起侧泵缝：把一帧投给对端 daemon 的 falcon.pairExchange。
    /// 输入 = 对端 RPC 基址 + hex 帧；返回对端 result 形状
    ///（成功的 {frames, state}）或 typed RPC failure（传输/业务失败）。
    /// 生产实现 = JsonRpcClient（main 接线；pairExchange 免
    /// token，授权 = 一次性码知识 + 码窗锁定）；测试注入回环假泵。
    using PairPump = std::function<RpcDispatchOutcome(
        const std::string& base_url, const std::string& frame_hex)>;

    /// 注入泵缝（pairEnter 前必须就位；未注入报 -32000）
    void set_pair_pump(PairPump pump);

    /// DDC-004a 发起侧：params[0]=对端展示的手输码、params[1]=对端
    /// daemon RPC 基址。本端跑 PairingExchange::initiator，帧经泵缝投到
    /// 对端 falcon.pairExchange 直到双方终局。完成 = 双向入册（对端在
    /// 应答侧已注册本端公钥，本端在此注册对端公钥）+ 对端码窗被消费。
    /// 返回 {state: "completed", device: {...}}；对端拒码 / 确认失败 /
    /// 对端断泵各回 -32000 机器可读原因。本端无码窗（码由对端签发），
    /// 失败不计本端板。
    RpcDispatchOutcome pair_enter(const nlohmann::json& params);

    /// 取消当前会话（幂等成功）
    nlohmann::json cancel_pairing(const nlohmann::json& params);

    /// 移除已配对设备：params[0]=设备 id；未知 id 报 -32000
    RpcDispatchOutcome remove_device(const nlohmann::json& params);

    /// 台账快照（锁内拷贝）：连接状态服务的设备清单数据源（DDC-005a）
    std::vector<PairedDevice> devices() const;

private:
    struct Session {
        std::string code;            ///< FLCN-XXXXX-XXXXX（无歧义字符表）
        std::int64_t created_at = 0;
        std::int64_t expires_at = 0;
        bool confirmed = false;
        /// DLC-107b: connects responder state machine (code = shared secret).
        std::unique_ptr<falcon::connects::PairingResponder> responder;
        std::string last_error;
    };

    /// 会话存在且未过期时返回非空（过期即刻作废，惰性清扫）
    Session* live_session_locked();

    /// 台账 upsert（同 id 改名更新）；调用方持锁；返回台账内现值
    const PairedDevice& upsert_device_locked(const PairedDevice& device);

    void load();
    void save_locked();
    /// 本端 Ed25519 配对身份：优先硬件派生（device_id）；硬件缺失
    ///（VM/容器）回落台账文件里的随机种子，落盘保证重启稳定
    void resolve_identity_locked();
public:
    /// The resolved device identity (test seam; DLC-107a restart-stability).
    [[nodiscard]] falcon::net::PairingIdentityKey identity_key() const {
        return identity_;
    }
private:

    std::string store_path_;
    int ttl_seconds_;
    std::function<std::int64_t()> now_;
    falcon::net::PairingCodeBoard board_;  ///< 码窗策略（准入/消费/计次）
    mutable std::mutex mutex_;  ///< mutable：const 快照入口（devices()）同锁
    std::vector<PairedDevice> devices_;
    std::unique_ptr<Session> session_;
    falcon::net::PairingIdentityKey identity_;
    std::string identity_path_;  ///< connects identity file (restart-stable)
    PairPump pump_;                  ///< 发起侧泵缝（DDC-004a；空 = 未接线）
};

/// 生成 FLCN-XXXXX-XXXXX 配对码（字符表剔除 0/O/1/I/L 歧义字符）
std::string make_pairing_code();

/// 归一化配对码输入：大写 + 去除非字母数字（容忍小写/漏杠/带空格输入）
std::string normalize_pairing_code(const std::string& input);

} // namespace falcon::daemon::rpc
