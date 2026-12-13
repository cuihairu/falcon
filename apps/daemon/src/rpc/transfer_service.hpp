#pragma once

#include "rpc_dispatch_result.hpp"

/**
 * @file transfer_service.hpp
 * @brief daemon 设备传送服务（todo DDC-005b）
 *
 * 无 Qt 的传送引擎 + 台账，同一份记录同时供给 falcon.transferSubmit /
 * transferStatus / transferCancel（界面同一数据源：桌面通过 RPC 读这
 * 份台账，不再各记一本）。线协议沿用 docs/design/device-transfer.md §4：
 * 帧 = u32be 总长 | u8 type | JSON body | raw payload，OFFER(0x01)/
 * ACCEPT(0x02)/REFUSE(0x03)/CHUNK(0x04)/ACK(0x05)/DONE(0x06)/
 * RESULT(0x07)，停等节流（一 CHUNK 一 ACK），SHA-256 终验，接收侧
 * `<name>.part` 增量落盘 + 校验通过后原子改名。
 *
 * 传输面是缝（TransferTransport）：生产实现 = DDC 设备通道（与
 * SwarmDeviceChannel 的实际发送路径同纪律，DDC-002b/003a 落地后接线；
 * 未绑定前 submit 报 -32000）；测试/同机演示 = 回环对接
 *（wire_loopback_transport，两服务各一条，帧经对方入站队列投递）。
 *
 * 线程模型：引擎状态全部由唯一 worker 线程触碰（submit/cancel 经控制
 * 队列进入 worker）；台账 map 由独立互斥保护，RPC 线程只做快照读。
 * 看门狗 = 每次发出帧后刷新截止时刻，worker 空转醒来惰性检查。
 *
 * Channel-safety notes (DDC-005b "OFFER stall" fix, 2026-12-04):
 * - The transport seam reports delivery (send -> bool); any frame that
 *   cannot go out fails the affected transfer immediately instead of
 *   idling until the watchdog. Oversized CHUNK frames used to be killed
 *   server-side by the relay (badframe session teardown, 256 KiB DATA
 *   cap) or dropped by the UDP datagram limit, which stalled the transfer.
 * - Both sides watchdog: the receiver sweeps its .part file and ledger row
 *   if the sender goes silent (the row used to stay "sending" forever).
 * - Chunk/frame caps are enforced at submit time; see Config::chunk_size
 *   and Config::max_frame_bytes for the per-path arithmetic.
 *
 * 台账纯内存（进行中的传送是瞬时事实；桌面 UI-SEND-006 的历史台账
 * 仍是桌面侧的），daemon 重启清空。
 *
 * @author Falcon Team
 * @date 2026-12-04
 */

#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace falcon::daemon::rpc {

/// 传送台账行（send/receive 共用一个形状）
struct TransferRecord {
    std::string id;           ///< 传送 id（发起方预生成，两端同 id 对账）
    std::string device_id;    ///< 对端设备 id（台账键 = 对端公钥 hex）
    std::string direction;    ///< send | receive
    std::string name;         ///< 传输用文件名（basename）
    std::string local_path;   ///< 发送方源路径 / 接收方最终落盘路径
    std::uint64_t size = 0;       ///< 总字节
    std::string sha256;           ///< 64 位小写 hex（发送方预计算）
    std::string status;       ///< queued|sending|done|failed|refused|canceled
    std::uint64_t transferred = 0;  ///< 已确认字节（ACK 口径 / 接收已落盘）
    std::int64_t created_at = 0;
    std::int64_t updated_at = 0;
    std::string reason;       ///< refused/failed 的机器可读原因（可空）
};

/// Frame transport seam: `send` is called by this service's worker thread
/// (implementations must be thread-safe) and must return false when the
/// frame did NOT go out (channel dead, rejected by the peer transport,
/// datagram too large for the path). The engine treats false as an
/// immediate transfer failure — the pre-fix seam returned void, so an
/// oversized CHUNK that the relay silently killed left the sender waiting
/// for an ACK that never came (the DDC-005b "OFFER stall").
/// `deliver` is injected by the receiving side (peer frame arrives →
/// TransferService::enqueue_inbound).
struct TransferTransport {
    std::function<bool(const std::vector<std::uint8_t>&)> send;
    std::function<void(const std::vector<std::uint8_t>&)> deliver;
};

/// 回环对接：a.send → b.deliver、b.send → a.deliver（测试/同机演示）
void wire_loopback_transport(TransferTransport& a, TransferTransport& b);

/// 帧编解码（设计 §4 形状；总长含 type 字节 + body + payload）
std::vector<std::uint8_t> make_transfer_frame(std::uint8_t type,
                                              const nlohmann::json& body,
                                              const std::vector<std::uint8_t>& payload = {});
bool parse_transfer_frame(const std::vector<std::uint8_t>& frame,
                          std::uint8_t& type, nlohmann::json& body,
                          std::vector<std::uint8_t>& payload);

class TransferService {
public:
    struct Config {
        /// CHUNK payload cap. Must fit the transport frame budget (see
        /// max_frame_bytes): the wire paths of the DDC chain cap frames hard
        /// — relay DATA payloads at 256 KiB (including the 16-byte GCM tag)
        /// and direct UDP datagrams at 65507 bytes (IPv4 payload max,
        /// including the 8-byte counter + 16-byte tag the channel seals on).
        /// 48 KiB keeps 5 + ~256-byte JSON body + payload well under the
        /// tighter UDP bound, so the same default is safe on both paths.
        std::uint64_t chunk_size = 49152;
        std::uint64_t max_file_size = 2ull << 30; ///< OFFER 尺寸门（2 GiB）
        int watchdog_seconds = 30;                ///< 等帧截止（秒）
        std::string save_dir;                     ///< 接收目录（.part + 原子改名）
        bool auto_accept = true;                  ///< OFFER 自动接受策略
        /// Whole-frame budget in bytes (u32be length + type + JSON body +
        /// payload) the bound transport can carry for one send. Default is
        /// the UDP datagram bound (65507), the tighter of the two DDC paths;
        /// relay-only deployments may raise it to 262128 (256 KiB cap minus
        /// the GCM tag). submit_transfer refuses configurations whose
        /// chunk_size cannot fit, instead of stalling mid-transfer.
        std::uint64_t max_frame_bytes = 65507;
        std::function<std::int64_t()> now = {};   ///< epoch 秒时钟源
    };

    TransferService();  // 缺省配置（嵌套聚合不能作缺省实参——GCC 拒绝）
    explicit TransferService(Config config);
    ~TransferService();

    TransferService(const TransferService&) = delete;
    TransferService& operator=(const TransferService&) = delete;

    /// 绑定传输缝（必须在 submit 之前；未绑定时 submit 报 -32000）
    void bind_transport(TransferTransport* transport);

    /// UI-D2D-001 路由缝：submit 落账即回调 (id, device_id)。send 缝不
    /// 携带设备上下文（DDC-005b 设计），RPC 帧泵 transport 借本回调登记
    /// transfer id → 对端 endpoint 出站路由；空 observer 合法
    void set_submit_observer(std::function<void(const std::string& id,
                                                const std::string& device_id)>
                                 observer);

    /// 入站授权门（DDC-008a）：接收侧处理 OFFER 前以发送方设备 id 查询
    /// （帧 `from` 字段，发送方自报；通道级身份绑定随 DDC-002b 接管）。
    /// false → REFUSE(reason="unauthorized")，落账/落盘之前拒绝；撤权后
    /// 的新请求同形被拒。不设 = 既有行为不变（授权面默认收起，daemon
    /// 生产接线随设备组管理面批开启）。回调在 worker 线程调用，须线程
    /// 安全（DevicePermissionStore::check 满足）
    void set_inbound_authorizer(
        std::function<bool(const std::string& peer_id)> auth);

    /// falcon.transferSubmit：params[0]=对端设备 id、params[1]=本地文件
    /// 路径。预生成 id、登记台账（queued）、控制队列交给 worker（哈希 +
    /// OFFER 在 worker 上做，不占 RPC 线程）。路径不是常规文件报 -32000。
    RpcDispatchOutcome submit_transfer(const nlohmann::json& params);

    /// falcon.transferStatus：params[0] 可选传送 id 过滤。返回
    /// {transfers: [...], summary: {active, done, failed}}；未知 id -32000。
    RpcDispatchOutcome transfer_status(const nlohmann::json& params);

    /// falcon.transferCancel：params[0]=传送 id。终态行不可取消（-32000）；
    /// 发送侧停发、接收侧删 .part 并回 RESULT(canceled)。
    RpcDispatchOutcome cancel_transfer(const nlohmann::json& params);

    /// 入站帧投递口（TransferTransport::deliver 的注入目标；线程安全）
    void enqueue_inbound(const std::vector<std::uint8_t>& frame);

    /// 台账快照（测试与监控用）
    std::vector<TransferRecord> records_snapshot() const;

    /// 单行快照（找不到返回 false）
    bool record_snapshot(const std::string& id, TransferRecord& out) const;

private:
    struct Control {
        enum class Kind { kStartSend, kCancel };
        Kind kind;
        std::string id;
        std::string device_id;
        std::string path;
        std::string name;
    };

    /// 引擎进行态（发送/接收侧状态机 + 文件句柄）——worker 独占，pimpl
    /// 收进 cpp：ifstream 不可复制，头文件保持轻
    struct Engine;
    std::unique_ptr<Engine> engine_;

    void run_worker();
    void handle_frame(const std::vector<std::uint8_t>& frame);
    void handle_control(const Control& c);
    // 帧状态机分派（OFFER/CHUNK/DONE = 接收侧；ACCEPT/REFUSE/ACK/RESULT =
    // 发送侧；send_next_chunk 停等推进）
    void handle_offer(const nlohmann::json& body);
    void handle_accept(const nlohmann::json& body);
    void handle_refuse(const nlohmann::json& body);
    void handle_ack(const nlohmann::json& body);
    void handle_chunk(const nlohmann::json& body,
                      const std::vector<std::uint8_t>& payload);
    void handle_done(const nlohmann::json& body);
    void handle_result(const nlohmann::json& body);
    void send_next_chunk(const std::string& id);
    /// Deliver one frame through the bound transport; false = not delivered
    /// (missing seam or the transport refused it). Callers fail the affected
    /// transfer immediately instead of waiting out the watchdog.
    bool send_frame(const std::vector<std::uint8_t>& frame);
    void update_record(const std::string& id,
                       const std::function<void(TransferRecord&)>& mutate);
    std::int64_t clock_now() const;

    Config config_;
    TransferTransport* transport_ = nullptr;
    std::function<void(const std::string&, const std::string&)>
        submit_observer_;  ///< UI-D2D-001 路由登记缝（可空）
    mutable std::mutex authorizer_mutex_;
    std::function<bool(const std::string&)>
        inbound_authorizer_;  ///< DDC-008a 入站授权门（可空 = 不设防）

    mutable std::mutex records_mutex_;
    std::map<std::string, TransferRecord> records_;

    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<std::vector<std::uint8_t>> inbound_;
    std::deque<Control> controls_;
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

} // namespace falcon::daemon::rpc
