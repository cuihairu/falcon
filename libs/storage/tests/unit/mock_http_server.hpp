/**
 * @file mock_http_server.hpp
 * @brief 存储浏览器 mock HTTP 服务器（测试共享）
 * @author Falcon Team
 * @date 2026-09-14
 *
 * 一连接一请求：应答由编程式 handler 决定，请求 (method, path) 记录供断言。
 * 监听 INADDR_ANY + 随机端口，离线可运行。三平台可编译。
 *
 * 停机先 shutdown(listen_fd, SHUT_RDWR) 再 close 再 join——Linux close()
 * 不唤醒阻塞在 accept() 的线程（strace 实证 join 死等）。
 *
 * 应答后半关闭写端并排空读端——客户端 POST 带请求体时，带未读数据直接
 * close 会触发 RST，可能吞掉刚写出的响应（curl 报 empty reply）。
 */

#ifndef FALCON_STORAGE_TESTS_MOCK_HTTP_SERVER_HPP
#define FALCON_STORAGE_TESTS_MOCK_HTTP_SERVER_HPP

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#define CLOSE_SOCKET(fd) closesocket(fd)
#else
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/time.h>
#define CLOSE_SOCKET(fd) close(fd)
#endif

#include <csignal>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {
/// 本文件回环基建含「写已断连 socket」剧本（客户端失败收口主动 abort
/// 连接、服务器按剧本 drop 短 body/超限请求、超时清理关 fd 后仍有在途
/// 写）——POSIX 默认对 socket 写的 SIGPIPE 做进程级终止，任一写命中
/// RST 即杀死整个测试进程（RangeLiarServer / TlsTestServer /
/// ProxyTestServer 同族红面先例）。进程级忽略让写失败以 EPIPE 返回
/// 值出现（各 send_all 的 n<=0 分支既有吞错路径正常收口）；Windows 无
/// SIGPIPE 语义无需处理
struct SigpipeImmunity {
    SigpipeImmunity() {
#if !defined(_WIN32)
        ::signal(SIGPIPE, SIG_IGN);
#endif
    }
};

const SigpipeImmunity falcon_test_sigpipe_immunity;
}  // namespace

/// 存储浏览器 mock 服务器：一连接一请求，应答由编程式 handler 决定
class MockHttpServer {
public:
    struct Response {
        int status = 200;
        std::string body = "ok";
        std::map<std::string, std::string> headers;  // 额外响应头
    };
    using Handler = std::function<Response(const std::string& method,
                                           const std::string& path)>;
    /// 带请求头的 handler（键小写化）——鉴权/头部传播断言用
    using RawHandler =
        std::function<Response(const std::string& method,
                               const std::string& path,
                               const std::map<std::string, std::string>& headers)>;

    explicit MockHttpServer(Handler handler) : handler_(std::move(handler)) {}
    explicit MockHttpServer(RawHandler raw_handler)
        : raw_handler_(std::move(raw_handler)) {}
    ~MockHttpServer() { stop(); }

    MockHttpServer(const MockHttpServer&) = delete;
    MockHttpServer& operator=(const MockHttpServer&) = delete;

    bool start() {
#ifdef _WIN32
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
#endif
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) return false;

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = 0;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listen_fd_, 8) != 0) {
            CLOSE_SOCKET(listen_fd_);
            listen_fd_ = -1;
            return false;
        }

        sockaddr_in bound{};
#ifdef _WIN32
        int len = sizeof(bound);
#else
        socklen_t len = sizeof(bound);
#endif
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &len) != 0) {
            stop();
            return false;
        }
        port_ = ntohs(bound.sin_port);

        running_ = true;
        accept_thread_ = std::thread([this] { accept_loop(); });
        return true;
    }

    void stop() {
        if (!running_.exchange(false)) {
            return;
        }
        if (listen_fd_ >= 0) {
            // shutdown 唤醒阻塞在 accept 的线程（close 不会）
#ifdef _WIN32
            ::shutdown(listen_fd_, SD_BOTH);
#else
            ::shutdown(listen_fd_, SHUT_RDWR);
#endif
            CLOSE_SOCKET(listen_fd_);
            listen_fd_ = -1;
        }
        if (accept_thread_.joinable()) {
            accept_thread_.join();
        }
    }

    std::string base_url() const { return "http://127.0.0.1:" + std::to_string(port_); }

    std::vector<std::pair<std::string, std::string>> requests() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return requests_;
    }

    /// 最近一次请求的头（键小写化；无请求为空 map）
    std::map<std::string, std::string> last_request_headers() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_headers_;
    }

    /// 最近一次请求头中的指定键（小写键），不存在返回空串
    std::string last_request_header(const std::string& lower_key) const {
        const auto headers = last_request_headers();
        const auto it = headers.find(lower_key);
        return it == headers.end() ? std::string() : it->second;
    }

    /// 各请求的请求体（与 requests() 一一对应；无体请求为空串）。
    /// 上传内容回读断言用（UI-CLOUD-002：PUT body == 本地文件字节）。
    std::vector<std::string> bodies() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return bodies_;
    }

private:
    void accept_loop() {
        while (running_.load()) {
            int client = ::accept(listen_fd_, nullptr, nullptr);
            if (client < 0) {
                return;  // listen fd 已关闭（stop）
            }
            handle_connection(client);
            CLOSE_SOCKET(client);
        }
    }

    void handle_connection(int client) {
        // 读到请求头结束（请求体随后按 Content-Length 继续收全——上传
        // 内容断言需要完整 body；无体请求 Content-Length 0 立即通过）
        std::string request;
        char buf[4096];
        while (request.find("\r\n\r\n") == std::string::npos) {
            int n = static_cast<int>(::recv(client, buf, sizeof(buf), 0));
            if (n <= 0) return;
            request.append(buf, static_cast<size_t>(n));
            if (request.size() > 64 * 1024) return;
        }

        // 请求行：METHOD SP PATH SP VERSION
        const std::string line = request.substr(0, request.find("\r\n"));
        const auto sp1 = line.find(' ');
        const auto sp2 = line.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) return;

        // 请求头解析（键小写化、值去首尾空格）
        std::map<std::string, std::string> request_headers;
        {
            size_t line_start = request.find("\r\n") + 2;
            while (line_start < request.size()) {
                const size_t line_end = request.find("\r\n", line_start);
                if (line_end == std::string::npos || line_end == line_start) break;
                const size_t colon = request.find(':', line_start);
                if (colon != std::string::npos && colon < line_end) {
                    std::string name = request.substr(line_start, colon - line_start);
                    size_t v_start = colon + 1;
                    while (v_start < line_end && request[v_start] == ' ') ++v_start;
                    std::string value = request.substr(v_start, line_end - v_start);
                    for (auto& c : name) {
                        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                    }
                    request_headers[name] = value;
                }
                line_start = line_end + 2;
            }
        }

        // 收全请求体（Content-Length 驱动；上限 1 MiB 防御异常大请求）。
        // chunked 不支持（浏览器请求全部带 Content-Length）
        std::string body;
        {
            const size_t header_end = request.find("\r\n\r\n") + 4;
            body = request.substr(header_end);
            long content_length = 0;
            const auto cl = request_headers.find("content-length");
            if (cl != request_headers.end()) {
                content_length = std::strtol(cl->second.c_str(), nullptr, 10);
            }
            if (content_length < 0) content_length = 0;
            if (content_length > 1024 * 1024) content_length = 1024 * 1024;
            while (static_cast<long>(body.size()) < content_length) {
                const int n = static_cast<int>(::recv(client, buf, sizeof(buf), 0));
                if (n <= 0) break;
                body.append(buf, static_cast<size_t>(n));
            }
            if (body.size() > static_cast<size_t>(content_length)) {
                body.resize(static_cast<size_t>(content_length));
            }
        }

        // 应答前登记（method/path/body 三者对齐；登记与读取同锁）
        {
            std::lock_guard<std::mutex> lock(mutex_);
            requests_.emplace_back(line.substr(0, sp1), line.substr(sp1 + 1, sp2 - sp1 - 1));
            bodies_.push_back(std::move(body));
            last_headers_ = request_headers;
        }

        const Response resp =
            raw_handler_
                ? raw_handler_(line.substr(0, sp1),
                               line.substr(sp1 + 1, sp2 - sp1 - 1),
                               request_headers)
                : handler_(line.substr(0, sp1),
                           line.substr(sp1 + 1, sp2 - sp1 - 1));
        // 自定义头与固定头冲突时（如 HEAD 用例自定 Content-Length）以自定义为准，
        // 重复且不一致的 Content-Length 会被 curl 拒绝（Weird server reply）
        const bool has_cl = resp.headers.count("Content-Length") > 0;
        const bool has_ct = resp.headers.count("Content-Type") > 0;
        std::string raw = "HTTP/1.1 " + std::to_string(resp.status) +
                          (resp.status < 400 ? " OK" : " Error") + "\r\n";
        if (!has_ct) {
            raw += "Content-Type: application/json\r\n";
        }
        if (!has_cl) {
            raw += "Content-Length: " + std::to_string(resp.body.size()) + "\r\n";
        }
        raw += "Connection: close\r\n";
        for (const auto& [k, v] : resp.headers) {
            raw += k + ": " + v + "\r\n";
        }
        raw += "\r\n" + resp.body;
        if (::send(client, raw.c_str(), raw.size(), 0) < 0) {
            return;
        }

        // 半关闭写端并排空读端：未读的请求体不排空就 close 会以 RST 收场，
        // 响应可能未及送达；Connection: close 下客户端读完即关，排空自然终止
#ifdef _WIN32
        ::shutdown(client, SD_SEND);
        DWORD timeout_ms = 2000;
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
                     reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
#else
        ::shutdown(client, SHUT_WR);
        timeval tv{};
        tv.tv_sec = 2;
        ::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
        while (::recv(client, buf, sizeof(buf), 0) > 0) {
        }
    }

    Handler handler_;
    RawHandler raw_handler_;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> running_{false};
    std::thread accept_thread_;
    mutable std::mutex mutex_;
    std::vector<std::pair<std::string, std::string>> requests_;
    std::vector<std::string> bodies_;
    std::map<std::string, std::string> last_headers_;  // 最近一次请求头（小写键）
};

#endif  // FALCON_STORAGE_TESTS_MOCK_HTTP_SERVER_HPP
