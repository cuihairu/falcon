#pragma once

// Programmable raw WebSocket server + platform socket plumbing shared by the
// WebSocketRpcClient loopback test TUs. Everything here used to live in the
// anonymous namespace of the single-file original; the anonymous namespace
// below keeps per-TU internal copies after the split.

#include "rpc/websocket_rpc_client.hpp"
#include "rpc/websocket_frame.hpp"

#include <nlohmann/json.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
#else
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

using json = nlohmann::json;
using falcon::daemon::rpc::JsonRpcClientConfig;
using falcon::daemon::rpc::WS_OP_CLOSE;
using falcon::daemon::rpc::WS_OP_TEXT;
using falcon::daemon::rpc::WsFrameParser;

#ifdef _WIN32
using raw_recv_send_size_t = int;
static int raw_socket_close(int fd) { return ::closesocket(static_cast<SOCKET>(fd)); }
static int raw_socket_shutdown(int fd) {
    return ::shutdown(static_cast<SOCKET>(fd), SD_BOTH);
}
static void raw_ensure_winsock_started() {
    static std::once_flag once;
    std::call_once(once, []() {
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
    });
}
#else
using raw_recv_send_size_t = ssize_t;
static int raw_socket_close(int fd) { return ::close(fd); }
static int raw_socket_shutdown(int fd) { return ::shutdown(fd, SHUT_RDWR); }
static void raw_ensure_winsock_started() {}
#endif

static bool raw_send_all(int fd, const std::string& data) {
    std::size_t off = 0;
    while (off < data.size()) {
        const auto chunk_len = static_cast<
#ifdef _WIN32
            int
#else
            std::size_t
#endif
            >(data.size() - off);
        raw_recv_send_size_t n = ::send(fd, data.data() + off, chunk_len, 0);
        if (n <= 0) return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}

static std::string raw_trim(std::string s) {
    std::size_t b = 0;
    std::size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

/// 从请求头块取头值（客户端握心头名为固定拼写，直接比较）
static std::string raw_header_value(const std::string& headers, const char* name) {
    std::size_t begin = 0;
    while (begin < headers.size()) {
        const auto end = headers.find("\r\n", begin);
        const std::size_t stop = end == std::string::npos ? headers.size() : end;
        const std::string line = headers.substr(begin, stop - begin);
        const auto colon = line.find(':');
        if (colon != std::string::npos &&
            raw_trim(line.substr(0, colon)) == name) {
            return raw_trim(line.substr(colon + 1));
        }
        if (end == std::string::npos) break;
        begin = end + 2;
    }
    return "";
}

class RawWsServer {
public:
    enum class Handshake {
        Ok,               // 正确 101 + Sec-WebSocket-Accept
        TruncatedHeader,  // 半截响应头后断连（客户端握手 EOF 分支）
        Not101,           // 普通 404 应答（客户端状态行校验分支）
        BadAccept,        // 101 但 Accept 值错误（客户端回显校验分支）
    };

    struct RecvdMsg {
        std::uint8_t opcode;
        std::string payload;
    };

    explicit RawWsServer(Handshake hs = Handshake::Ok) : handshake_(hs) {
        raw_ensure_winsock_started();
        start();
    }
    ~RawWsServer() { stop(); }
    RawWsServer(const RawWsServer&) = delete;
    RawWsServer& operator=(const RawWsServer&) = delete;

    std::string url() const {
        return "ws://127.0.0.1:" + std::to_string(port_) + "/jsonrpc";
    }

    /// 握手完成后的会话钩子（会话线程上下文）：注入服务器帧等
    std::function<void(RawWsServer&, int fd)> on_connected;
    /// text 请求响应脚本：返回应答 payload；空串 = 不应答
    std::function<std::string(const json&)> on_request;

    std::string request_line() const {
        std::lock_guard<std::mutex> lock(line_mutex_);
        return request_line_;
    }

    std::vector<RecvdMsg> messages() const {
        std::lock_guard<std::mutex> lock(msg_mutex_);
        return msgs_;
    }

    bool wait_for_msg(std::uint8_t opcode, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(msg_mutex_);
        return msg_cv_.wait_for(lock, timeout, [&]() {
            return std::any_of(msgs_.begin(), msgs_.end(),
                               [&](const RecvdMsg& m) { return m.opcode == opcode; });
        });
    }

    bool wait_for_request(std::chrono::milliseconds timeout) {
        return wait_for_msg(WS_OP_TEXT, timeout);
    }

    void send_server_frame(int fd, std::uint8_t opcode, const std::string& payload) {
        (void)raw_send_all(fd, falcon::daemon::rpc::ws_encode_frame(opcode, payload));
    }

    /// shutdown 全部活动会话（客户端读线程将观察到断连）
    void close_all() {
        std::lock_guard<std::mutex> lock(conn_mutex_);
        for (const int fd : conns_) raw_socket_shutdown(fd);
    }

    void stop() {
        if (stopping_.exchange(true)) return;
        close_all();
        if (listen_fd_ >= 0) {
            raw_socket_shutdown(listen_fd_);
            raw_socket_close(listen_fd_);
            listen_fd_ = -1;
        }
        if (accept_thread_.joinable()) accept_thread_.join();
        // 会话线程是 detach 的:close_all 只唤醒其 recv,线程此后还要走
        // retire_conn 访问成员。等全部会话线程退出(retire_conn 后的
        // 计数递减是其最后一次 this 访问),栈上实例析构后才无人触碰
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (active_sessions_.load() > 0 &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

private:
    void start() {
        listen_fd_ = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
        if (listen_fd_ < 0) return;
        int reuse = 1;
        ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR,
                     reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = 0;
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
            ::listen(listen_fd_, 16) < 0) {
            raw_socket_close(listen_fd_);
            listen_fd_ = -1;
            return;
        }
        sockaddr_in actual{};
        socklen_t len = sizeof(actual);
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&actual), &len) == 0) {
            port_ = ntohs(actual.sin_port);
        }
        accept_thread_ = std::thread(&RawWsServer::accept_loop, this);
    }

    void accept_loop() {
        while (!stopping_.load()) {
            const int fd = static_cast<int>(::accept(listen_fd_, nullptr, nullptr));
            if (fd < 0) {
                if (stopping_.load()) break;
                continue;
            }
            // spawn 时预登记计数(spawn 与登记之间无窗口;accept 线程被
            // join 后不再有新会话线程),线程体收尾注销——注销是最后一
            // 次 this 访问,计数归零即全部会话线程已离开成员
            active_sessions_.fetch_add(1, std::memory_order_seq_cst);
            const int session_fd = fd;
            std::thread([this, session_fd] {
                handle_conn(session_fd);
                active_sessions_.fetch_sub(1, std::memory_order_seq_cst);
            }).detach();
        }
    }

    void retire_conn(int fd) {
        {
            std::lock_guard<std::mutex> lock(conn_mutex_);
            conns_.erase(fd);
        }
        raw_socket_close(fd);
    }

    void handle_conn(int fd) {
        if (stopping_.load()) {
            raw_socket_close(fd);
            return;
        }
        {
            std::lock_guard<std::mutex> lock(conn_mutex_);
            if (stopping_.load()) {
                raw_socket_close(fd);
                return;
            }
            conns_.insert(fd);
        }

        // 读握手请求头
        std::string buf;
        char tmp[1024];
        while (buf.find("\r\n\r\n") == std::string::npos && buf.size() < 16 * 1024) {
            raw_recv_send_size_t n = ::recv(fd, tmp, sizeof(tmp), 0);
            if (n <= 0) break;
            buf.append(tmp, static_cast<std::size_t>(n));
        }
        {
            const auto line_end = buf.find("\r\n");
            std::lock_guard<std::mutex> lock(line_mutex_);
            request_line_ =
                line_end == std::string::npos ? buf : buf.substr(0, line_end);
        }

        switch (handshake_) {
            case Handshake::TruncatedHeader:
                (void)raw_send_all(
                    fd, "HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-A");
                retire_conn(fd);
                return;
            case Handshake::Not101:
                (void)raw_send_all(
                    fd,
                    "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n"
                    "Connection: close\r\n\r\n");
                retire_conn(fd);
                return;
            case Handshake::BadAccept:
                (void)raw_send_all(
                    fd,
                    "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                    "Connection: Upgrade\r\nSec-WebSocket-Accept: not-the-answer\r\n\r\n");
                retire_conn(fd);
                return;
            case Handshake::Ok:
                break;
        }

        std::string resp;
        resp += "HTTP/1.1 101 Switching Protocols\r\n";
        resp += "Upgrade: websocket\r\n";
        resp += "Connection: Upgrade\r\n";
        resp += "Sec-WebSocket-Accept: " +
                falcon::daemon::rpc::ws_compute_accept_key(
                    raw_header_value(buf, "Sec-WebSocket-Key")) +
                "\r\n\r\n";
        if (!raw_send_all(fd, resp)) {
            retire_conn(fd);
            return;
        }

        if (on_connected) on_connected(*this, fd);

        WsFrameParser parser;
        std::string rbuf(4096, '\0');
        bool closing = false;
        while (!closing && !stopping_.load()) {
            for (const auto& m : parser.pop_messages()) {
                {
                    std::lock_guard<std::mutex> lock(msg_mutex_);
                    msgs_.push_back(RecvdMsg{m.opcode, m.payload});
                }
                msg_cv_.notify_all();
                if (m.opcode == WS_OP_TEXT && on_request) {
                    std::string resp_payload;
                    try {
                        resp_payload = on_request(json::parse(m.payload));
                    } catch (const json::exception&) {
                    }
                    if (!resp_payload.empty()) {
                        (void)raw_send_all(
                            fd, falcon::daemon::rpc::ws_encode_frame(WS_OP_TEXT,
                                                                     resp_payload));
                    }
                } else if (m.opcode == WS_OP_CLOSE) {
                    closing = true;
                }
            }
            if (closing) break;
            raw_recv_send_size_t n = ::recv(fd, &rbuf[0], rbuf.size(), 0);
            if (n <= 0) break;
            parser.feed(rbuf.data(), static_cast<std::size_t>(n));
        }
        retire_conn(fd);
    }

    Handshake handshake_;
    int listen_fd_ = -1;
    std::atomic<std::uint16_t> port_{0};
    std::thread accept_thread_;
    std::atomic<bool> stopping_{false};
    std::atomic<int> active_sessions_{0};

    std::mutex conn_mutex_;
    std::set<int> conns_;

    mutable std::mutex line_mutex_;
    std::string request_line_;

    mutable std::mutex msg_mutex_;
    std::condition_variable msg_cv_;
    std::vector<RecvdMsg> msgs_;
};

static JsonRpcClientConfig raw_client_config(const std::string& url, long timeout = 5) {
    JsonRpcClientConfig cfg;
    cfg.url = url;
    cfg.timeout_seconds = timeout;
    return cfg;
}

// 轮询等待条件成立（客户端状态由内部线程翻转，无阻塞等待接口）
template <typename Pred>
static bool raw_wait_until(Pred done, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return true;
}

} // namespace
