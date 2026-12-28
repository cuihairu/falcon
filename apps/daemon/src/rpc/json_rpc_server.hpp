#pragma once

#include <falcon/download_engine.hpp>
#include <falcon/connects/device_types.hpp>  // DeviceCapability（DDC-008b/008c 门）

#include "rpc_dispatch_result.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <set>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <variant>
#include <string>
#include <thread>
#include <vector>

namespace falcon::daemon {
    class TaskStorage;
}

namespace falcon::daemon::application {
    class DownloadTaskService;
    class TaskQueryService;
}

namespace falcon {
    class TrashStore;
    class TaskFileService;
}

namespace falcon::daemon::rpc {

class RpcEventBridge;
class StreamClientState;
class McpServer;
class BrowseService;
class PairingService;
class DeviceConnectionService;
class TransferService;
class RpcTransferTransport;
class AccountDeviceStore;
class SearchService;

struct JsonRpcServerConfig {
    uint16_t listen_port = 6800;
    std::string secret;
    bool allow_origin_all = false;
    std::string bind_address = "127.0.0.1";
    /// MCP Streamable HTTP 端点（/mcp，与 JSON-RPC 同端口同进程）
    bool mcp_enabled = false;
    /// Falcon 扩展通知 falcon.onProgress 的每任务推送节流间隔
    std::chrono::milliseconds progress_push_interval{1000};
    std::size_t max_connections = 32;
    std::chrono::milliseconds request_timeout{10000};
    std::chrono::milliseconds write_timeout{3000};
    std::size_t max_request_bytes = 16u << 20;
    std::size_t max_subscription_bytes = 256u << 10;
};

class JsonRpcServer {
public:
    using DispatchFailure = RpcDispatchFailure;
    using DispatchOutcome = RpcDispatchOutcome;

    struct HttpRequest;
    struct HttpResponse;

    explicit JsonRpcServer(falcon::DownloadEngine* engine,
                          JsonRpcServerConfig config,
                          TaskStorage* storage = nullptr);
    ~JsonRpcServer();

    JsonRpcServer(const JsonRpcServer&) = delete;
    JsonRpcServer& operator=(const JsonRpcServer&) = delete;

    bool start();
    void stop();
    struct ConnectionStats {
        std::size_t active, workers, rejected;
    };
    ConnectionStats connection_stats() const;

    uint16_t port() const noexcept { return config_.listen_port; }

    /// 注册进程级停机回调（falcon.daemon.shutdown / falcon.daemon.shutdown 触发）。
    /// 回调在 RPC 工作线程上执行，实现方需能从任意线程安全地请求停机。
    void set_shutdown_handler(std::function<void()> handler);

    /// 注册 falcon.swarm.status 处理器：返回 announcer 快照对象
    /// （§16.5）。回调在 RPC 工作线程执行；未注册时该方法报 -32603。
    void set_swarm_status_handler(std::function<nlohmann::json()> handler);

    /// 注册 falcon.swarm.setShare 处理器（enabled 已校验为布尔）。
    /// 未注册时该方法报 -32603。
    void set_swarm_share_handler(std::function<RpcDispatchOutcome(bool)> handler);

    /// 注入回收站（todo UI-DL-011）：daemon 所在机器的软删除暂存区。
    /// 未注入时 falcon.trash* 族方法报 -32603（无 sqlite/桌面侧未接入）。
    /// TrashStore 在 falcon_task_files 中持有自己的互斥，
    /// 目录与条目持久化由 store 自理；到期清理的触发节奏由 main 编排。
    void set_trash_store(falcon::TrashStore* store);

    /// 注入 Web 端目录浏览服务（todo NAS-011）：下载目录 + 已配置存储
    /// 的 falcon.listDir / falcon.listStorages / falcon.listStorageDir。
    /// 未注入时三方法报 -32603；生命周期由调用方管理（main 持有）。
    void set_browse_service(BrowseService* service);

    /// 注入 Web 端设备配对服务（todo NAS-012）：配对码会话 + 已配对
    /// 设备台账的 falcon.pair* 五方法。未注入时五方法报 -32603；
    /// 生命周期由调用方管理（main 持有）。
    void set_pairing_service(PairingService* service);

    /// 注入资源搜索服务（falcon.search）：drives ResourceSearchManager
    /// 薄封装。未注入时该方法报 -32603（search.enabled=false 或未配置
    /// engines.json）；生命周期由调用方管理（main 持有）。
    void set_search_service(SearchService* service);

    /// 注入设备连接状态服务（todo DDC-005a）：在线/直连/中继/断开的
    /// falcon.connectionStatus / falcon.connectionProbe / connectionCheck。
    /// 未注入时报 -32603；生命周期由调用方管理（main 持有）。
    void set_device_connection_service(DeviceConnectionService* service);

    /// 注入设备传送服务（todo DDC-005b）：提交/查询/取消的
    /// falcon.transferSubmit / transferStatus / transferCancel（台账单一
    /// 事实源）。未注入时三方法报 -32603；生命周期由调用方管理。
    void set_transfer_service(TransferService* service);

    /// 注入设备传送 RPC 帧泵传输（todo UI-D2D-001）：对端投来的
    /// falcon.transferFrame（hex 帧 + 发送侧自报基址）经此入站。未注入
    /// 时该方法报 -32603；生命周期由调用方管理（main 持有）。
    void set_transfer_transport(RpcTransferTransport* transport);

    /// 按设备能力门（todo DDC-008b/008c）：设岗后，任务管理面
    ///（Falcon 任务增删改查 + falcon.moveTask/renameTask/stopSeeding）
    /// 与存储浏览面（falcon.listDir/listStorages/listStorageDir）在
    /// token 闸门之后再查调用方设备授权。设备身份取 HTTP 头
    /// X-Falcon-Device（调用方自报；通道级强身份随 DDC-002b 接管——
    /// 与 DDC-008a 传送帧 from 同款过渡形态），WebSocket 会话以升级
    /// 握手请求的同一请求头为准。缺头/未获准同形拒绝（-32002）并记
    /// daemon 审计日志（方法 + 设备 id）。未列入家族的方法（版本/
    /// 统计/会话/停机、swarm/pair/transfer/trash/connection 与 MCP
    /// 翻译层）不受此门约束。不设 = 既有行为不变（授权面默认收起，
    /// daemon 生产接线随设备组管理面批开启）。回调在 RPC 线程调用，
    /// 须线程安全（DevicePermissionStore::check 满足）。
    void set_capability_gate(
        std::function<bool(const std::string& peer_id,
                           falcon::net::DeviceCapability capability)> gate);

    /// 强设备身份门（todo ACC-SRV-006，NAS-014 前置）：设岗后能力门
    /// 不再采信 `X-Falcon-Device` 自报值，头值必须是设备签名声明
    ///（`claim.<payload>.<sig>`，见 accountd device_claim_wire），由
    /// 账号服务验签（已绑定 + 一次性 nonce + Ed25519）后得到设备指纹，
    /// 指纹即能力门的设备 id。未持有效声明的请求在能力面内一律
    /// -32002 拒（缺头/旧自报值/验签失败同形）；能力门未设时本门
    /// 不介入（方法面无设备授权，恒无能力面方法）。回调在 RPC 线程
    /// 调用，须线程安全（可能触网，见 DeviceAttestationVerifier）。
    /// 返回验签后的调用者设备指纹；无效声明返回空串（不回 nullopt，
    /// 便于跨进程接线方只传字符串）
    using StrongIdentityVerifier =
        std::function<std::string(const std::string& claim_header)>;
    void set_strong_identity_verifier(StrongIdentityVerifier verifier);

    /// 本机已绑定设备表（ACC-SRV-006）：设岗后（且本表非空）强身份门
    /// 改走本表——验签得到 daemon id 后须在本表中才放行；强验签者同时
    /// 用于判 falcon.accountBind / accountUnbind / accountDevices（三方法
    /// 在 token 闸门内，任何设备凭签名声明可查/增/删，供 NAS 设备面板
    /// 自行登记）。生命周期由调用方管理（main 持有）。
    void set_account_device_store(AccountDeviceStore* store);

    /// 向所有 WebSocket 订阅者与 MCP SSE 订阅者广播一条 JSON-RPC 通知。
    /// params_json 必须是已序列化的 JSON 数组文本（如 `[{"gid":"..."}]`）；
    /// WS 走 TEXT 帧，SSE 走 `data: <信封>\n\n` 行（同一信封两种帧装）。
    void broadcast_notification(const std::string& method,
                                const std::string& params_json);

    /// 当前 WebSocket 订阅者数量（测试与监控用）
    std::size_t websocket_client_count();

    /// 当前 MCP SSE 订阅者数量（测试与监控用）
    std::size_t sse_client_count();

    /// 运行时热更新认证配置（SIGHUP 配置重载用），线程安全；
    /// 对后续到达的请求立即生效，已建立的 WebSocket 会话不受影响。
    void update_auth(std::string secret, bool allow_origin_all);

    /// Falcon/system 方法分发（原 handle_jsonrpc 内联 lambda 提取），
    /// MCP tools/call 翻译层复用同一方法面。params 为 JSON-RPC 形状
    ///（token 剥离后原样进入各 handler，形状随方法而定）；返回
    /// result 或 DispatchFailure 形状的业务错误。
    DispatchOutcome dispatch_rpc(const std::string& method, nlohmann::json params);
    /// 强验签者快照（持锁拷贝；空 = 未设岗）
    StrongIdentityVerifier strong_identity_verifier();

private:
    /// auth 配置的带锁读取（会被配置重载并发更新，禁止直读 config_）
    std::string auth_secret() const;
    bool auth_allow_origin_all() const;

    void accept_loop();
    void worker_loop();
    void handle_connection(int client_fd);

    HttpResponse handle_http_request(const HttpRequest& req);
    /// peer_device = 调用方设备 id（HTTP 取 X-Falcon-Device 头、WS 取
    /// 升级握手请求头；空 = 调用方未自报身份）。能力门设岗时用。
    HttpResponse handle_jsonrpc(const std::string& body,
                                const std::string& peer_device = {});

    /// GET 请求是否为 WebSocket 升级（Upgrade: websocket + Sec-WebSocket-Key）
    bool is_websocket_upgrade(const HttpRequest& req) const;
    /// 完成 RFC 6455 握手并进入会话循环，直到对端关闭或服务器停止。
    void handle_websocket(int client_fd, const HttpRequest& req);
    /// 向单个已注册的 WebSocket 连接发送一帧（串行化于该连接的写互斥）
    bool ws_send_frame(int client_fd, std::uint8_t opcode,
                       const std::string& payload);
    /// GET /mcp：MCP SSE 通知流。先经 McpServer::validate_sse_request
    /// 准入（403/401/404 错误形状照常回发），通过后写流式响应头并
    /// 注册进 sse_clients_，阻塞等对端断开或服务器停止。
    void handle_mcp_sse(int client_fd, const HttpRequest& req);

    falcon::DownloadEngine* engine_ = nullptr;
    TaskStorage* storage_ = nullptr;
    std::unique_ptr<falcon::daemon::application::DownloadTaskService> task_service_;
    std::unique_ptr<falcon::daemon::application::TaskQueryService> task_query_service_;
    std::unique_ptr<falcon::TaskFileService> task_files_;
    JsonRpcServerConfig config_;
    // 认证配置的运行时视图（update_auth 热更目标；启动值来自 config_）
    mutable std::mutex auth_mutex_;
    std::string auth_secret_;
    bool auth_allow_origin_all_ = false;
    std::function<void()> shutdown_handler_;
    std::function<nlohmann::json()> swarm_status_handler_;
    std::function<RpcDispatchOutcome(bool)> swarm_share_handler_;
    // 按设备能力门（DDC-008b/008c；set_capability_gate 注入目标）
    mutable std::mutex capability_gate_mutex_;
    std::function<bool(const std::string&, falcon::net::DeviceCapability)>
        capability_gate_;
    // 强设备身份门（ACC-SRV-006；set_strong_identity_verifier 注入目标）
    mutable std::mutex strong_identity_mutex_;
    StrongIdentityVerifier strong_identity_verifier_;
    // 本机已绑定设备表（验签通过后仍须在此表）。设岗 + 本表非空 =
    // 强身份门的「本机设备表」模式：强验签识别调用方，能力面按本表
    // 放行（同一强验签者判 falcon.accountBind/Unbind/Devices）
    AccountDeviceStore* account_devices_ = nullptr;
    BrowseService* browse_service_ = nullptr;
    PairingService* pairing_service_ = nullptr;
    SearchService* search_service_ = nullptr;
    DeviceConnectionService* device_connection_service_ = nullptr;
    TransferService* transfer_service_ = nullptr;
    RpcTransferTransport* transfer_transport_ = nullptr;
    std::string session_id_;

    std::atomic<bool> stop_requested_{false};
    std::thread accept_thread_;
    mutable std::mutex worker_threads_mutex_;
    std::condition_variable connection_ready_;
    std::set<int> connections_; // Includes incomplete requests and upgrades.
    std::deque<int> pending_connections_;
    std::size_t rejected_connections_ = 0;
    std::vector<std::thread> worker_threads_;

    // 订阅者注册表（WS 与 MCP SSE 各一张，同一状态形状）：fd → 每连接
    // 有界通知队列。广播线程与连接线程共享；持 shared_ptr 使广播快照在连接
    // 注销后仍可安全完成发送。
    std::mutex ws_clients_mutex_;
    std::map<int, std::shared_ptr<StreamClientState>> ws_clients_;

    // MCP SSE 订阅者（GET /mcp 通知流）；生命周期纪律与 WS 一致：
    // 队列溢出由会话线程断开，注销后由工作线程关闭套接字。
    std::mutex sse_clients_mutex_;
    std::map<int, std::shared_ptr<StreamClientState>> sse_clients_;

    // 引擎事件 → 通知广播桥（生命周期与 server 一致；start/stop 时挂接）
    std::unique_ptr<RpcEventBridge> event_bridge_;

    // MCP Streamable HTTP 端点协议层（/mcp 路由；config_.mcp_enabled 门控）
    std::unique_ptr<McpServer> mcp_;

    int listen_fd_ = -1;
};

} // namespace falcon::daemon::rpc
