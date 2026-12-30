#include "json_rpc_server.hpp"
#include "application/download_task_service.hpp"
#include "application/task_file_repository.hpp"

#include "json_rpc_server_detail.hpp"

#include "rpc/account_device_store.hpp"
#include "rpc/mcp_server.hpp"
#include "rpc/web_console_assets.hpp"
#include "rpc/websocket_frame.hpp"
#include <rpc/progress_notification_codec.hpp>

#ifdef FALCON_HAS_SQLITE3
#include "storage/task_storage.hpp"
#endif

#include <falcon/detail/injection.hpp>
#include <falcon/download_options.hpp>
#include <falcon/download_task.hpp>
#include <falcon/logger.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <limits>
#include <optional>
#include <random>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace falcon::daemon::rpc {
namespace {

using json = nlohmann::json;

#ifdef _WIN32
using socket_len_t = int;
using recv_send_size_t = int;
static int socket_close(int fd) { return ::closesocket(static_cast<SOCKET>(fd)); }
static int socket_shutdown(int fd) { return ::shutdown(static_cast<SOCKET>(fd), SD_BOTH); }
static void ensure_winsock_started() {
    static std::once_flag once;
    std::call_once(once, []() {
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
    });
}
#else
using socket_len_t = socklen_t;
using recv_send_size_t = ssize_t;
static int socket_close(int fd) { return ::close(fd); }
static int socket_shutdown(int fd) { return ::shutdown(fd, SHUT_RDWR); }
static void ensure_winsock_started() {}
#endif

using Clock = std::chrono::steady_clock;

static bool make_nonblocking(int fd) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(static_cast<SOCKET>(fd), FIONBIO, &mode) == 0;
#else
#ifdef SO_NOSIGPIPE
    const int on = 1;
    if (::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on)) != 0) return false;
#endif
    const int flags = ::fcntl(fd, F_GETFL);
    return flags >= 0 && ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

static bool retry_io() {
#ifdef _WIN32
    const auto error = WSAGetLastError();
    return error == WSAEWOULDBLOCK || error == WSAEINTR;
#else
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINTR;
#endif
}

// Nonblocking I/O plus one absolute deadline per request/response prevents
// a peer from extending its slot indefinitely by dripping individual bytes.
static int wait_socket(int fd, bool write, int timeout_ms) {
#ifdef _WIN32
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(static_cast<SOCKET>(fd), &fds);
    timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    return ::select(0, write ? nullptr : &fds, write ? &fds : nullptr, nullptr, &tv);
#else
    pollfd item{fd, static_cast<short>(write ? POLLOUT : POLLIN), 0};
    return ::poll(&item, 1, timeout_ms);
#endif
}

static bool wait_until_ready(int fd, bool write, Clock::time_point deadline,
                             const std::atomic<bool>* stop_flag = nullptr) {
    while (Clock::now() < deadline) {
        if (stop_flag != nullptr && stop_flag->load()) {
            return false;
        }
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        const int n = wait_socket(fd, write, static_cast<int>(
            std::clamp<std::int64_t>(ms, 1, 100)));
        if (n > 0) return true;
        if (n < 0 && !retry_io()) return false;
    }
    return false;
}

static bool send_all(int fd, const std::string& data, std::chrono::milliseconds timeout,
                     const std::atomic<bool>* stop_flag = nullptr) {
    const auto deadline = Clock::now() + timeout;
    std::size_t off = 0;
    while (off < data.size()) {
        if (!wait_until_ready(fd, true, deadline, stop_flag)) return false;
        const int length = static_cast<int>(std::min<std::size_t>(data.size() - off, 65536));
#ifdef MSG_NOSIGNAL
        const auto n = ::send(fd, data.data() + off, length, MSG_NOSIGNAL);
#else
        const auto n = ::send(fd, data.data() + off, length, 0);
#endif
        if (n < 0 && retry_io()) continue;
        if (n <= 0) return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}

static std::optional<std::size_t> parse_content_length(const std::unordered_map<std::string, std::string>& headers) {
    auto it = headers.find("content-length");
    if (it == headers.end()) return std::nullopt;
    try {
        return static_cast<std::size_t>(std::stoull(it->second));
    } catch (...) {
        return std::nullopt;
    }
}

// ---------------------------------------------------------------------------
// WebSocket subscriber state and event bridge
// ---------------------------------------------------------------------------

} // namespace

// Only the session worker touches its socket. Publishers enqueue immutable
// frames, so a stale broadcast snapshot can never write to a reused descriptor.
class StreamClientState {
public:
    explicit StreamClientState(std::size_t limit) : limit_(limit) {}

    void enqueue(const std::shared_ptr<const std::string>& bytes) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (overflow_) return;
        if (bytes->size() > limit_ - queued_ || outbox_.size() >= 1024) {
            overflow_ = true;
            return;
        }
        outbox_.push_back(bytes);
        queued_ += bytes->size();
    }

    bool flush(int fd, std::chrono::milliseconds timeout) {
        // Bound one turn so traffic in the other direction keeps flowing.
        for (int count = 0; count < 32; ++count) {
            std::shared_ptr<const std::string> item;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (overflow_) return false;
                if (outbox_.empty()) return true;
                item = std::move(outbox_.front());
                queued_ -= item->size();
                outbox_.pop_front();
            }
            if (!send_all(fd, *item, timeout)) return false;
        }
        return true;
    }

private:
    std::mutex mutex_;
    std::size_t limit_, queued_ = 0;
    bool overflow_ = false;
    std::deque<std::shared_ptr<const std::string>> outbox_;
};

namespace {

/// Notifications carry the task GID and a progress snapshot.
static json notification_entry(const falcon::TaskSnapshot& task) {
    json entry;
    entry["gid"] = detail::task_id_to_gid(task.key.task_id);
    entry["status"] = detail::rpc_status_from_task(task);
    entry["totalLength"] = std::to_string(task.total_bytes);
    entry["completedLength"] = std::to_string(task.downloaded_bytes);
    entry["downloadSpeed"] = std::to_string(task.speed);
    return entry;
}

} // namespace

// Bridge engine events to WebSocket JSON-RPC notifications.
// Callbacks arrive on the EventDispatcher thread; after detach() (shutdown) all events are dropped,
// using the same mutex + null-check pattern as TaskStorageListener.
// The engine pointer has the same lifetime as the server (immutable after construction), so no mutex is needed.
class RpcEventBridge final : public falcon::IEventListener {
public:
    RpcEventBridge(JsonRpcServer* server, falcon::DownloadEngine* engine)
        : server_(server), engine_(engine) {}

    void attach(JsonRpcServer* server) {
        std::lock_guard<std::mutex> lock(mutex_);
        server_ = server;
        last_progress_push_.clear();
    }

    void detach() {
        std::lock_guard<std::mutex> lock(mutex_);
        server_ = nullptr;
        last_progress_push_.clear();
    }

    void set_progress_interval(std::chrono::milliseconds interval) {
        std::lock_guard<std::mutex> lock(mutex_);
        progress_interval_ = interval;
    }

    void on_status_changed(falcon::TaskId task_id, falcon::TaskStatus old_status,
                           falcon::TaskStatus new_status) override {
        const char* method = nullptr;
        switch (new_status) {
            case falcon::TaskStatus::Downloading:
                // Download actually started (including resume from Paused); Preparing counts as active but not Start
                if (old_status == falcon::TaskStatus::Pending ||
                    old_status == falcon::TaskStatus::Preparing ||
                    old_status == falcon::TaskStatus::Paused) {
                    method = "falcon.task.started";
                }
                break;
            case falcon::TaskStatus::Paused:
                method = "falcon.task.paused";
                break;
            case falcon::TaskStatus::Completed:
                method = "falcon.task.completed";
                break;
            case falcon::TaskStatus::Failed:
                method = "falcon.task.failed";
                break;
            case falcon::TaskStatus::Cancelled:
                method = "falcon.task.cancelled";
                break;
            default:
                break;
        }
        if (!method) return;

        // Progress snapshot comes from live engine state; the task may already be removed (degrading to gid only)
        json params = json::array();
        if (auto task = engine_->get_task(task_id)) {
            params.push_back(notification_entry(task->snapshot(engine_->node_id())));
        } else {
            params.push_back(json{{"gid", detail::task_id_to_gid(task_id)}});
        }

        JsonRpcServer* server = server_ptr();
        if (!server) return;
        server->broadcast_notification(method, params.dump());
    }

    void on_progress(const falcon::ProgressInfo& info) override {
        if (info.task_id == falcon::INVALID_TASK_ID) return;

        const auto now = std::chrono::steady_clock::now();
        JsonRpcServer* server = nullptr;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!server_) return;
            // Progress is pushed with per-task throttling.
            auto [it, inserted] =
                last_progress_push_.try_emplace(info.task_id, now);
            if (!inserted) {
                if (now - it->second < progress_interval_) return;
                it->second = now;
            }
            server = server_;
        }

        falcon::daemon::rpc::TaskProgressNotification notification;
        notification.task_id = detail::task_id_to_gid(info.task_id);
        if (auto task = engine_->get_task(info.task_id)) {
            notification.state = detail::rpc_status_from_task(
                task->snapshot(engine_->node_id()));
        }
        notification.progress = info.progress;
        notification.total_bytes = info.total_bytes;
        notification.completed_bytes = info.downloaded_bytes;
        notification.download_bytes_per_second = info.speed;
        auto params =
            falcon::daemon::rpc::encode_progress_notification_params(notification);
        server->broadcast_notification("falcon.onProgress", params.dump());
    }

private:
    JsonRpcServer* server_ptr() {
        std::lock_guard<std::mutex> lock(mutex_);
        return server_;
    }

    std::mutex mutex_;
    JsonRpcServer* server_ = nullptr; // Guarded by mutex_
    falcon::DownloadEngine* engine_ = nullptr;
    std::chrono::milliseconds progress_interval_{1000};
    std::unordered_map<falcon::TaskId, std::chrono::steady_clock::time_point>
        last_progress_push_;
};

JsonRpcServer::~JsonRpcServer() {
    stop();
}

struct JsonRpcServer::HttpRequest {
    std::string method;
    std::string path;
    std::unordered_map<std::string, std::string> headers;
    std::string body;
};

struct JsonRpcServer::HttpResponse {
    int status_code = 200;
    std::string status_text = "OK";
    std::unordered_map<std::string, std::string> headers;
    std::string body;
};

// Constructor/destructor defined after RpcEventBridge (unique_ptr member needs a complete type)
JsonRpcServer::JsonRpcServer(falcon::DownloadEngine* engine,
                               JsonRpcServerConfig config,
                               TaskStorage* storage)
    : engine_(engine),
      storage_(storage),
      task_service_(engine ? std::make_unique<falcon::daemon::application::DownloadTaskService>(
                                *engine, storage)
                          : nullptr),
      task_query_service_(engine ? std::make_unique<falcon::daemon::application::TaskQueryService>(
                                      *engine, storage)
                                : nullptr),
      task_files_(engine ? std::make_unique<falcon::TaskFileService>(
          *engine, application::make_file_repository(*engine, storage)) : nullptr),
      config_(config),
      auth_secret_(config.secret),
      auth_allow_origin_all_(config.allow_origin_all),
      mcp_(std::make_unique<McpServer>()) {
    // config_ is a startup snapshot only (listen address/port and other non-hot-reloadable fields);
    // secret/allow_origin_all are hot-reloaded by update_auth; always read via locked accessors
}

void JsonRpcServer::set_shutdown_handler(std::function<void()> handler) {
    shutdown_handler_ = std::move(handler);
}

void JsonRpcServer::set_swarm_status_handler(
    std::function<nlohmann::json()> handler) {
    swarm_status_handler_ = std::move(handler);
}

void JsonRpcServer::set_swarm_share_handler(
    std::function<RpcDispatchOutcome(bool)> handler) {
    swarm_share_handler_ = std::move(handler);
}

void JsonRpcServer::set_trash_store(falcon::TrashStore* store) {
    if (task_files_) task_files_->set_trash_store(store);
}

void JsonRpcServer::set_browse_service(BrowseService* service) {
    browse_service_ = service;
}

void JsonRpcServer::set_pairing_service(PairingService* service) {
    pairing_service_ = service;
}

void JsonRpcServer::set_search_service(SearchService* service) {
    search_service_ = service;
}

void JsonRpcServer::set_device_connection_service(
    DeviceConnectionService* service) {
    device_connection_service_ = service;
}

void JsonRpcServer::set_transfer_service(TransferService* service) {
    transfer_service_ = service;
}

void JsonRpcServer::set_capability_gate(
    std::function<bool(const std::string&, falcon::net::DeviceCapability)> gate) {
    std::lock_guard<std::mutex> lock(capability_gate_mutex_);
    capability_gate_ = std::move(gate);
}

void JsonRpcServer::set_strong_identity_verifier(
    StrongIdentityVerifier verifier) {
    std::lock_guard<std::mutex> lock(strong_identity_mutex_);
    strong_identity_verifier_ = std::move(verifier);
}

JsonRpcServer::StrongIdentityVerifier JsonRpcServer::strong_identity_verifier() {
    std::lock_guard<std::mutex> lock(strong_identity_mutex_);
    return strong_identity_verifier_;
}

void JsonRpcServer::set_account_device_store(AccountDeviceStore* store) {
    account_devices_ = store;
}

namespace {

/// Capability-gate method families (DDC-008b/008c): return the capability surface a method belongs to
/// (empty for ungated methods). Task management = remote task CRUD/details/organization;
/// storage browsing = download directory and configured storage listing. Version/stats/session/shutdown and
/// swarm/pair/transfer/trash/connection are outside the gate.
std::optional<falcon::net::DeviceCapability> capability_for_method(
    const std::string& method) {
    static const char* const kNasTaskOps[] = {
        "falcon.task.create",           "falcon.task.setPriority",
        "falcon.task.files",         "falcon.task.options",
        "falcon.task.sources",          "falcon.task.pause",
        "falcon.task.pauseAll",         "falcon.history.clear",
        "falcon.task.cancel",           "falcon.history.remove",
        "falcon.task.active",       "falcon.task.get", "falcon.task.sync",
        "falcon.task.stopped",      "falcon.task.waiting",
        "falcon.task.resume",          "falcon.task.resumeAll",
        "falcon.moveTask",        "falcon.renameTask",
        "falcon.stopSeeding",    "falcon.purgeTask",
    };
    if (std::find(std::begin(kNasTaskOps), std::end(kNasTaskOps), method) !=
        std::end(kNasTaskOps)) {
        return falcon::net::DeviceCapability::kNasTaskManage;
    }
    if (method == "falcon.listDir" || method == "falcon.listStorages" ||
        method == "falcon.listStorageDir") {
        return falcon::net::DeviceCapability::kStorageBrowse;
    }
    return std::nullopt;
}

/// Caller-reported device id (HTTP header names are lowercased by request parsing); missing header = empty
std::string caller_device_header(const JsonRpcServer::HttpRequest& req) {
    const auto it = req.headers.find("x-falcon-device");
    return it == req.headers.end() ? std::string{} : it->second;
}

} // namespace

void JsonRpcServer::set_transfer_transport(RpcTransferTransport* transport) {
    transfer_transport_ = transport;
}

void JsonRpcServer::update_auth(std::string secret, bool allow_origin_all) {
    std::lock_guard<std::mutex> lock(auth_mutex_);
    auth_secret_ = std::move(secret);
    auth_allow_origin_all_ = allow_origin_all;
}

std::string JsonRpcServer::auth_secret() const {
    std::lock_guard<std::mutex> lock(auth_mutex_);
    return auth_secret_;
}

bool JsonRpcServer::auth_allow_origin_all() const {
    std::lock_guard<std::mutex> lock(auth_mutex_);
    return auth_allow_origin_all_;
}

bool JsonRpcServer::start() {
    if (!engine_) {
        FALCON_LOG_ERROR_STREAM("JsonRpcServer start failed: engine is null");
        return false;
    }
    if (accept_thread_.joinable()) {
        return true;
    }

    if (!config_.max_connections || !config_.max_request_bytes ||
        !config_.max_subscription_bytes || config_.request_timeout.count() <= 0 ||
        config_.write_timeout.count() <= 0) return false;
    stop_requested_ = false;
    ensure_winsock_started();

    listen_fd_ = ::falcon::detail::inject_failure(
                     ::falcon::detail::InjectPoint::RpcServerSocket)
                     ? -1
                     : ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd_ < 0) {
        FALCON_LOG_ERROR_STREAM("socket() failed: " << std::strerror(errno));
        return false;
    }

    int yes = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR,
#ifdef _WIN32
                 reinterpret_cast<const char*>(&yes),
#else
                 &yes,
#endif
                 sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(config_.listen_port);
    if (::inet_pton(AF_INET, config_.bind_address.c_str(), &addr.sin_addr) != 1) {
        FALCON_LOG_ERROR_STREAM("inet_pton() failed for bind_address=" << config_.bind_address);
        socket_close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        FALCON_LOG_ERROR_STREAM("bind() failed: " << std::strerror(errno));
        socket_close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    // If port was 0, OS picks an ephemeral port; query the actual port.
    if (config_.listen_port == 0) {
        sockaddr_in bound{};
        socket_len_t bound_len = sizeof(bound);
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0) {
            config_.listen_port = ntohs(bound.sin_port);
        }
    }

    if (::falcon::detail::inject_failure(
            ::falcon::detail::InjectPoint::RpcServerListen) ||
        ::listen(listen_fd_, 128) < 0 || !make_nonblocking(listen_fd_)) {
        FALCON_LOG_ERROR_STREAM("listen() failed: " << std::strerror(errno));
        socket_close(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    // Event bridge: engine state/progress -> WebSocket notification broadcast (same lifetime as accept thread)
    event_bridge_ = std::make_unique<RpcEventBridge>(this, engine_);
    event_bridge_->set_progress_interval(config_.progress_push_interval);
    engine_->add_listener(event_bridge_.get());

    // Each start() generates a new session id (returned by falcon.daemon.session)
    {
        std::random_device rd;
        const std::uint64_t value =
            (static_cast<std::uint64_t>(rd()) << 32) | static_cast<std::uint64_t>(rd());
        std::ostringstream oss;
        oss << std::hex << std::setw(16) << std::setfill('0') << value;
        session_id_ = oss.str();
    }
    accept_thread_ = std::thread([this] { accept_loop(); });
    FALCON_LOG_INFO_STREAM("JSON-RPC server listening on " << config_.bind_address << ":" << config_.listen_port);
    return true;
}

void JsonRpcServer::stop() {
    stop_requested_ = true;

    // Detach the event bridge first so engine events no longer enter the broadcast path
    if (event_bridge_) {
        engine_->remove_listener(event_bridge_.get());
        event_bridge_->detach();
    }

    {
        // Closing and erasing also take this mutex. A descriptor cannot be
        // recycled between taking the snapshot and issuing shutdown.
        std::lock_guard<std::mutex> lock(worker_threads_mutex_);
        for (const int fd : connections_) socket_shutdown(fd);
    }
    connection_ready_.notify_all();
    if (listen_fd_ >= 0) socket_shutdown(listen_fd_);
    if (accept_thread_.joinable()) accept_thread_.join();
    if (listen_fd_ >= 0) {
        socket_close(listen_fd_);
        listen_fd_ = -1;
    }
    std::vector<std::thread> workers;
    {
        std::lock_guard<std::mutex> lock(worker_threads_mutex_);
        workers.swap(worker_threads_);
    }
    for (auto& worker : workers) worker.join();
    event_bridge_.reset();
}

JsonRpcServer::ConnectionStats JsonRpcServer::connection_stats() const {
    std::lock_guard<std::mutex> lock(worker_threads_mutex_);
    return {connections_.size(), worker_threads_.size(), rejected_connections_};
}

void JsonRpcServer::accept_loop() {
    while (!stop_requested_) {
        if (wait_socket(listen_fd_, false, 50) <= 0) continue;
        sockaddr_in client_addr{};
        socket_len_t len = sizeof(client_addr);
        const int fd = ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&client_addr), &len);
        if (fd < 0) continue;
        std::lock_guard<std::mutex> lock(worker_threads_mutex_);
        if (stop_requested_ || connections_.size() >= config_.max_connections ||
            !make_nonblocking(fd)) {
            ++rejected_connections_;
            socket_close(fd);
            continue;
        }
        try {
            // Reuse workers for short connections. Grow only up to the
            // observed high-water mark, bounded by max_connections.
            if (connections_.size() == worker_threads_.size()) {
                worker_threads_.emplace_back([this] { worker_loop(); });
            }
            connections_.insert(fd);
            pending_connections_.push_back(fd);
        } catch (const std::exception&) {
            connections_.erase(fd);
            ++rejected_connections_;
            socket_close(fd);
            continue;
        }
        connection_ready_.notify_one();
    }
}

void JsonRpcServer::worker_loop() {
    std::unique_lock<std::mutex> lock(worker_threads_mutex_);
    for (;;) {
        connection_ready_.wait(lock, [this] {
            return stop_requested_.load() || !pending_connections_.empty();
        });
        if (pending_connections_.empty()) return;
        const int fd = pending_connections_.front();
        pending_connections_.pop_front();
        lock.unlock();
        try {
            if (!stop_requested_) handle_connection(fd);
        } catch (const std::exception&) {
            FALCON_LOG_WARN_STREAM("RPC request aborted");
        } catch (...) {
            FALCON_LOG_WARN_STREAM("RPC worker caught unknown exception");
        }
        {
            std::lock_guard<std::mutex> ws(ws_clients_mutex_);
            ws_clients_.erase(fd);
        }
        {
            std::lock_guard<std::mutex> sse(sse_clients_mutex_);
            sse_clients_.erase(fd);
        }
        lock.lock();
        connections_.erase(fd);
        socket_close(fd);
    }
}

static bool recv_into(int fd, std::string& buf, std::size_t want_at_least,
                      std::size_t max_bytes, Clock::time_point deadline,
                      const std::atomic<bool>* stop_flag = nullptr) {
    while (buf.size() < want_at_least) {
        if (buf.size() >= max_bytes) {
            return false;
        }
        char tmp[4096];
        if (!wait_until_ready(fd, false, deadline, stop_flag)) return false;
        const auto count = static_cast<int>(std::min(sizeof(tmp), max_bytes - buf.size()));
        recv_send_size_t n = ::recv(fd, tmp, count, 0);
        if (n < 0 && retry_io()) continue;
        if (n <= 0) {
            return false;
        }
        buf.append(tmp, tmp + n);
    }
    return true;
}

static std::optional<JsonRpcServer::HttpRequest> read_http_request(
    int fd, const JsonRpcServerConfig& config,
    const std::atomic<bool>* stop_flag = nullptr) {
    const auto deadline = Clock::now() + config.request_timeout;
    std::string buf;
    if (!recv_into(fd, buf, 1, 1024 * 1024, deadline, stop_flag)) {
        return std::nullopt;
    }

    const std::string sep = "\r\n\r\n";
    std::size_t header_end = buf.find(sep);
    while (header_end == std::string::npos) {
        if (!recv_into(fd, buf, buf.size() + 1, 1024 * 1024, deadline, stop_flag)) {
            return std::nullopt;
        }
        header_end = buf.find(sep);
    }

    const std::string header_part = buf.substr(0, header_end);
    std::size_t body_start = header_end + sep.size();

    std::istringstream iss(header_part);
    std::string request_line;
    if (!std::getline(iss, request_line)) {
        return std::nullopt;
    }
    if (!request_line.empty() && request_line.back() == '\r') request_line.pop_back();

    std::istringstream rl(request_line);
    JsonRpcServer::HttpRequest req;
    std::string version;
    rl >> req.method >> req.path >> version;
    if (req.method.empty() || req.path.empty()) {
        return std::nullopt;
    }

    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto pos = line.find(':');
        if (pos == std::string::npos) continue;
        std::string key = detail::to_lower(detail::trim(line.substr(0, pos)));
        std::string value = detail::trim(line.substr(pos + 1));
        req.headers[key] = value;
    }

    std::size_t content_length = 0;
    if (auto cl = parse_content_length(req.headers)) {
        content_length = *cl;
        if (content_length > config.max_request_bytes ||
            content_length > std::numeric_limits<std::size_t>::max() - body_start) return std::nullopt;
    } else if (req.headers.count("content-length")) {
        return std::nullopt;
    }

    const std::size_t already = buf.size() - body_start;
    if (already < content_length) {
        if (!recv_into(fd, buf, body_start + content_length, body_start + content_length,
                       deadline, stop_flag)) {
            return std::nullopt;
        }
    }

    req.body = buf.substr(body_start, content_length);
    return req;
}

static std::string format_http_response(const JsonRpcServer::HttpResponse& resp) {
    std::ostringstream oss;
    oss << "HTTP/1.1 " << resp.status_code << " " << resp.status_text << "\r\n";
    for (const auto& [k, v] : resp.headers) {
        oss << k << ": " << v << "\r\n";
    }
    oss << "Content-Length: " << resp.body.size() << "\r\n\r\n";
    oss << resp.body;
    return oss.str();
}

void JsonRpcServer::handle_connection(int client_fd) {
    auto req = read_http_request(client_fd, config_, &stop_requested_);
    if (!req) {
        return;
    }

    // WebSocket upgrade: take over the connection into the event stream loop (same port and
    // path as HTTP JSON-RPC, e.g. ws://host:6800/jsonrpc)
    if (is_websocket_upgrade(*req)) {
        handle_websocket(client_fd, *req);
        return;
    }

    // MCP SSE notification stream (GET /mcp): take over the connection into the stream loop.
    // Same port as WS, different path; admission checks (403/401/404) run inside handle_mcp_sse
    // via McpServer, with error responses sent as usual.
    if (config_.mcp_enabled && req->method == "GET" && req->path == "/mcp") {
        handle_mcp_sse(client_fd, *req);
        return;
    }

    auto resp = handle_http_request(*req);
    const std::string out = format_http_response(resp);
    send_all(client_fd, out, config_.write_timeout, &stop_requested_);
}

bool JsonRpcServer::is_websocket_upgrade(const HttpRequest& req) const {
    if (req.method != "GET") return false;
    auto upgrade = req.headers.find("upgrade");
    if (upgrade == req.headers.end() ||
        detail::to_lower(upgrade->second).find("websocket") == std::string::npos) {
        return false;
    }
    auto key = req.headers.find("sec-websocket-key");
    return key != req.headers.end() && !key->second.empty();
}

bool JsonRpcServer::ws_send_frame(int client_fd, std::uint8_t opcode,
                                  const std::string& payload) {
    return send_all(client_fd, ws_encode_frame(opcode, payload), config_.write_timeout);
}

void JsonRpcServer::handle_websocket(int client_fd, const HttpRequest& req) {
    // Only /jsonrpc and / offer WebSocket upgrades (same as HTTP JSON-RPC endpoints)
    if (req.path != "/" && req.path != "/jsonrpc") {
        HttpResponse resp;
        resp.status_code = 404;
        resp.status_text = "Not Found";
        resp.body = R"({"error":"not found"})";
        send_all(client_fd, format_http_response(resp), config_.write_timeout);
        return;
    }

    const std::string key = req.headers.at("sec-websocket-key");
    // Session device identity (DDC-008b/008c capability gate): frozen from the upgrade handshake headers
    const std::string ws_peer = caller_device_header(req);
    std::ostringstream oss;
    oss << "HTTP/1.1 101 Switching Protocols\r\n"
        << "Upgrade: websocket\r\n"
        << "Connection: Upgrade\r\n"
        << "Sec-WebSocket-Accept: " << ws_compute_accept_key(key) << "\r\n";
    if (auth_allow_origin_all()) {
        oss << "Access-Control-Allow-Origin: *\r\n";
    }
    oss << "\r\n";
    if (!send_all(client_fd, oss.str(), config_.write_timeout)) {
        return;
    }

    // The worker unregisters the subscriber before closing the descriptor.
    auto state = std::make_shared<StreamClientState>(config_.max_subscription_bytes);
    {
        std::lock_guard<std::mutex> lock(ws_clients_mutex_);
        ws_clients_[client_fd] = state;
    }

    WsFrameParser parser;
    bool disconnect = false;
    std::optional<Clock::time_point> frame_deadline;
    char tmp[4096];
    while (!stop_requested_.load() && !disconnect) {
        if (frame_deadline && Clock::now() >= *frame_deadline) break;
        if (!state->flush(client_fd, config_.write_timeout)) break;
        const int ready = wait_socket(client_fd, false, 20);
        if (ready == 0) continue;
        if (ready < 0) break;
        recv_send_size_t n = ::recv(client_fd, tmp, sizeof(tmp), 0);
        if (n < 0 && retry_io()) continue;
        if (n <= 0) break;

        parser.feed(tmp, static_cast<std::size_t>(n));
        if (!parser.incomplete()) frame_deadline.reset();
        else if (!frame_deadline) frame_deadline = Clock::now() + config_.request_timeout;
        if (parser.error()) {
            // Protocol violation: close with 1002 per RFC 6455
            ws_send_frame(client_fd, WS_OP_CLOSE,
                          std::string("\x03\xEA", 2));
            break;
        }

        for (const auto& msg : parser.pop_messages()) {
            switch (msg.opcode) {
                case WS_OP_TEXT:
                case WS_OP_BINARY:
                    // JSON-RPC over WS uses the same dispatch path as HTTP (including token
                    // checks and the DDC-008b/008c capability gate); device identity comes from the
                    // upgrade handshake headers
                    if (!ws_send_frame(client_fd, WS_OP_TEXT,
                                       handle_jsonrpc(msg.payload, ws_peer)
                                           .body)) {
                        disconnect = true;
                    }
                    break;
                case WS_OP_PING:
                    if (!ws_send_frame(client_fd, WS_OP_PONG, msg.payload)) {
                        disconnect = true;
                    }
                    break;
                case WS_OP_CLOSE:
                    // End the session after replying with a close frame
                    ws_send_frame(client_fd, WS_OP_CLOSE, msg.payload);
                    disconnect = true;
                    break;
                default:
                    break;
            }
            if (disconnect) break;
        }
    }

}

void JsonRpcServer::handle_mcp_sse(int client_fd, const HttpRequest& req) {
    // Admission checks via McpServer (same as POST/DELETE: 403 when no secret configured /
    // 401 on Bearer failure / 404 for missing or expired session); error responses sent as usual
    McpServer::Request mreq;
    mreq.method = req.method;
    for (const auto& [key, value] : req.headers)
        mreq.headers[key] = value;
    McpServer::Response gate =
        mcp_->validate_sse_request(mreq, auth_secret());
    if (gate.status_code != 200) {
        HttpResponse resp;
        resp.status_code = gate.status_code;
        resp.status_text = gate.status_text;
        resp.body = std::move(gate.body);
        for (auto& [key, value] : gate.headers)
            resp.headers[key] = std::move(value);
        resp.headers["Server"] = "falcon-daemon";
        resp.headers["Content-Type"] = "application/json";
        resp.headers["Connection"] = "close";
        send_all(client_fd, format_http_response(resp), config_.write_timeout);
        return;
    }

    // Streaming response headers (no Content-Length; SSE is server->client only). The comment line
    // lets clients and tests confirm the stream is open before the first notification arrives.
    std::ostringstream oss;
    oss << "HTTP/1.1 200 OK\r\n"
        << "Content-Type: text/event-stream\r\n"
        << "Cache-Control: no-cache\r\n";
    if (auth_allow_origin_all()) {
        oss << "Access-Control-Allow-Origin: *\r\n";
    }
    oss << "\r\n: falcon mcp stream\r\n\r\n";
    if (!send_all(client_fd, oss.str(), config_.write_timeout)) {
        return;
    }

    // The worker unregisters the subscriber before closing the descriptor.
    auto state = std::make_shared<StreamClientState>(config_.max_subscription_bytes);
    {
        std::lock_guard<std::mutex> lock(sse_clients_mutex_);
        sse_clients_[client_fd] = state;
    }

    // SSE is unidirectional: clients send no data. Blocking recv only detects peer
    // disconnect (EOF/ECONNRESET) and stop() (woken by shutdown); any bytes
    // received are ignored.
    char tmp[256];
    while (!stop_requested_.load()) {
        if (!state->flush(client_fd, config_.write_timeout)) break;
        const int ready = wait_socket(client_fd, false, 20);
        if (ready == 0) continue;
        if (ready < 0) break;
        recv_send_size_t n = ::recv(client_fd, tmp, sizeof(tmp), 0);
        if (n < 0 && retry_io()) continue;
        if (n <= 0) break;
    }

}

void JsonRpcServer::broadcast_notification(const std::string& method,
                                           const std::string& params_json) {
    // JSON-RPC notification: no id field
    std::string body;
    body.reserve(40 + method.size() + params_json.size());
    body += "{\"jsonrpc\":\"2.0\",\"method\":\"";
    body += method;
    body += "\",\"params\":";
    body += params_json;
    body += "}";

    const auto frame = std::make_shared<const std::string>(ws_encode_frame(WS_OP_TEXT, body));
    const auto line = std::make_shared<const std::string>("data: " + body + "\n\n");
    // Enqueue only. The subscriber's worker owns all socket I/O.
    {
        std::lock_guard<std::mutex> lock(ws_clients_mutex_);
        for (const auto& client : ws_clients_) client.second->enqueue(frame);
    }
    {
        std::lock_guard<std::mutex> lock(sse_clients_mutex_);
        for (const auto& client : sse_clients_) client.second->enqueue(line);
    }
}

std::size_t JsonRpcServer::websocket_client_count() {
    std::lock_guard<std::mutex> lock(ws_clients_mutex_);
    return ws_clients_.size();
}

std::size_t JsonRpcServer::sse_client_count() {
    std::lock_guard<std::mutex> lock(sse_clients_mutex_);
    return sse_clients_.size();
}

JsonRpcServer::HttpResponse JsonRpcServer::handle_http_request(const HttpRequest& req) {
    HttpResponse resp;
    resp.headers["Server"] = "falcon-daemon";
    resp.headers["Content-Type"] = "application/json";
    resp.headers["Connection"] = "close";

    const bool allow_all = auth_allow_origin_all();
    if (allow_all) {
        resp.headers["Access-Control-Allow-Origin"] = "*";
        resp.headers["Access-Control-Allow-Methods"] = "POST, OPTIONS";
        resp.headers["Access-Control-Allow-Headers"] = "Content-Type";
    }

    if (req.method == "OPTIONS") {
        resp.status_code = 204;
        resp.status_text = "No Content";
        resp.body.clear();
        return resp;
    }

    // MCP Streamable HTTP endpoint (/mcp): mcp_enabled is startup-only and read-only,
    // so no lock is needed. DELETE is also consumed here, so dispatch it before the non-POST check.
    if (req.path == "/mcp") {
        if (!config_.mcp_enabled) {
            resp.status_code = 404;
            resp.status_text = "Not Found";
            resp.body = R"({"error":"not found"})";
            return resp;
        }
        McpServer::Request mreq;
        mreq.method = req.method;
        mreq.body = req.body;
        for (const auto& [key, value] : req.headers)
            mreq.headers[key] = value;
        McpServer::Response mresp = mcp_->handle_request(
            mreq, auth_secret(),
            // Exception boundary aligned with handle_jsonrpc: runtime failures inside dispatch (e.g.
            // UnsupportedProtocolException when a protocol has no handler) return -32603
            // and never escape into the connection thread (which would terminate the process).
            [this](const std::string& m, nlohmann::json p) -> RpcDispatchOutcome {
                try {
                    return dispatch_rpc(m, std::move(p));
                } catch (const std::exception& e) {
                    return DispatchFailure{-32603,
                        std::string("Internal error: ") + e.what()};
                }
            });
        resp.status_code = mresp.status_code;
        resp.status_text = mresp.status_text;
        resp.body = std::move(mresp.body);
        for (auto& [key, value] : mresp.headers)
            resp.headers[key] = std::move(value);
        if (allow_all) {
            resp.headers["Access-Control-Allow-Origin"] = "*";
            resp.headers["Access-Control-Allow-Methods"] = "POST, OPTIONS";
            resp.headers["Access-Control-Allow-Headers"] = "Content-Type";
        }
        resp.headers["Server"] = "falcon-daemon";
        resp.headers["Content-Type"] = "application/json";
        resp.headers["Connection"] = "close";
        return resp;
    }

    // Embedded web console (GET /web, todo NAS-010): the page shell is public (contains no
    // secrets), and authentication relies entirely on JSON-RPC's token gate. POST to this path
    // skips this branch (the POST-only check below returns 404 by path).
    if (req.method == "GET" && (req.path == "/web" || req.path == "/web/")) {
        resp.headers["Content-Type"] = "text/html; charset=utf-8";
        resp.headers["Cache-Control"] = "no-store";
        resp.status_code = 200;
        resp.status_text = "OK";
        resp.body = web_console_html();
        return resp;
    }

    if (req.method != "POST") {
        resp.status_code = 405;
        resp.status_text = "Method Not Allowed";
        resp.body = R"({"error":"method not allowed"})";
        return resp;
    }

    if (req.path != "/" && req.path != "/jsonrpc") {
        resp.status_code = 404;
        resp.status_text = "Not Found";
        resp.body = R"({"error":"not found"})";
        return resp;
    }

    resp = handle_jsonrpc(req.body, caller_device_header(req));
    if (allow_all) {
        resp.headers["Access-Control-Allow-Origin"] = "*";
        resp.headers["Access-Control-Allow-Methods"] = "POST, OPTIONS";
        resp.headers["Access-Control-Allow-Headers"] = "Content-Type";
    }
    resp.headers["Server"] = "falcon-daemon";
    resp.headers["Content-Type"] = "application/json";
    resp.headers["Connection"] = "close";
    return resp;
}



JsonRpcServer::HttpResponse JsonRpcServer::handle_jsonrpc(
    const std::string& body, const std::string& peer_device) {
    HttpResponse resp;
    resp.status_code = 200;
    resp.status_text = "OK";

    // Auth config can be hot-reloaded by SIGHUP: pin one snapshot per request for consistency
    const std::string auth_secret = this->auth_secret();

    json id = nullptr;
    try {
        auto req = json::parse(body);
        if (!req.is_object()) {
            resp.body = detail::make_error(id, -32600, "Invalid Request").dump();
            return resp;
        }

        id = req.value("id", json(nullptr));
        const std::string method = req.value("method", "");
        json params = req.value("params", json::array());

        if (method.empty() || (!params.is_array() && !params.is_object())) {
            resp.body = detail::make_error(id, -32600, "Invalid Request").dump();
            return resp;
        }

        // RPC authentication: first param "token:<secret>"
        // falcon.pairExchange is token-exempt (DDC-004a): the initiator pump has no peer
        // credentials; authorization = one-time code knowledge + responder code-window lock, and hex frames
        // cannot collide with ':' shapes; existing HTTP tests still send a token, which we strip here
        if (method == "falcon.pairExchange") {
            const json* p0 = params.is_array() && !params.empty() ? &params[0] : nullptr;
            if (p0 && p0->is_string() && p0->get<std::string>().rfind("token:", 0) == 0) {
                params.erase(params.begin());
            }
        } else if (!detail::validate_and_strip_token(params, auth_secret)) {
            resp.body = detail::make_error(id, -32001, "Unauthorized").dump();
            return resp;
        }


        // Device capability gate (DDC-008b/008c): once armed, task management and storage browsing
        // check caller device authorization after the token gate. Missing and denied headers are rejected
        // identically with an audit log (-32002; the MCP translation layer bypasses this path, see set_capability_gate)
        {
            std::function<bool(const std::string&, falcon::net::DeviceCapability)>
                gate;
            {
                std::lock_guard<std::mutex> lock(capability_gate_mutex_);
                gate = capability_gate_;
            }
            const auto needed = capability_for_method(method);
            if (gate && needed) {
                // Strong identity gate (ACC-SRV-006): when armed, self-reported values are not trusted - header values
                // must be verified by the account service and the ACL is keyed by the verified fingerprint;
                // rejections precede any verification network call (methods outside the gate pay no such cost)
                const StrongIdentityVerifier strong = strong_identity_verifier();
                std::string identity = peer_device;
                if (strong) {
                    identity = peer_device.empty() ? std::string{}
                                                   : strong(peer_device);
                }
                // Local device table mode (ACC-SRV-006): after signature verification the device must also be in
                // the local binding table (registered via falcon.accountBind; after a machine swap only locally
                // registered devices are accepted), so the ACL is not used in this mode
                if (strong && account_devices_ &&
                    !account_devices_->contains(identity)) {
                    identity.clear();
                }
                if (identity.empty() || !gate(identity, *needed)) {
                    FALCON_LOG_WARN_STREAM(
                        "JSON-RPC refused (unauthorized): method=" << method
                        << (strong ? " verified_device=" : " device=")
                        << (identity.empty() ? "<absent>" : identity));
                    resp.body = detail::make_error(
                        id, -32002,
                        "Device unauthorized for this operation").dump();
                    return resp;
                }
            }
        }

        // Account device surface (ACC-SRV-006): falcon.accountBind / accountUnbind /
        // accountDevices only accept the daemon id extracted from a signed claim (same verifier as the
        // capability gate, both inside the token gate)
        if (method == "falcon.accountBind" || method == "falcon.accountUnbind" ||
            method == "falcon.accountDevices") {
            const auto strong = strong_identity_verifier();
            const std::string identity = (strong && !peer_device.empty())
                                             ? strong(peer_device)
                                             : std::string{};
            if (!strong || account_devices_ == nullptr || identity.empty()) {
                FALCON_LOG_WARN_STREAM(
                    "JSON-RPC refused (unauthorized): method=" << method
                    << (strong ? " verified_device=" : " verify=off")
                    << " device=" << (identity.empty() ? "<absent>" : identity));
                resp.body = detail::make_error(
                    id, -32002,
                    "Device unauthorized for this operation").dump();
                return resp;
            }
            json result;
            if (method == "falcon.accountBind") {
                std::string name;
                std::string user_falcon_id;
                const json* p0 =
                    params.is_array() && !params.empty() ? &params[0] : nullptr;
                if (p0 && p0->is_object()) {
                    name = p0->value("name", "");
                    user_falcon_id = p0->value("user_falcon_id", "");
                }
                const auto stored =
                    account_devices_->bind(identity, name, user_falcon_id);
                FALCON_LOG_INFO_STREAM("account device bound: " << identity);
                result = json{{"bound", true},
                              {"daemon_id", stored.daemon_id},
                              {"name", stored.name},
                              {"user_falcon_id", stored.user_falcon_id},
                              {"bound_at", stored.bound_at}};
            } else if (method == "falcon.accountUnbind") {
                const bool removed = account_devices_->unbind(identity);
                FALCON_LOG_INFO_STREAM("account device unbind: "
                                       << identity << " removed=" << removed);
                result = json{{"unbound", removed}, {"daemon_id", identity}};
            } else {
                json list = json::array();
                for (const auto& d : account_devices_->devices()) {
                    list.push_back(json{{"daemon_id", d.daemon_id},
                                        {"name", d.name},
                                        {"user_falcon_id", d.user_falcon_id},
                                        {"bound_at", d.bound_at},
                                        {"self", d.daemon_id == identity}});
                }
                result = json{{"devices", list}};
            }
            resp.body = detail::make_result(id, result).dump();
            return resp;
        }

        // Trusted transfer interface (LAN-002 prerequisite): with the strong
        // identity verifier set, falcon.transferFrame must arrive with a
        // valid signed claim. The verified device fingerprint is appended to
        // params so the dispatch layer can bind the reply route to the
        // verified identity instead of the sender's self-reported base.
        if (method == "falcon.transferFrame") {
            const auto strong = strong_identity_verifier();
            if (strong) {
                std::string identity =
                    peer_device.empty() ? std::string{} : strong(peer_device);
                if (account_devices_ && !account_devices_->contains(identity)) {
                    identity.clear();
                }
                if (identity.empty()) {
                    FALCON_LOG_WARN_STREAM(
                        "JSON-RPC refused (unauthorized): method=" << method
                        << " verified_device=<absent>");
                    resp.body = detail::make_error(
                        id, -32002,
                        "Device unauthorized for this operation").dump();
                    return resp;
                }
                if (params.is_array()) params.push_back(identity);
            }
        }

        auto outcome = dispatch_rpc(method, params);
        if (std::holds_alternative<DispatchFailure>(outcome)) {
            const auto& err = std::get<DispatchFailure>(outcome);
            resp.body = detail::make_error(id, err.code, err.message).dump();
            return resp;
        }

        resp.body = detail::make_result(id, std::get<json>(outcome)).dump();
        return resp;
    } catch (const json::parse_error& e) {
        // -32700 is reserved for a request body that is not valid JSON
        resp.body = detail::make_error(id, -32700, std::string("Parse error: ") + e.what()).dump();
        return resp;
    } catch (const std::exception& e) {
        // Runtime failures inside dispatch (e.g. unwritable output directory) are server errors, not parse errors
        resp.body = detail::make_error(id, -32603, std::string("Internal error: ") + e.what()).dump();
        return resp;
    }
}

} // namespace falcon::daemon::rpc
