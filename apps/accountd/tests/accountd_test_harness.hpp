#pragma once

// ============================================================================
// falcon-accountd 测试 harness：进程内 Drogon app（port=0）+ 裸 socket HTTP
//
// AccountdEnv     —— app() 单例进程内嵌启动（§6 测试总约定：addListener
//                    ("127.0.0.1", 0) + getListeners() 读回实际端口），
//                    gtest 全局环境一次起停；控制器静态注册在链接期完成。
// http_request    —— 裸 socket HTTP/1.1；请求恒带 Connection: close
//                    （读到 EOF 即完整应答，免 Content-Length 拼装）。
// register_auth   —— Authorization: Bearer 头便捷拼装（M1 会话面用）。
//
// 形制母本：apps/swarmd/tests/swarm_rdv_harness.hpp（裸 socket HTTP +
// wait_until 有界轮询 + Winsock 映射）。
// ============================================================================

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using accountd_socket_t = SOCKET;
using accountd_recv_size_t = int;
static void accountd_test_ensure_winsock() {
    static std::once_flag once;
    std::call_once(once, []() { WSADATA data{}; WSAStartup(MAKEWORD(2, 2), &data); });
}
static void accountd_socket_close(accountd_socket_t fd) { ::closesocket(fd); }
static bool accountd_socket_invalid(accountd_socket_t fd) { return fd == INVALID_SOCKET; }
// select()'s first argument means "max fd + 1" on POSIX but is a raw SOCKET
// handle on Windows, and its return codes differ too. The loopback client
// is small and the harness never needs multiplexing, so a blocking recv()
// guarded by SO_RCVTIMEO gives the same wait-then-read semantics on every
// platform with one code path.
static void accountd_socket_set_recv_timeout_ms(accountd_socket_t fd, int ms) {
    const DWORD tv = static_cast<DWORD>(ms);
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using accountd_socket_t = int;
using accountd_recv_size_t = ssize_t;
static void accountd_test_ensure_winsock() {}
static void accountd_socket_close(accountd_socket_t fd) { ::close(fd); }
static bool accountd_socket_invalid(accountd_socket_t fd) { return fd < 0; }
static void accountd_socket_set_recv_timeout_ms(accountd_socket_t fd, int ms) {
    timeval tv{};
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
}
#endif

#include <drogon/HttpAppFramework.h>

#include "health_controller.hpp"

namespace falcon::accountd::test {

// ---------------------------------------------------------------------------
// 进程内 app 生命周期（单例：一个测试二进制一次起停）
// ---------------------------------------------------------------------------
class AccountdEnv : public ::testing::Environment {
public:
    void SetUp() override
    {
        accountd_test_ensure_winsock();
        // 钉住控制器 .o：否则测试 TU 不引用它们，路由注册整体被丢弃
        falcon::accountd::force_link_controllers();
        drogon::app().setLogLevel(trantor::Logger::kWarn);
        drogon::app().setThreadNum(2);
        drogon::app().addListener("127.0.0.1", 0);
        run_thread_ = std::thread([] { drogon::app().run(); });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (drogon::app().getListeners().empty()) {
            if (std::chrono::steady_clock::now() > deadline) {
                std::fprintf(stderr, "accountd env: listener never came up\n");
                std::exit(2);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        port_ = drogon::app().getListeners().front().toPort();
    }

    void TearDown() override
    {
        drogon::app().quit();
        if (run_thread_.joinable()) {
            run_thread_.join();
        }
    }

    uint16_t port() const { return port_; }

private:
    std::thread run_thread_;
    uint16_t port_ = 0;
};

/// gtest 全局环境注册 + 全局端口读取（各测试直接调用）
inline AccountdEnv* register_accountd_env()
{
    static AccountdEnv* env = [] {
        auto* env = new AccountdEnv;
        ::testing::AddGlobalTestEnvironment(env);
        return env;
    }();
    return env;
}

inline uint16_t accountd_port()
{
    return register_accountd_env()->port();
}

/// 静态自注册：gtest 只认 main()（RUN_ALL_TESTS）之前注册的环境，
/// 测试体内注册会被静默忽略（port 恒 0）；inline 变量在静态初始化期
/// 完成注册，早于 main
inline const bool accountd_env_auto_register = register_accountd_env();

// ---------------------------------------------------------------------------
// 裸 socket HTTP 客户端（Connection: close：读到 EOF 即完整应答）
// ---------------------------------------------------------------------------
struct HttpResponse
{
    int status = 0;
    std::map<std::string, std::string> headers;  // 键已转小写
    std::string body;
};

/// 已收数据是否构成完整应答（EOF 之外的提前收口判定）
inline bool response_complete(const std::string& raw)
{
    const auto head_end = raw.find("\r\n\r\n");
    if (head_end == std::string::npos) {
        return false;
    }
    const std::string head = raw.substr(0, head_end);
    const auto sp1 = head.find(' ');
    const int status = sp1 == std::string::npos
                           ? 0
                           : std::atoi(head.c_str() + sp1 + 1);
    if (status == 204 || status == 304 || (status >= 100 && status < 200)) {
        return true;  // 无体响应
    }
    const auto cl = head.find("Content-Length:");
    if (cl == std::string::npos) {
        return false;
    }
    const auto eol = head.find("\r\n", cl);
    const std::string value = head.substr(
        cl + sizeof("Content-Length:") - 1,
        eol == std::string::npos ? std::string::npos : eol - cl -
                                                          sizeof("Content-Length:") + 1);
    const long len = std::atol(value.c_str());
    return raw.size() - (head_end + 4) >= static_cast<size_t>(len);
}

inline HttpResponse http_request(
    uint16_t port, const char* method, const char* path,
    const std::string& body = std::string(),
    const std::vector<std::pair<std::string, std::string>>& extra_headers = {})
{
    accountd_test_ensure_winsock();
    accountd_socket_t fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (accountd_socket_invalid(fd)) {
        return {};
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(0x7F000001);  // 127.0.0.1
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        accountd_socket_close(fd);
        return {};
    }

    std::string req = std::string(method) + " " + path + " HTTP/1.1\r\n";
    req += "Host: 127.0.0.1\r\n";
    req += "Connection: close\r\n";
    for (const auto& [k, v] : extra_headers) {
        req += k + ": " + v + "\r\n";
    }
    req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n";
    req += body;
    // Windows: send() takes an int length (SOCKET is a handle); POSIX takes
    // size_t. The loopback request is tiny, so a plain cast is safe either way;
    // the type is picked per platform to stay conversion-warning clean.
    #ifdef _WIN32
    const int req_len = static_cast<int>(req.size());
#else
    const size_t req_len = req.size();
#endif
    if (::send(fd, req.data(), req_len, 0) < 0) {
        accountd_socket_close(fd);
        return {};
    }

    HttpResponse out;
    std::string raw;
    char buf[4096];
    accountd_socket_set_recv_timeout_ms(fd, 100);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (;;) {
        // Response completeness: close on EOF, or once headers are in and the
        // body is either absent (204/304, no Content-Length, server sends no
        // FIN) or has already arrived in full.
        if (response_complete(raw)) break;
        const accountd_recv_size_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n == 0) break;  // peer closed: full response in `raw`
        if (n < 0) {
            if (std::chrono::steady_clock::now() > deadline) break;
            continue;  // timeout/would-block: poll again until the deadline
        }
        raw.append(buf, static_cast<size_t>(n));
    }
    accountd_socket_close(fd);

    const auto head_end = raw.find("\r\n\r\n");
    if (head_end == std::string::npos) {
        return out;
    }
    const std::string head = raw.substr(0, head_end);
    out.body = raw.substr(head_end + 4);

    // 状态行：HTTP/1.1 200 OK
    const auto sp1 = head.find(' ');
    const auto sp2 = head.find(' ', sp1 + 1);
    if (sp1 != std::string::npos && sp2 != std::string::npos) {
        out.status = std::atoi(head.c_str() + sp1 + 1);
    }
    // 头部逐行（键转小写；续行折叠不支持——测试面响应无 obs-fold）
    size_t line = head.find("\r\n") + 2;
    while (line < head.size()) {
        const auto eol = head.find("\r\n", line);
        const std::string kv =
            head.substr(line, eol == std::string::npos ? std::string::npos : eol - line);
        const auto colon = kv.find(':');
        if (colon != std::string::npos) {
            std::string key = kv.substr(0, colon);
            for (char& c : key) c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
            size_t vbegin = colon + 1;
            while (vbegin < kv.size() && kv[vbegin] == ' ') ++vbegin;
            out.headers[key] = kv.substr(vbegin);
        }
        if (eol == std::string::npos) break;
        line = eol + 2;
    }
    return out;
}

/// Authorization: Bearer 头便捷拼装
inline std::pair<std::string, std::string> bearer(const std::string& token)
{
    return {"Authorization", "Bearer " + token};
}

} // namespace falcon::accountd::test
