#include "rpc/json_rpc_server.hpp"
#include "rpc/browse_service.hpp"  // Web 端目录浏览（todo NAS-011）
#include "rpc/pairing_service.hpp" // Web 端设备配对（todo NAS-012）
#include "rpc/json_rpc_client.hpp" // DDC-004a 发起侧生产同形泵
#include "rpc/device_connection_service.hpp"  // 设备连接状态（todo DDC-005a）
#include "rpc/transfer_service.hpp"           // 设备传送（todo DDC-005b）
#include "rpc/web_console_assets.hpp"

#include <falcon/protocols/file_hash.hpp>
#include "legacy_test_session.hpp"  // FileHasher (final hash reconciliation)
#include <falcon/protocols/net/device_permission.hpp>  // DDC-008a 授权表门

#include <csignal>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <array>
#include <cctype>
#include <cstring>
#include <memory>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#endif

#include <filesystem>
#include <fstream>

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
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <random>
#include <optional>
#include <string>
#include <thread>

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

using json = nlohmann::json;

json rpc_outcome_json(falcon::daemon::rpc::RpcDispatchOutcome outcome) {
    if (auto* value = std::get_if<json>(&outcome)) return std::move(*value);
    const auto& failure = std::get<falcon::daemon::rpc::RpcDispatchFailure>(outcome);
    return json{{"error", {{"code", failure.code}, {"message", failure.message}}}};
}

#ifdef _WIN32
using recv_send_size_t = int;
static int socket_close(int fd) { return ::closesocket(static_cast<SOCKET>(fd)); }
static void ensure_winsock_started() {
    static std::once_flag once;
    std::call_once(once, []() {
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
    });
}
#else
using recv_send_size_t = ssize_t;
static int socket_close(int fd) { return ::close(fd); }
static void ensure_winsock_started() {}
#endif

#ifdef _WIN32
namespace {
// 回环 UDP/TCP 助手直接调 socket API：任何 helper 第一次用 socket 前都要
// 完成 WSAStartup，否则 ::socket 返回 WSANOTINITIALISED。用静态对象兜底。
struct WinsockBootstrap {
    WinsockBootstrap() { ensure_winsock_started(); }
};
WinsockBootstrap g_winsock_bootstrap;
} // namespace
#endif

struct ScopedFd {
    int fd = -1;
    ~ScopedFd() {
        if (fd >= 0) socket_close(fd);
    }
    ScopedFd() = default;
    explicit ScopedFd(int f) : fd(f) {}
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
};

static bool send_all(int fd, const std::string& data) {
    std::size_t off = 0;
    while (off < data.size()) {
        // POSIX send 的长度参数是 size_t，Windows 是 int
        const auto chunk_len = static_cast<
#ifdef _WIN32
            int
#else
            std::size_t
#endif
            >(data.size() - off);
        recv_send_size_t n = ::send(fd, data.data() + off, chunk_len, 0);
        if (n <= 0) return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}

static std::optional<std::string> recv_all(int fd) {
    std::string buf;
    char tmp[4096];
    while (true) {
        recv_send_size_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n == 0) break;
        if (n < 0) return std::nullopt;
        buf.append(tmp, tmp + n);
        if (buf.size() > 1024 * 1024) return std::nullopt;
    }
    return buf;
}

static std::optional<std::string> extract_body(const std::string& http) {
    const std::string sep = "\r\n\r\n";
    auto pos = http.find(sep);
    if (pos == std::string::npos) return std::nullopt;
    return http.substr(pos + sep.size());
}

static ScopedFd connect_loopback(uint16_t port) {
    ensure_winsock_started();
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    for (int attempt = 0; attempt < 50; ++attempt) {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return ScopedFd{};

        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            return ScopedFd{fd};
        }
        socket_close(fd);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return ScopedFd{};
}

static json jsonrpc_call(const std::string& host, uint16_t port, const json& req) {
    (void)host;
    ScopedFd fd = connect_loopback(port);
    EXPECT_GE(fd.fd, 0);

    const std::string body = req.dump();
    std::string http;
    http += "POST /jsonrpc HTTP/1.1\r\n";
    http += "Host: 127.0.0.1\r\n";
    http += "Content-Type: application/json\r\n";
    http += "Connection: close\r\n";
    http += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    http += body;

    EXPECT_TRUE(send_all(fd.fd, http));
    auto resp = recv_all(fd.fd);
    EXPECT_TRUE(resp.has_value());
    auto body_out = extract_body(*resp);
    EXPECT_TRUE(body_out.has_value());
    return json::parse(*body_out);
}

/// DDC-008b/008c 能力门测试用：同 jsonrpc_call，可附 X-Falcon-Device
/// 自报身份头（device_id 空 = 不带头）
static json jsonrpc_call_as_device(const std::string& host, uint16_t port,
                                   const json& req,
                                   const std::string& device_id) {
    (void)host;
    ScopedFd fd = connect_loopback(port);
    EXPECT_GE(fd.fd, 0);

    const std::string body = req.dump();
    std::string http;
    http += "POST /jsonrpc HTTP/1.1\r\n";
    http += "Host: 127.0.0.1\r\n";
    http += "Content-Type: application/json\r\n";
    if (!device_id.empty()) {
        http += "X-Falcon-Device: " + device_id + "\r\n";
    }
    http += "Connection: close\r\n";
    http += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    http += body;

    EXPECT_TRUE(send_all(fd.fd, http));
    auto resp = recv_all(fd.fd);
    EXPECT_TRUE(resp.has_value());
    auto body_out = extract_body(*resp);
    EXPECT_TRUE(body_out.has_value());
    return json::parse(*body_out);
}

} // namespace

TEST(JsonRpcServerTest, ListMethods) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret.clear();
    cfg.allow_origin_all = false;

    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());
    ASSERT_NE(server.port(), 0);

    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "system.listMethods"}, {"params", json::array()}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);

    ASSERT_TRUE(resp.contains("result"));
    ASSERT_TRUE(resp["result"].is_array());

    bool found_add = false;
    for (const auto& m : resp["result"]) {
        if (m.is_string() && m.get<std::string>() == "falcon.task.create") {
            found_add = true;
        }
    }
    EXPECT_TRUE(found_add);

    server.stop();
}

TEST(JsonRpcServerTest, DispatchOutcomeSeparatesSuccessAndUnknownMethodFailure) {
    using falcon::daemon::rpc::JsonRpcServer;
    falcon::DownloadEngine engine;
    JsonRpcServer server(&engine, {});

    auto success = server.dispatch_rpc("system.listMethods", json::array());
    EXPECT_TRUE(std::holds_alternative<json>(success));
    auto failure = server.dispatch_rpc("falcon.methodDoesNotExist", json::array());
    ASSERT_TRUE(std::holds_alternative<JsonRpcServer::DispatchFailure>(failure));
    EXPECT_EQ(std::get<JsonRpcServer::DispatchFailure>(failure).code, -32601);
}

TEST(JsonRpcServerTest, DispatchOutcomePreservesErrorFieldInSwarmPayload) {
    using falcon::daemon::rpc::JsonRpcServer;
    falcon::DownloadEngine engine;
    JsonRpcServer server(&engine, {});
    server.set_swarm_status_handler([] {
        return json{{"error", "provider diagnostic"}, {"enabled", true}};
    });
    auto outcome = server.dispatch_rpc("falcon.swarm.status", json::array());
    ASSERT_TRUE(std::holds_alternative<json>(outcome));
    EXPECT_EQ(std::get<json>(outcome)["error"], "provider diagnostic");
}

TEST(JsonRpcServerTest, MulticallKeepsPerMethodFailureSeparateFromSuccess) {
    using falcon::daemon::rpc::JsonRpcServer;
    falcon::DownloadEngine engine;
    JsonRpcServer server(&engine, {});
    const json calls = json::array({
        json{{"methodName", "system.listMethods"},
             {"params", json::array()}},
        json{{"methodName", "falcon.methodDoesNotExist"},
             {"params", json::array()}},
    });
    auto outcome = server.dispatch_rpc("system.multicall", json::array({calls}));
    ASSERT_TRUE(std::holds_alternative<json>(outcome));
    const auto& results = std::get<json>(outcome);
    ASSERT_EQ(results.size(), 2u);
    EXPECT_TRUE(results[0].is_array());
    EXPECT_EQ(results[1]["code"], -32601);
}

TEST(JsonRpcServerTest, SecretTokenRequired) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "s3cr3t";

    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    // Missing token => Unauthorized
    json req1 = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "system.listMethods"}, {"params", json::array()}};
    json resp1 = jsonrpc_call("127.0.0.1", server.port(), req1);
    ASSERT_TRUE(resp1.contains("error"));
    EXPECT_EQ(resp1["error"]["code"], -32001);

    // Correct token => OK
    json req2 = {{"jsonrpc", "2.0"},
                {"id", 2},
                {"method", "system.listMethods"},
                {"params", json::array({"token:s3cr3t"})}};
    json resp2 = jsonrpc_call("127.0.0.1", server.port(), req2);
    ASSERT_TRUE(resp2.contains("result"));

    server.stop();
}

TEST(JsonRpcServerTest, SwarmStatusSetShareHandlers) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret.clear();

    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    // status 处理器：返回 announcer 快照载荷
    server.set_swarm_status_handler([]() {
        return json{{"enabled", true},
                    {"registered", true},
                    {"node_id", "abc123"},
                    {"session", "s-xyz"},
                    {"announced_count", 3},
                    {"queue_depth", 1}};
    });

    // setShare 处理器：记录 bool 入参，回显快照
    std::mutex share_mutex;
    std::optional<bool> share_arg;
    server.set_swarm_share_handler([&share_mutex, &share_arg](bool enabled) {
        std::lock_guard<std::mutex> lock(share_mutex);
        share_arg = enabled;
        return json{{"enabled", enabled},
                    {"registered", false},
                    {"node_id", "abc123"},
                    {"session", ""},
                    {"announced_count", 0},
                    {"queue_depth", 0}};
    });

    // status 往返
    json req_status = {{"jsonrpc", "2.0"},
                       {"id", 10},
                       {"method", "falcon.swarm.status"},
                       {"params", json::array()}};
    json resp_status = jsonrpc_call("127.0.0.1", server.port(), req_status);
    ASSERT_TRUE(resp_status.contains("result"));
    EXPECT_EQ(resp_status["result"]["enabled"], true);
    EXPECT_EQ(resp_status["result"]["registered"], true);
    EXPECT_EQ(resp_status["result"]["node_id"], "abc123");
    EXPECT_EQ(resp_status["result"]["session"], "s-xyz");
    EXPECT_EQ(resp_status["result"]["announced_count"], 3);
    EXPECT_EQ(resp_status["result"]["queue_depth"], 1);

    // setShare 合法参数到达处理器
    json req_share = {{"jsonrpc", "2.0"},
                      {"id", 11},
                      {"method", "falcon.swarm.setShare"},
                      {"params", json::array({json{{"enabled", false}}})}};
    json resp_share = jsonrpc_call("127.0.0.1", server.port(), req_share);
    ASSERT_TRUE(resp_share.contains("result"));
    {
        std::lock_guard<std::mutex> lock(share_mutex);
        ASSERT_TRUE(share_arg.has_value());
        EXPECT_FALSE(*share_arg);
    }
    EXPECT_EQ(resp_share["result"]["enabled"], false);

    // 参数形状错误 => -32602（空 params / enabled 非 bool / 缺 enabled）
    json bad1 = {{"jsonrpc", "2.0"},
                 {"id", 12},
                 {"method", "falcon.swarm.setShare"},
                 {"params", json::array()}};
    EXPECT_EQ(jsonrpc_call("127.0.0.1", server.port(), bad1)["error"]["code"], -32602);

    json bad2 = {{"jsonrpc", "2.0"},
                 {"id", 13},
                 {"method", "falcon.swarm.setShare"},
                 {"params", json::array({json{{"enabled", "true"}}})}};
    EXPECT_EQ(jsonrpc_call("127.0.0.1", server.port(), bad2)["error"]["code"], -32602);

    json bad3 = {{"jsonrpc", "2.0"},
                 {"id", 14},
                 {"method", "falcon.swarm.setShare"},
                 {"params", json::array({json{{"other", true}}})}};
    EXPECT_EQ(jsonrpc_call("127.0.0.1", server.port(), bad3)["error"]["code"], -32602);

    server.stop();
}

TEST(JsonRpcServerTest, SwarmHandlersUnsetFailsCleanly) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret.clear();

    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    // 处理器未接线（swarm 支持缺席构建）=> 业务错误 -32603 而非崩溃
    json req_status = {{"jsonrpc", "2.0"},
                       {"id", 1},
                       {"method", "falcon.swarm.status"},
                       {"params", json::array()}};
    EXPECT_EQ(jsonrpc_call("127.0.0.1", server.port(), req_status)["error"]["code"], -32603);

    json req_share = {{"jsonrpc", "2.0"},
                      {"id", 2},
                      {"method", "falcon.swarm.setShare"},
                      {"params", json::array({json{{"enabled", true}}})}};
    EXPECT_EQ(jsonrpc_call("127.0.0.1", server.port(), req_share)["error"]["code"], -32603);

    server.stop();
}

// ---- GET /web 内嵌 Web 控制台（todo NAS-010）----
// 页面壳公开（不含任何密钥）：200 + text/html + 标记脚本；认证完全走
// JSON-RPC 的 token 闸门。未知 GET 路径仍 404。
TEST(JsonRpcServerWebConsoleTest, ServesEmbeddedConsoleWithoutAuth) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "web-console-secret";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    ScopedFd fd = connect_loopback(server.port());
    ASSERT_GE(fd.fd, 0);
    const std::string http =
        "GET /web HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    ASSERT_TRUE(send_all(fd.fd, http));
    const auto resp = recv_all(fd.fd);
    ASSERT_TRUE(resp.has_value());
    EXPECT_NE(resp->find("HTTP/1.1 200"), std::string::npos);
    EXPECT_NE(resp->find("text/html"), std::string::npos);
    auto body = extract_body(*resp);
    ASSERT_TRUE(body.has_value());
    EXPECT_NE(body->find("falcon-web-console"), std::string::npos);
    EXPECT_NE(body->find("falcon.task.create"), std::string::npos);
    // 响应整体不得携带配置口令（页面壳公开的前提）
    EXPECT_EQ(resp->find("web-console-secret"), std::string::npos);
}

TEST(JsonRpcServerWebConsoleTest, TrailingSlashServedAndUnknownGetStill404) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    {
        ScopedFd fd = connect_loopback(server.port());
        ASSERT_GE(fd.fd, 0);
        const std::string http =
            "GET /web/ HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
        ASSERT_TRUE(send_all(fd.fd, http));
        const auto resp = recv_all(fd.fd);
        ASSERT_TRUE(resp.has_value());
        EXPECT_NE(resp->find("HTTP/1.1 200"), std::string::npos);
        EXPECT_NE(resp->find("falcon-web-console"), std::string::npos);
    }
    {
        ScopedFd fd = connect_loopback(server.port());
        ASSERT_GE(fd.fd, 0);
        const std::string http =
            "GET /definitely-not-here HTTP/1.1\r\nHost: 127.0.0.1\r\n"
            "Connection: close\r\n\r\n";
        ASSERT_TRUE(send_all(fd.fd, http));
        const auto resp = recv_all(fd.fd);
        ASSERT_TRUE(resp.has_value());
        // 非 POST 请求在 POST-only 检查处 405（既有行为，先于路径判定）
        EXPECT_NE(resp->find("HTTP/1.1 405"), std::string::npos);
    }
}

// ==== Web 端目录浏览（todo NAS-011）========================================

namespace {

/// 每个 browse 测试独立临时根（gtest_discover_tests 一用例一进程，目录名
/// 带 pid 防并发兄弟进程踩踏——KB lessons/parallel-case-tests-need-unique-
/// fixture-paths 同族纪律）
struct BrowseTempRoot {
    std::filesystem::path root;

    explicit BrowseTempRoot(const std::string& tag) {
        root = std::filesystem::temp_directory_path()
               / ("falcon-browse-" + tag + "-" + std::to_string(getpid()));
        std::filesystem::remove_all(root);  // 上轮残留清理
        std::filesystem::create_directories(root / "reports");
        {
            std::ofstream f(root / "hello.txt");
            f << "falcon-browse-fixture";
        }
        {
            std::ofstream f(root / "reports" / "q4.csv");
            f << "month,bytes\n";
        }
    }
    ~BrowseTempRoot() { std::filesystem::remove_all(root); }
};

/// 最小 WebDAV mock：任何 PROPFIND 都回同一 207 multistatus（根自身 +
/// davdir 目录 + davfile.txt 文件）。WebDavBrowser 的 Depth:0 连接探测
/// 与 Depth:1 列表同形应答，两阶段都满足。读完 Content-Length 全量请求
/// 再应答（防响应早于请求收完触发 RST）。
class DavMockServer {
public:
    bool start() {
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) return false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            return false;
        }
        if (::listen(fd_, 8) != 0) return false;
        // 非阻塞监听 + poll 轮询：stop() 关 fd 不会唤醒阻塞中的 accept
        //（Linux 语义），轮询才保证 join 能收尾
        // 非阻塞监听：POSIX 用 fcntl，Windows 用 ioctlsocket（FIONBIO）
#ifdef _WIN32
        u_long mode = 1;
        if (::ioctlsocket(fd_, FIONBIO, &mode) != 0) {
            return false;
        }
#else
        const int flags = ::fcntl(fd_, F_GETFL, 0);
        if (flags < 0
            || ::fcntl(fd_, F_SETFL, flags | O_NONBLOCK) != 0) {
            return false;
        }
#endif
        socklen_t len = sizeof(addr);
        if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            return false;
        }
        port_ = ntohs(addr.sin_port);
        thread_ = std::thread([this] { serve_loop(); });
        return true;
    }

    uint16_t port() const { return port_; }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stop_ = true;
        }
        socket_close(fd_);
        if (thread_.joinable()) thread_.join();
    }

    ~DavMockServer() { stop(); }

private:
    static std::string response_body() {
        static const std::string xml =
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
            "<d:multistatus xmlns:d=\"DAV:\">"
            "<d:response><d:href>/</d:href><d:propstat><d:prop>"
            "<d:resourcetype><d:collection/></d:resourcetype>"
            "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
            "</d:response>"
            "<d:response><d:href>/davdir/</d:href>"
            "<d:propstat><d:prop>"
            "<d:resourcetype><d:collection/></d:resourcetype>"
            "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
            "</d:response>"
            "<d:response><d:href>/davfile.txt</d:href>"
            "<d:propstat><d:prop><d:resourcetype/>"
            "<d:getcontentlength>2048</d:getcontentlength></d:prop>"
            "<d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
            "</d:response></d:multistatus>";
        return "HTTP/1.1 207 Multi-Status\r\n"
               "Content-Type: application/xml\r\n"
               "Content-Length: " + std::to_string(xml.size()) + "\r\n"
               "Connection: close\r\n\r\n" + xml;
    }

    /// recv 包一层：Windows 上 accept 出来的 socket 可能沿用监听端的非阻塞模式
    /// （FIONBIO 生效后 recv 直接返回 WSAEWOULDBLOCK），这里等数据可读再重试。
    static recv_send_size_t recv_wait(int client, char* buf, int len) {
        for (;;) {
            const recv_send_size_t n = ::recv(client, buf, len, 0);
#ifdef _WIN32
            if (n == -1 && ::WSAGetLastError() == WSAEWOULDBLOCK) {
                fd_set rfds;
                FD_ZERO(&rfds);
                FD_SET(client, &rfds);
                timeval tv{0, 1000};
                ::select(0, &rfds, nullptr, nullptr, &tv);
                continue;
            }
#endif
            return n;
        }
    }
    void serve_one(int client) {
        // 读完头部取 Content-Length，再把 body 读完（PROPFIND 带 XML 体）
        std::string data;
        char buf[4096];
        while (data.find("\r\n\r\n") == std::string::npos) {
            const recv_send_size_t n = recv_wait(client, buf, sizeof(buf));
            if (n <= 0) {
                socket_close(client);
                return;
            }
            data.append(buf, buf + n);
        }
        std::size_t content_length = 0;
        const auto head_end = data.find("\r\n\r\n");
        const std::string lower =
            data.substr(0, head_end + 4);
        std::size_t pos = 0;
        while ((pos = lower.find("Content-Length:", pos))
               != std::string::npos) {
            content_length = static_cast<std::size_t>(
                std::atoi(lower.c_str() + pos + 15));
            break;
        }
        while (data.size() < head_end + 4 + content_length) {
            const recv_send_size_t n = recv_wait(client, buf, sizeof(buf));
            if (n <= 0) break;
            data.append(buf, buf + n);
        }
        const std::string resp = response_body();
        std::size_t off = 0;
        while (off < resp.size()) {
            const recv_send_size_t n =
                ::send(client, resp.data() + off,
                       static_cast<recv_send_size_t>(resp.size() - off), 0);
            if (n <= 0) break;
            off += static_cast<std::size_t>(n);
        }
        socket_close(client);
    }

    void serve_loop() {
        while (true) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (stop_) return;
            }
            // 200ms 轮询：stop() 关 fd 不保证唤醒阻塞 accept，轮询才收得住
#ifdef _WIN32
            WSAPOLLFD p{};
            p.fd = fd_;
            p.events = POLLIN;
            const int ready = ::WSAPoll(&p, 1, 200);
#else
            pollfd p{};
            p.fd = fd_;
            p.events = POLLIN;
            const int ready = ::poll(&p, 1, 200);
#endif
            if (ready <= 0) continue;
            const int client = ::accept(fd_, nullptr, nullptr);
            if (client < 0) {
                if (stop_) return;
                continue;
            }
            serve_one(client);
        }
    }

    int fd_ = -1;
    uint16_t port_ = 0;
    std::thread thread_;
    std::mutex mutex_;
    bool stop_ = false;
};

} // namespace

TEST(JsonRpcServerBrowseTest, ListDirListsAndNavigatesWithinRoot) {
    BrowseTempRoot root("listdir");
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";  // token:t 才会被剥离（空口令下不剥，会落到业务参数）
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::BrowseService service(root.root.generic_string());
    server.set_browse_service(&service);
    ASSERT_TRUE(server.start());

    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.listDir"},
                {"params", json::array({"token:t", "/"})}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("result"));
    EXPECT_EQ(resp["result"]["path"], "/");
    const json& entries = resp["result"]["entries"];
    ASSERT_EQ(entries.size(), 2u);
    // 目录在前按名排序
    EXPECT_EQ(entries[0]["name"], "reports");
    EXPECT_EQ(entries[0]["type"], "dir");
    EXPECT_EQ(entries[1]["name"], "hello.txt");
    EXPECT_EQ(entries[1]["type"], "file");

    // 子目录下钻
    json sub = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.listDir"},
                {"params", json::array({"token:t", "/reports"})}};
    json sub_resp = jsonrpc_call("127.0.0.1", server.port(), sub);
    ASSERT_TRUE(sub_resp.contains("result"));
    EXPECT_EQ(sub_resp["result"]["entries"].size(), 1u);
    EXPECT_EQ(sub_resp["result"]["entries"][0]["name"], "q4.csv");
}

TEST(JsonRpcServerBrowseTest, ListDirRejectsEscapesAndMissingDirs) {
    BrowseTempRoot root("escape");
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";  // token:t 才会被剥离（空口令下不剥，会落到业务参数）
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::BrowseService service(root.root.generic_string());
    server.set_browse_service(&service);
    ASSERT_TRUE(server.start());

    // 词法越界（.. 穿透根）
    json esc = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.listDir"},
                {"params", json::array({"token:t", "/../../etc"})}};
    json esc_resp = jsonrpc_call("127.0.0.1", server.port(), esc);
    ASSERT_TRUE(esc_resp.contains("error"));
    EXPECT_EQ(esc_resp["error"]["code"], -32000);

    // 不存在的目录
    json missing = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.listDir"},
                    {"params", json::array({"token:t", "/no-such-dir"})}};
    json missing_resp = jsonrpc_call("127.0.0.1", server.port(), missing);
    ASSERT_TRUE(missing_resp.contains("error"));
    EXPECT_EQ(missing_resp["error"]["code"], -32000);

    // 形状不对的参数（token 之后的业务参数缺失 → 分发层 -32602；
    // params 完全为空在 token 闸门就被 -32001 拦下，到不了这里）
    json bad = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.listDir"},
                {"params", json::array({"token:t"})}};
    EXPECT_EQ(jsonrpc_call("127.0.0.1", server.port(), bad)["error"]["code"],
              -32602);
}

TEST(JsonRpcServerBrowseTest, DisabledRootAndUnsetServiceReportCleanly) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    // 服务未注入（旧构建 / 未接 main）→ -32603，与 trash 族同语义
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.listDir"},
                {"params", json::array({"token:t", "/"})}};
    EXPECT_EQ(jsonrpc_call("127.0.0.1", server.port(), req)["error"]["code"],
              -32603);
}

TEST(JsonRpcServerBrowseTest, DisabledRootErrorsWhenInjected) {
    BrowseTempRoot root("disabled");
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::BrowseService service("");  // 空 = 浏览禁用
    server.set_browse_service(&service);
    ASSERT_TRUE(server.start());

    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.listDir"},
                {"params", json::array({"token:t", "/"})}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32000);
    EXPECT_NE(resp["error"]["message"].get<std::string>().find("disabled"),
              std::string::npos);
}

TEST(JsonRpcServerBrowseTest, ListStoragesOmitsCredentials) {
    BrowseTempRoot root("storages");
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "browse-secret";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);

    falcon::daemon::rpc::BrowseStorageDef dav;
    dav.name = "nasdav";
    dav.type = "webdav";
    dav.endpoint = "http://127.0.0.1:1/dav";
    dav.username = "dav-user";
    dav.password = "dav-pass-here";
    falcon::daemon::rpc::BrowseStorageDef bucket;
    bucket.name = "coldstore";
    bucket.type = "s3";
    bucket.access_key = "AKIDEXAMPLE";
    bucket.secret_key = "s3-secret-here";
    bucket.region = "us-east-1";
    bucket.bucket = "falcon-e2e";
    falcon::daemon::rpc::BrowseStorageDef bogus;
    bogus.name = "bogus";
    bogus.type = "nfs";  // 构造期过滤（告警路径在 config 层）
    falcon::daemon::rpc::BrowseService service(root.root.generic_string(),
                                               {dav, bucket, bogus});
    server.set_browse_service(&service);
    ASSERT_TRUE(server.start());

    json req = {{"jsonrpc", "2.0"}, {"id", 1},
                {"method", "falcon.listStorages"},
                {"params", json::array({"token:browse-secret"})}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("result"));
    ASSERT_EQ(resp["result"].size(), 2u);
    EXPECT_EQ(resp["result"][0]["name"], "nasdav");
    EXPECT_EQ(resp["result"][0]["type"], "webdav");
    EXPECT_EQ(resp["result"][1]["name"], "coldstore");
    EXPECT_EQ(resp["result"][1]["type"], "s3");
    // 应答整体不得回显任何凭据
    const std::string dump = resp.dump();
    EXPECT_EQ(dump.find("dav-pass-here"), std::string::npos);
    EXPECT_EQ(dump.find("s3-secret-here"), std::string::npos);
    EXPECT_EQ(dump.find("AKIDEXAMPLE"), std::string::npos);
}

TEST(JsonRpcServerBrowseTest, ListStorageDirSftpUnreachableClassified) {
    BrowseTempRoot root("sftp-unreach");
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);

    // SFTP 存储定义：endpoint 指向立即拒连的端口（127.0.0.1:1）——
    // 连接失败按 ConnectionStatus::Unreachable 细分回显
    falcon::daemon::rpc::BrowseStorageDef def;
    def.name = "boxesftp";
    def.type = "sftp";
    def.endpoint = "sftp://127.0.0.1:1/home";
    def.username = "u";
    def.password = "p";
    def.timeout_seconds = 1;
    falcon::daemon::rpc::BrowseService service(root.root.generic_string(),
                                               {def});
    server.set_browse_service(&service);
    ASSERT_TRUE(server.start());

    json req = {{"jsonrpc", "2.0"}, {"id", 1},
                {"method", "falcon.listStorageDir"},
                {"params", json::array({"token:t", "boxesftp", "/"})}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32000);
#ifdef FALCON_TEST_SFTP_BROWSER
    EXPECT_NE(std::string(resp["error"]["message"])
                  .find("Storage unreachable"),
              std::string::npos)
        << resp["error"]["message"].dump();
#else
    EXPECT_EQ(resp["error"]["message"], "Storage browsing unavailable for type: sftp");
#endif
}

TEST(JsonRpcServerBrowseTest, ListStorageDirSmbUnreachableClassified) {
    BrowseTempRoot root("smb-unreach");
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);

    // SMB 存储定义：endpoint 指向立即拒连的端口（127.0.0.1:1）——
    // 连接失败按 ConnectionStatus::Unreachable 细分回显（URL 须含
    // 共享名：缺共享名是 Failed 快速失败语义，不走 Unreachable 分支）
    falcon::daemon::rpc::BrowseStorageDef def;
    def.name = "boxsmb";
    def.type = "smb";
    def.endpoint = "smb://127.0.0.1:1/share";
    def.username = "u";
    def.password = "p";
    def.timeout_seconds = 1;
    falcon::daemon::rpc::BrowseService service(root.root.generic_string(),
                                               {def});
    server.set_browse_service(&service);
    ASSERT_TRUE(server.start());

    json req = {{"jsonrpc", "2.0"}, {"id", 1},
                {"method", "falcon.listStorageDir"},
                {"params", json::array({"token:t", "boxsmb", "/"})}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32000);
#ifdef FALCON_TEST_SMB_BROWSER
    EXPECT_NE(std::string(resp["error"]["message"])
                  .find("Storage unreachable"),
              std::string::npos)
        << resp["error"]["message"].dump();
#else
    EXPECT_EQ(resp["error"]["message"], "Storage browsing unavailable for type: smb");
#endif
}

TEST(JsonRpcServerBrowseTest, ListStorageDirViaWebDavMockAndUnknownName) {
    BrowseTempRoot root("davmock");
    DavMockServer dav;
    ASSERT_TRUE(dav.start());

    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);

    falcon::daemon::rpc::BrowseStorageDef def;
    def.name = "nasdav";
    def.type = "webdav";
    def.endpoint = "http://127.0.0.1:" + std::to_string(dav.port());
    def.username = "mock-user";
    def.password = "mock-pass";
    falcon::daemon::rpc::BrowseService service(root.root.generic_string(),
                                               {def});
    server.set_browse_service(&service);
    ASSERT_TRUE(server.start());

    // 列根目录：mock 应答自条目 + davdir + davfile.txt（自条目剔除后剩 2）
    json req = {{"jsonrpc", "2.0"}, {"id", 1},
                {"method", "falcon.listStorageDir"},
                {"params", json::array({"token:t", "nasdav", "/"})}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["path"], "/");
    const json& entries = resp["result"]["entries"];
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0]["name"], "davdir");
    EXPECT_EQ(entries[0]["type"], "dir");
    EXPECT_EQ(entries[1]["name"], "davfile.txt");
    EXPECT_EQ(entries[1]["type"], "file");
    EXPECT_EQ(entries[1]["size"], 2048u);

    // 第二次走缓存的浏览器实例（同一 curl 句柄复用不踩并发）
    json again = {{"jsonrpc", "2.0"}, {"id", 2},
                  {"method", "falcon.listStorageDir"},
                  {"params", json::array({"token:t", "nasdav", "/"})}};
    json again_resp = jsonrpc_call("127.0.0.1", server.port(), again);
    ASSERT_TRUE(again_resp.contains("result"));

    // 未知名 → -32000
    json unknown = {{"jsonrpc", "2.0"}, {"id", 3},
                    {"method", "falcon.listStorageDir"},
                    {"params", json::array({"token:t", "nope", "/"})}};
    json unknown_resp = jsonrpc_call("127.0.0.1", server.port(), unknown);
    ASSERT_TRUE(unknown_resp.contains("error"));
    EXPECT_EQ(unknown_resp["error"]["code"], -32000);

    dav.stop();
}

TEST(JsonRpcServerWebConsoleTest, ConsoleCarriesBrowseUi) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    ScopedFd fd = connect_loopback(server.port());
    ASSERT_GE(fd.fd, 0);
    const std::string http =
        "GET /web HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    ASSERT_TRUE(send_all(fd.fd, http));
    const auto resp = recv_all(fd.fd);
    ASSERT_TRUE(resp.has_value());
    auto body = extract_body(*resp);
    ASSERT_TRUE(body.has_value());
    // 目录浏览 UI（下载目录 + 已配置存储下拉）与对应 RPC 方法名在页面里
    EXPECT_NE(body->find("browse-src"), std::string::npos);
    EXPECT_NE(body->find("falcon.listDir"), std::string::npos);
    EXPECT_NE(body->find("falcon.listStorageDir"), std::string::npos);
}

// ---- 设备配对（todo NAS-012）：falcon.pair* 五方法 ---------------------

namespace {

/// 配对测试的台账临时路径（一用例一 tag；gtest_discover_tests 一用例一
/// 进程 pid 天然隔离，单进程全量跑时 tag 兜底防串扰）
std::filesystem::path pairing_store_path(const char* tag) {
    return std::filesystem::temp_directory_path()
           / ("falcon-pair-" + std::string(tag) + "-"
              + std::to_string(getpid()) + ".json");
}

/// 配对码形状门：FLCN-XXXXX-XXXXX，正文取自无歧义字符表
bool pairing_code_shape_ok(const std::string& code) {
    constexpr const char* kAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
    if (code.size() != 16 || code.substr(0, 5) != "FLCN-") return false;
    if (code[10] != '-') return false;
    for (int i : {5, 6, 7, 8, 9, 11, 12, 13, 14, 15}) {
        if (!std::strchr(kAlphabet, code[static_cast<std::size_t>(i)])) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST(JsonRpcServerPairingTest, PairingCodeShapeAndNormalization) {
    const std::string code = falcon::daemon::rpc::make_pairing_code();
    EXPECT_TRUE(pairing_code_shape_ok(code)) << code;
    // 归一化容忍小写 / 漏杠 / 空格（手抄输入）
    const std::string body = code.substr(5, 5) + code.substr(11, 5);
    std::string sloppy;
    for (char c : body) {
        sloppy += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    sloppy.insert(sloppy.size() / 2, 1, ' ');
    EXPECT_EQ(falcon::daemon::rpc::normalize_pairing_code(sloppy), body);
    EXPECT_EQ(falcon::daemon::rpc::normalize_pairing_code(""), "");
}

TEST(JsonRpcServerPairingTest, StartConfirmStatusRoundTrip) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("roundtrip").generic_string());
    server.set_pairing_service(&service);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // 错码拒绝（会话在场）
    json started = call("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result"));
    const std::string code = started["result"]["code"];
    EXPECT_TRUE(pairing_code_shape_ok(code));
    EXPECT_GT(started["result"]["ttl_seconds"].get<int>(), 0);

    json wrong = call("falcon.pairConfirm",
                      json::array({"FLCN-00000-00000", "书房笔记本"}));
    ASSERT_TRUE(wrong.contains("error"));
    EXPECT_NE(std::string(wrong["error"]["message"]).find("配对码不正确"),
              std::string::npos);

    // 正码入册 → 状态可见（session confirmed + 设备台账）
    json ok = call("falcon.pairConfirm",
                   json::array({code, "书房笔记本", "dev-bookroom"}));
    ASSERT_TRUE(ok.contains("result")) << ok.dump();
    EXPECT_EQ(ok["result"]["paired"], true);
    EXPECT_EQ(ok["result"]["device"]["id"], "dev-bookroom");

    json status = call("falcon.pairStatus", json::array());
    ASSERT_TRUE(status.contains("result"));
    EXPECT_EQ(status["result"]["session"]["state"], "confirmed");
    ASSERT_EQ(status["result"]["devices"].size(), 1u);
    EXPECT_EQ(status["result"]["devices"][0]["name"], "书房笔记本");

    // 会话确认后再确认：码仍有效（同会话重复入册 = 改名更新，不重复占行）
    json again = call("falcon.pairConfirm",
                      json::array({code, "书房笔记本（改名）", "dev-bookroom"}));
    ASSERT_TRUE(again.contains("result"));
    json status2 = call("falcon.pairStatus", json::array());
    ASSERT_EQ(status2["result"]["devices"].size(), 1u);
    EXPECT_EQ(status2["result"]["devices"][0]["name"], "书房笔记本（改名）");
}

TEST(JsonRpcServerPairingTest, ExpiredSessionRejectedByInjectedClock) {
    auto now = std::make_shared<std::int64_t>(1000);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("expired").generic_string(), 60,
        [now] { return *now; });

    json started = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    EXPECT_EQ(started["expires_at"].get<std::int64_t>(), 1060);

    // 有效期内可确认
    const std::string code = started["code"];
    json ok = rpc_outcome_json(service.confirm_pairing(json::array({code, "a", "dev-a"})));
    ASSERT_TRUE(ok.contains("paired"));

    // 越过有效期：会话即刻作废（惰性清扫）+ 状态里 session 为 null
    *now = 1061;
    json status = service.pair_status(json::array());
    EXPECT_TRUE(status["session"].is_null());
    json late = rpc_outcome_json(service.confirm_pairing(json::array({code, "b", "dev-b"})));
    ASSERT_TRUE(late.contains("error"));
    EXPECT_NE(std::string(late["error"]["message"]).find("过期"),
              std::string::npos);
    // 迟到确认不得入册
    EXPECT_EQ(service.pair_status(json::array())["devices"].size(), 1u);
}

TEST(JsonRpcServerPairingTest, StartSupersedesPreviousCode) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("supersede").generic_string());
    json first = rpc_outcome_json(service.start_pairing(json::array()));
    json second = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(first.contains("code") && second.contains("code"));
    const std::string code1 = first["code"];
    const std::string code2 = second["code"];
    EXPECT_NE(code1, code2);

    json stale = rpc_outcome_json(service.confirm_pairing(json::array({code1, "旧对端"})));
    ASSERT_TRUE(stale.contains("error"));
    EXPECT_NE(std::string(stale["error"]["message"]).find("配对码不正确"),
              std::string::npos);
    json fresh = rpc_outcome_json(service.confirm_pairing(json::array({code2, "新对端"})));
    EXPECT_TRUE(fresh.contains("paired"));
    EXPECT_EQ(service.pair_status(json::array())["devices"].size(), 1u);
}

TEST(JsonRpcServerPairingTest, CancelAndAbsentSessionAndBadParams) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("cancel").generic_string());

    // 无会话确认 → 清晰报错；坏参数 → -32602
    json absent = rpc_outcome_json(service.confirm_pairing(json::array({"FLCN-AAAAA-BBBBB", "x"})));
    ASSERT_TRUE(absent.contains("error"));
    EXPECT_EQ(absent["error"]["code"], -32000);
    json bad = rpc_outcome_json(service.confirm_pairing(json::array({"", "x"})));
    EXPECT_EQ(bad["error"]["code"], -32602);
    json no_name = rpc_outcome_json(service.confirm_pairing(json::array({"FLCN-AAAAA-BBBBB", ""})));
    EXPECT_EQ(no_name["error"]["code"], -32602);

    // 发起 → 取消 → 确认失效；再取消幂等成功
    json started = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    const std::string code = started["code"];
    json cancelled = service.cancel_pairing(json::array());
    EXPECT_TRUE(cancelled.contains("cancelled"));
    EXPECT_TRUE(service.pair_status(json::array())["session"].is_null());
    json dead = rpc_outcome_json(service.confirm_pairing(json::array({code, "x"})));
    EXPECT_TRUE(dead.contains("error"));
    EXPECT_TRUE(service.cancel_pairing(json::array()).contains("cancelled"));
}

TEST(JsonRpcServerPairingTest, DevicesPersistAcrossRestartAndRemove) {
    const auto path = pairing_store_path("persist").generic_string();
    {
        falcon::daemon::rpc::PairingService service(path);
        json started = rpc_outcome_json(service.start_pairing(json::array()));
        const std::string code = started["code"];
        json ok = rpc_outcome_json(service.confirm_pairing(json::array({code, "台式机", "dev-desk"})));
        ASSERT_TRUE(ok.contains("paired"));
    }
    // 新实例从台账文件恢复
    {
        falcon::daemon::rpc::PairingService service(path);
        json status = service.pair_status(json::array());
        ASSERT_EQ(status["devices"].size(), 1u);
        EXPECT_EQ(status["devices"][0]["id"], "dev-desk");
        EXPECT_EQ(status["devices"][0]["name"], "台式机");
        // 新实例无会话（会话不持久化——过期语义由本机时钟驱动）
        EXPECT_TRUE(status["session"].is_null());

        json removed = rpc_outcome_json(service.remove_device(json::array({"dev-desk"})));
        ASSERT_TRUE(removed.contains("removed"));
        EXPECT_EQ(removed["devices"].size(), 0u);
        json unknown = rpc_outcome_json(service.remove_device(json::array({"dev-desk"})));
        EXPECT_EQ(unknown["error"]["code"], -32000);
    }
    // 移除同样落盘
    {
        falcon::daemon::rpc::PairingService service(path);
        EXPECT_EQ(service.pair_status(json::array())["devices"].size(), 0u);
    }
}

namespace {

/// DDC-005 测试侧发起身份：固定种子派生（身份可预期，断言对端公钥入册）
falcon::net::PairingIdentityKey test_initiator_identity(uint8_t seed_byte) {
    std::array<uint8_t, 32> seed{};
    seed.fill(seed_byte);
    falcon::net::DeviceIdentity id;
    if (!falcon::net::ed25519_keypair_from_seed(seed, id)) {
        ADD_FAILURE() << "ed25519_keypair_from_seed failed";
    }
    falcon::net::PairingIdentityKey key;
    key.public_key = id.public_key;
    key.secret_key = id.secret_key;
    return key;
}

std::string frames_to_hex(const std::vector<uint8_t>& data) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b : data) {
        out.push_back(kDigits[b >> 4]);
        out.push_back(kDigits[b & 0x0f]);
    }
    return out;
}

/// 手输码（屏幕上带杠的完整形态）→ 归一化正文（pairEnter 的口令）
std::string pairing_code_body(const std::string& code) {
    return code.substr(5, 5) + code.substr(11, 5);
}

/// hex 帧 → 线上字节（pairExchange 回帧解码；空串/奇数长返回空）
std::vector<uint8_t> hex_to_frame_bytes(const std::string& hex) {
    std::vector<uint8_t> out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back(static_cast<uint8_t>(
            std::stoul(hex.substr(i, 2), nullptr, 16)));
    }
    return out;
}

/// Ed25519 公钥 hex（64 字符）形状门
bool device_id_hex_shape_ok(const std::string& id) {
    if (id.size() != 64) return false;
    for (char c : id) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

template <std::size_t N>
std::string frames_to_hex(const std::array<uint8_t, N>& data) {
    return frames_to_hex(std::vector<uint8_t>(data.begin(), data.end()));
}

} // namespace

/// DDC-005 真实协议回环：测试侧起一个真发起方（SPAKE2 + Ed25519），
/// 经 HTTP JSON-RPC 把帧泵进 daemon 应答侧；完成后设备以**验签通过的
/// 对端公钥**入册（非任何自报字段），状态翻转 confirmed。
TEST(JsonRpcServerPairingTest, PairExchangeLoopbackRegistersVerifiedDevice) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("proto-loopback").generic_string());
    server.set_pairing_service(&service);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // daemon 生成码（应答侧交换同帧挂起）
    json started = call("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result")) << started.dump();
    const std::string code = started["result"]["code"];

    // 测试侧发起方：同码 + 固定种子身份
    falcon::net::PairingExchange::Config icfg;
    icfg.code = code;
    icfg.identity = test_initiator_identity(0x5E);
    falcon::net::PairingError perr = falcon::net::PairingError::kOk;
    auto initiator = falcon::net::PairingExchange::initiator(icfg, &perr);
    ASSERT_TRUE(initiator) << falcon::net::pairing_error_message(perr);

    // 泵帧：pA → pB → cA → [cB, identityB] → identityA → 完成
    auto pump = [&](const std::vector<uint8_t>& frame) {
        json r = call("falcon.pairExchange",
                      json::array({frames_to_hex(frame)}));
        EXPECT_TRUE(r.contains("result")) << r.dump();
        std::vector<std::vector<uint8_t>> out;
        for (const auto& h : r["result"]["frames"]) {
            const std::string hex = h.get<std::string>();
            std::vector<uint8_t> bytes;
            for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
                bytes.push_back(static_cast<uint8_t>(
                    std::stoul(hex.substr(i, 2), nullptr, 16)));
            }
            out.push_back(std::move(bytes));
        }
        return std::make_pair(r["result"], out);
    };

    const auto start_frames = initiator->start();
    ASSERT_EQ(start_frames.size(), 1u);
    auto [r1, p_b] = pump(start_frames[0]);
    EXPECT_EQ(r1["state"], "pending");
    ASSERT_EQ(p_b.size(), 1u);

    const auto ca = initiator->feed(p_b[0]);
    ASSERT_EQ(ca.size(), 1u);
    auto [r2, cb_idb] = pump(ca[0]);
    EXPECT_EQ(r2["state"], "pending");
    ASSERT_EQ(cb_idb.size(), 2u); // cB + identityB

    const auto ida = initiator->feed(cb_idb[0]);
    ASSERT_EQ(ida.size(), 1u); // identityA
    auto [r3, done] = pump(ida[0]);
    EXPECT_EQ(r3["state"], "confirmed");
    EXPECT_TRUE(done.empty());
    // 发起侧补喂对端身份帧（先 cB 后 identityB 的既定次序）才算完成
    const auto tail = initiator->feed(cb_idb[1]);
    EXPECT_TRUE(tail.empty());
    ASSERT_TRUE(initiator->poll().completed);
    EXPECT_EQ(r3["device"]["id"], frames_to_hex(icfg.identity.public_key));
    EXPECT_NE(std::string(r3["device"]["name"]).find("FLCN-"),
              std::string::npos);

    // 状态面（同一数据源）：session confirmed + 设备入册
    json status = call("falcon.pairStatus", json::array());
    ASSERT_TRUE(status.contains("result"));
    EXPECT_EQ(status["result"]["session"]["state"], "confirmed");
    ASSERT_EQ(status["result"]["devices"].size(), 1u);
    EXPECT_EQ(status["result"]["devices"][0]["id"],
              frames_to_hex(icfg.identity.public_key));

    // 单次使用：完成后同码重放被拒并给出原因
    json replay = call("falcon.pairExchange", json::array({frames_to_hex(start_frames[0])}));
    ASSERT_TRUE(replay.contains("error"));
    EXPECT_NE(std::string(replay["error"]["message"]).find("already used"),
              std::string::npos);
    // 台账不因重放变化
    json status2 = call("falcon.pairStatus", json::array());
    ASSERT_EQ(status2["result"]["devices"].size(), 1u);
}

/// 错码：确认 MAC 失败，原因经 RPC 回传，码计次且不入册
TEST(JsonRpcServerPairingTest, PairExchangeWrongCodeFailsWithReason) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("proto-wrong").generic_string());
    json started = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    std::string wrong = started["code"].get<std::string>();
    // 末字符换成字符表里的另一个符号（同形状、不同码）
    const char replacement =
        wrong.back() == 'Z' ? 'Y' : 'Z';
    wrong.back() = replacement;

    falcon::net::PairingExchange::Config icfg;
    icfg.code = wrong;
    icfg.identity = test_initiator_identity(0x11);
    falcon::net::PairingError perr = falcon::net::PairingError::kOk;
    auto initiator = falcon::net::PairingExchange::initiator(icfg, &perr);
    ASSERT_TRUE(initiator);

    auto pump = [&](const std::vector<uint8_t>& frame) {
        return rpc_outcome_json(service.pair_exchange(json::array({frames_to_hex(frame)})));
    };
    const auto start_frames = initiator->start();
    ASSERT_EQ(start_frames.size(), 1u);
    json r1 = pump(start_frames[0]);  // pA 接受（应答方有 pB 可回）
    ASSERT_TRUE(r1.contains("frames") && r1["frames"].size() == 1u);

    std::vector<uint8_t> p_b;
    {
        const std::string hex = r1["frames"][0].get<std::string>();
        for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
            p_b.push_back(static_cast<uint8_t>(
                std::stoul(hex.substr(i, 2), nullptr, 16)));
        }
    }
    const auto ca = initiator->feed(p_b);
    ASSERT_EQ(ca.size(), 1u);
    json r2 = pump(ca[0]);
    // 应答方验 cA 失败：typed RPC failure + 会话状态保留原因
    ASSERT_TRUE(r2.contains("error")) << r2.dump();
    EXPECT_EQ(r2["error"]["code"], -32000);
    EXPECT_NE(r2["error"]["message"].get<std::string>().find("confirmation"),
              std::string::npos);

    // 状态面同源：session failed + 原因；设备不入册
    json status = service.pair_status(json::array());
    EXPECT_EQ(status["session"]["state"], "failed");
    EXPECT_EQ(status["session"]["error"], r2["error"]["message"]);
    EXPECT_EQ(status["devices"].size(), 0u);
}

/// 过期会话：pairExchange 报清晰原因；重放码被准入闸拦下
TEST(JsonRpcServerPairingTest, PairExchangeExpiredAndAbsentReasons) {
    auto now = std::make_shared<std::int64_t>(1000);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("proto-expired").generic_string(), 60,
        [now] { return *now; });

    // 无会话
    json absent = rpc_outcome_json(service.pair_exchange(json::array({"01"})));
    ASSERT_TRUE(absent.contains("error"));
    EXPECT_EQ(absent["error"]["code"], -32000);
    EXPECT_NE(absent["error"]["message"].get<std::string>().find("No active pairing session"),
              std::string::npos);

    json started = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    *now = 1061; // 越过会话/码窗 TTL
    json late = rpc_outcome_json(service.pair_exchange(json::array({"01"})));
    ASSERT_TRUE(late.contains("error"));
    EXPECT_NE(late["error"]["message"].get<std::string>().find("No active pairing session"),
              std::string::npos);
}

/// 坏参数：非法 hex / 空帧 → -32602
TEST(JsonRpcServerPairingTest, PairExchangeBadFrameParams) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("proto-badparams").generic_string());
    rpc_outcome_json(service.start_pairing(json::array()));
    json odd = rpc_outcome_json(service.pair_exchange(json::array({"abc"}))); // 奇数长度
    ASSERT_TRUE(odd.contains("error"));
    EXPECT_EQ(odd["error"]["code"], -32602);
    json empty = rpc_outcome_json(service.pair_exchange(json::array({""})));
    EXPECT_EQ(empty["error"]["code"], -32602);
    json missing = rpc_outcome_json(service.pair_exchange(json::array()));
    EXPECT_EQ(missing["error"]["code"], -32602);
}

/// DDC-004a 发起侧：两台 daemon 的 PairingService 经回环假泵互泵
///（B 出码，A pairEnter），双向台账各记对方 + 对端码窗被消费
TEST(JsonRpcServerPairingTest, PairEnterLoopbackRegistersBothLedgers) {
    falcon::daemon::rpc::PairingService peer(
        pairing_store_path("enter-peer").generic_string(), 120);
    json started = rpc_outcome_json(peer.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));

    falcon::daemon::rpc::PairingService initiator(
        pairing_store_path("enter-init").generic_string(), 120);
    initiator.set_pair_pump([&peer](const std::string&, const std::string& frame_hex)
                                -> falcon::daemon::rpc::RpcDispatchOutcome {
        return peer.pair_exchange(json::array({frame_hex}));
    });
    json res = rpc_outcome_json(initiator.pair_enter(
        json::array({pairing_code_body(started["code"].get<std::string>()), "peer://"})));
    ASSERT_TRUE(res.contains("state")) << res.dump();
    EXPECT_EQ(res["state"], "completed");
    // 入册身份 = 验签通过的对端公钥 hex + 设备码显示名
    EXPECT_TRUE(device_id_hex_shape_ok(res["device"]["id"].get<std::string>()));
    EXPECT_NE(res["device"]["name"].get<std::string>().find("FLCN-"),
              std::string::npos);

    // 对端（应答侧）台账：本发起方已入册 + 会话 confirmed
    json ps = peer.pair_status(json::array());
    EXPECT_EQ(ps["session"]["state"], "confirmed");
    ASSERT_EQ(ps["devices"].size(), 1u);
    EXPECT_TRUE(device_id_hex_shape_ok(ps["devices"][0]["id"].get<std::string>()));

    // 发起侧台账：对端已入册（1 台）
    json is = initiator.pair_status(json::array());
    ASSERT_EQ(is["devices"].size(), 1u);
    EXPECT_EQ(is["devices"][0]["id"], res["device"]["id"]);

    // 单次使用：同码再入被对端准入闸拒（already used），台账不变
    json again = rpc_outcome_json(initiator.pair_enter(
        json::array({pairing_code_body(started["code"].get<std::string>()), "peer://"})));
    ASSERT_TRUE(again.contains("error"));
    EXPECT_EQ(again["error"]["code"], -32000);
    EXPECT_NE(again["error"]["message"].get<std::string>().find("already used"),
              std::string::npos);
    EXPECT_EQ(initiator.devices().size(), 1u);
    EXPECT_EQ(peer.devices().size(), 1u);
}

/// DDC-004a 错码：对端确认失败回 -32000 清晰原因，双向均不入册；
/// 对端码窗计次（后续帧被拒）
TEST(JsonRpcServerPairingTest, PairEnterWrongCodeFailsBothSides) {
    falcon::daemon::rpc::PairingService peer(
        pairing_store_path("enter-wrong-peer").generic_string(), 120);
    json started = rpc_outcome_json(peer.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    // 末字符换成字符表里的另一个符号（同形状、不同码）
    std::string wrong = started["code"].get<std::string>();
    wrong.back() = wrong.back() == 'Z' ? 'Y' : 'Z';

    falcon::daemon::rpc::PairingService initiator(
        pairing_store_path("enter-wrong-init").generic_string(), 120);
    initiator.set_pair_pump([&peer](const std::string&, const std::string& frame_hex)
                                -> falcon::daemon::rpc::RpcDispatchOutcome {
        return peer.pair_exchange(json::array({frame_hex}));
    });
    json res = rpc_outcome_json(initiator.pair_enter(
        json::array({pairing_code_body(wrong), "peer://"})));
    ASSERT_TRUE(res.contains("error")) << res.dump();
    EXPECT_EQ(res["error"]["code"], -32000);
    EXPECT_NE(res["error"]["message"].get<std::string>().find("confirmation"),
              std::string::npos);

    // 双向台账都空（失败不计入册）
    EXPECT_EQ(initiator.devices().size(), 0u);
    EXPECT_EQ(peer.devices().size(), 0u);
    // 对端会话 failed + 原因；发起侧无码窗（无会话可言）
    json ps = peer.pair_status(json::array());
    EXPECT_EQ(ps["session"]["state"], "failed");
    json is = initiator.pair_status(json::array());
    EXPECT_TRUE(is["session"].is_null());
}

/// DDC-004a 参数与泵缝校验：缺参/空码 -32602；未接线 -32000
TEST(JsonRpcServerPairingTest, PairEnterParamAndPumpValidation) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("enter-params").generic_string());

    json missing = rpc_outcome_json(service.pair_enter(json::array({"FLCN-AAAAA-BBBBB"})));
    ASSERT_TRUE(missing.contains("error"));
    EXPECT_EQ(missing["error"]["code"], -32602);

    json no_pump = rpc_outcome_json(service.pair_enter(json::array({"FLCN-AAAAA-BBBBB", "peer://"})));
    ASSERT_TRUE(no_pump.contains("error"));
    EXPECT_EQ(no_pump["error"]["code"], -32000);
    EXPECT_NE(no_pump["error"]["message"].get<std::string>().find("pump"),
              std::string::npos);

    service.set_pair_pump([](const std::string&, const std::string&) {
        return falcon::daemon::rpc::RpcDispatchFailure{-32000, "down"};
    });
    json empty_code = rpc_outcome_json(service.pair_enter(json::array({"!!!", "peer://"})));
    ASSERT_TRUE(empty_code.contains("error"));
    EXPECT_EQ(empty_code["error"]["code"], -32602);
}

/// DDC-004a 全链路：两台 daemon（两个真 JsonRpcServer 回环端口）+
/// 生产同形泵（JsonRpcClient、无 secret），验证 pairExchange 免 token
/// 通路；其余方法 token 闸不变
TEST(JsonRpcServerPairingTest, PairEnterHttpEndToEndBetweenTwoServers) {
    falcon::DownloadEngine ea, eb;
    falcon::daemon::rpc::JsonRpcServerConfig cga;
    cga.listen_port = 0;
    cga.secret = "secret-a";
    falcon::daemon::rpc::JsonRpcServerConfig cgb;
    cgb.listen_port = 0;
    cgb.secret = "secret-b";
    falcon::daemon::rpc::JsonRpcServer sa(&ea, cga);
    falcon::daemon::rpc::JsonRpcServer sb(&eb, cgb);
    falcon::daemon::rpc::PairingService pa(
        pairing_store_path("e2e-init").generic_string(), 120);
    falcon::daemon::rpc::PairingService pb(
        pairing_store_path("e2e-peer").generic_string(), 120);
    sa.set_pairing_service(&pa);
    sb.set_pairing_service(&pb);
    ASSERT_TRUE(sa.start());
    ASSERT_TRUE(sb.start());

    const std::string b_base =
        "127.0.0.1:" + std::to_string(sb.port());
    auto call_b = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:secret-b"));
        return jsonrpc_call("127.0.0.1", sb.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };
    json started = call_b("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result")) << started.dump();
    const std::string code = started["result"]["code"];

    // 生产同形泵：每帧一个 JsonRpcClient，无 secret（免 token 通路）
    pa.set_pair_pump([](const std::string& base_url, const std::string& frame_hex)
                         -> falcon::daemon::rpc::RpcDispatchOutcome {
        falcon::daemon::rpc::JsonRpcClientConfig cfg;
        cfg.url = "http://" + base_url + "/jsonrpc";
        cfg.timeout_seconds = 10;
        falcon::daemon::rpc::JsonRpcClient client(cfg);
        falcon::daemon::rpc::JsonRpcError err;
        auto r = client.call("falcon.pairExchange",
                             json::array({frame_hex}), &err);
        if (!r) {
            return falcon::daemon::rpc::RpcDispatchFailure{err.code, err.message};
        }
        return *r;
    });
    json res = rpc_outcome_json(pa.pair_enter(json::array({code, b_base})));
    ASSERT_TRUE(res.contains("state")) << res.dump();
    EXPECT_EQ(res["state"], "completed");

    // 免 token 只对 pairExchange 生效：无 token 直打对端 pairExchange
    // 可达（错误码是业务层而非 -32001）；tellStatus 无 token 仍 -32001
    json exempt = jsonrpc_call(
        "127.0.0.1", sb.port(),
        {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.pairExchange"},
         {"params", json::array({"00"})}});
    ASSERT_TRUE(exempt.contains("error"));
    EXPECT_NE(exempt["error"]["code"], -32001);
    json gated = jsonrpc_call(
        "127.0.0.1", sb.port(),
        {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.task.get"},
         {"params", json::array({"x"})}});
    ASSERT_TRUE(gated.contains("error"));
    EXPECT_EQ(gated["error"]["code"], -32001);

    // 发起侧状态面经 HTTP 读（带 token）
    auto call_a = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:secret-a"));
        return jsonrpc_call("127.0.0.1", sa.port(),
                            {{"jsonrpc", "2.0"}, {"id", 4},
                             {"method", method}, {"params", params}});
    };
    json status_a = call_a("falcon.pairStatus", json::array());
    ASSERT_TRUE(status_a.contains("result")) << status_a.dump();
    ASSERT_EQ(status_a["result"]["devices"].size(), 1u);
    EXPECT_EQ(status_a["result"]["devices"][0]["id"], res["device"]["id"]);

    // 方法清单：pair 族现 7 个（含 pairEnter）
    json listed = call_a("system.listMethods", json::array());
    ASSERT_TRUE(listed.contains("result"));
    int pair_methods = 0;
    for (const auto& m : listed["result"]) {
        if (m.get<std::string>().rfind("falcon.pair", 0) == 0) ++pair_methods;
    }
    EXPECT_EQ(pair_methods, 7);
}

/// DDC-004a 两进程 e2e 暴露的信封钉子：pairExchange 失败态的 error 是
/// 纯字符串（{"state":"failed","error":"..."}），HTTP 信封必须转成
/// JSON-RPC error（code -32000 + 原文案）而非 value() 抛 306 → -32603
TEST(JsonRpcServerPairingTest, PairExchangeStringErrorBecomesRpcErrorOverHttp) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("string-error").generic_string());
    server.set_pairing_service(&service);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };
    json started = call("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result"));
    std::string wrong = started["result"]["code"].get<std::string>();
    wrong.back() = wrong.back() == 'Z' ? 'Y' : 'Z';

    falcon::net::PairingExchange::Config icfg;
    icfg.code = wrong;
    icfg.identity = test_initiator_identity(0x3C);
    falcon::net::PairingError perr = falcon::net::PairingError::kOk;
    auto initiator = falcon::net::PairingExchange::initiator(icfg, &perr);
    ASSERT_TRUE(initiator);
    const auto start_frames = initiator->start();
    ASSERT_EQ(start_frames.size(), 1u);
    json r1 = call("falcon.pairExchange",
                   json::array({frames_to_hex(start_frames[0])}));
    ASSERT_TRUE(r1.contains("result")) << r1.dump();

    // 错码确认：服务层 {state:failed, error:"<字符串>"} → 线上必须是
    // -32000 + "confirmation" 原文案（此前是 -32603 Internal error）
    const auto ca = initiator->feed(
        hex_to_frame_bytes(r1["result"]["frames"][0].get<std::string>()));
    ASSERT_EQ(ca.size(), 1u);
    json r2 = call("falcon.pairExchange", json::array({frames_to_hex(ca[0])}));
    ASSERT_TRUE(r2.contains("error")) << r2.dump();
    EXPECT_EQ(r2["error"]["code"], -32000);
    EXPECT_NE(r2["error"]["message"].get<std::string>().find("confirmation"),
              std::string::npos);
    // 会话 failed + 原因落在状态面（同一数据源）
    json status = call("falcon.pairStatus", json::array());
    ASSERT_TRUE(status.contains("result"));
    EXPECT_EQ(status["result"]["session"]["state"], "failed");
    EXPECT_EQ(status["result"]["session"]["error"],
              r2["error"]["message"]);
}

TEST(JsonRpcServerPairingTest, MethodsListedAndServiceUnavailableError) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    // 未注入服务：-32603，与 browse 族同语义
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.pairStart"},
                {"params", json::array()}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32603);

    // 方法已登记（system.listMethods 含七个 pair 方法，DDC-004a 起）
    json lm = {{"jsonrpc", "2.0"}, {"id", 2},
               {"method", "system.listMethods"}, {"params", json::array()}};
    json listed = jsonrpc_call("127.0.0.1", server.port(), lm);
    ASSERT_TRUE(listed.contains("result"));
    int pair_methods = 0;
    for (const auto& m : listed["result"]) {
        const std::string name = m.get<std::string>();
        if (name.rfind("falcon.pair", 0) == 0) ++pair_methods;
    }
    EXPECT_EQ(pair_methods, 7);
}

TEST(JsonRpcServerPairingTest, WebConsoleHtmlContainsPairingCard) {
    const std::string html = falcon::daemon::rpc::web_console_html();
    EXPECT_NE(html.find("pair-card"), std::string::npos);
    EXPECT_NE(html.find("发起配对"), std::string::npos);
    EXPECT_NE(html.find("falcon.pairStatus"), std::string::npos);
    EXPECT_NE(html.find("falcon.pairStart"), std::string::npos);
}

// ---- 设备连接状态（todo DDC-005a）：falcon.connection* 两方法 ----------

namespace {

/// 真实 UDP 回声服务（探活对端替身）：收到的数据报原样回发。
/// 析构置 stop + 关 fd（阻塞 recvfrom 立即失败）→ join。
/// 构造失败（socket/bind 少见路径）以 ok()=false 暴露——gtest 断言宏
/// 在构造函数里是 return; 非法，不得使用。
class UdpEchoServer {
public:
    UdpEchoServer() {
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) return;
        sockaddr_in sa{};
        std::memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = 0;  // 临时端口
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(fd_, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0) {
            close_fd(fd_);
            return;
        }
        sockaddr_in actual{};
#if defined(_WIN32)
        int alen = static_cast<int>(sizeof(actual));
#else
        socklen_t alen = sizeof(actual);
#endif
        if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&actual), &alen) != 0) {
            close_fd(fd_);
            return;
        }
        port_ = ntohs(actual.sin_port);
        worker_ = std::thread([this] { run(); });
    }

    ~UdpEchoServer() {
        stop_ = true;
        // 关 fd 不会唤醒另一线程阻塞中的 recvfrom（Linux 实证：析构在
        // join 上挂死，worker 卡在 __skb_wait_for_more_packets）。先给
        // 自身端口发一个唤醒数据报，让 worker 醒来看到 stop_ 退出循环。
        wake_worker();
        if (worker_.joinable()) worker_.join();
        close_fd(fd_);
    }

    UdpEchoServer(const UdpEchoServer&) = delete;
    UdpEchoServer& operator=(const UdpEchoServer&) = delete;

    bool ok() const { return worker_.joinable(); }
    std::uint16_t port() const { return port_; }

private:
    void wake_worker() {
        if (fd_ < 0 || port_ == 0) return;
        int wake_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (wake_fd < 0) return;
        sockaddr_in sa{};
        std::memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port_);
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::sendto(wake_fd, "w", 1, 0,
                 reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
        close_fd(wake_fd);
    }

    static void close_fd(int& fd) {
        if (fd >= 0) {
#if defined(_WIN32)
            ::closesocket(fd);
#else
            ::close(fd);
#endif
            fd = -1;
        }
    }

private:
    void run() {
        while (!stop_) {
            char buf[2048];
            sockaddr_in from{};
#if defined(_WIN32)
            int flen = static_cast<int>(sizeof(from));
#else
            socklen_t flen = sizeof(from);
#endif
            const auto n = ::recvfrom(fd_, buf, sizeof(buf), 0,
                                      reinterpret_cast<sockaddr*>(&from), &flen);
            if (n <= 0) continue;  // 析构关 fd 后 EBADF → 循环条件退出
            ::sendto(fd_, buf, static_cast<size_t>(n), 0,
                     reinterpret_cast<const sockaddr*>(&from), flen);
        }
    }

    int fd_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

} // namespace

/// 直连腿真实回环：台账播种 offline → 中继观察 → online/relay → 真实
/// UDP 回声探活翻 online/direct（直连优先）→ 探活失败裁掉仅剩路径 →
/// offline → 中继恢复 → 超时清扫 offline。
TEST(JsonRpcServerConnectionTest, ProbeLoopbackDirectRelayFallbackAndSweep) {
    auto now = std::make_shared<std::int64_t>(1000);
    falcon::daemon::rpc::PairingService pairing(
        pairing_store_path("conn-a").generic_string(), 300,
        [now] { return *now; });
    // 台账入册一台设备（NAS 本地流：码 + 名 + 显式 id）
    json started = rpc_outcome_json(pairing.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    json confirmed = rpc_outcome_json(pairing.confirm_pairing(
        json::array({started["code"], "书房笔记本", "dev1"})));
    ASSERT_TRUE(confirmed.contains("paired"));

    falcon::daemon::rpc::DeviceConnectionService service(
        [now] { return *now; }, /*stale_seconds=*/10);
    service.set_pairing_service(&pairing);

    // 未观察：台账播种 offline，汇总计数对应
    json status = rpc_outcome_json(service.connection_status(json::array()));
    ASSERT_EQ(status["devices"].size(), 1u);
    EXPECT_EQ(status["devices"][0]["id"], "dev1");
    EXPECT_EQ(status["devices"][0]["state"], "offline");
    EXPECT_EQ(status["devices"][0]["path"], "");
    EXPECT_EQ(status["summary"]["offline"], 1);
    EXPECT_EQ(status["summary"]["online"], 0);

    // 中继腿观察：可达 + 仅 relay 会话在位 → online/relay
    falcon::daemon::rpc::ChannelObservation relay_obs;
    relay_obs.reachable = true;
    relay_obs.using_relay = true;
    relay_obs.at = 1000;
    relay_obs.detail = "relay session";
    service.report_channel("dev1", relay_obs);
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["devices"][0]["state"], "online");
    EXPECT_EQ(status["devices"][0]["path"], "relay");
    EXPECT_EQ(status["summary"]["relay"], 1);

    // 直连腿真实探活（回环 UDP 回声）：翻 online/direct（直连优先）
    UdpEchoServer echo;
    ASSERT_TRUE(echo.ok());
    json probed = rpc_outcome_json(service.probe_device(
        json::array({"dev1", "127.0.0.1", std::to_string(echo.port())})));
    EXPECT_EQ(probed["state"], "online");
    EXPECT_EQ(probed["path"], "direct");
    EXPECT_EQ(probed["detail"], "udp echo ok");
    EXPECT_EQ(status["summary"]["direct"], 0);  // 上一次快照不受影响
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["summary"]["direct"], 1);
    EXPECT_EQ(status["summary"]["relay"], 0);

    // 回声服务撤下（echo 已析构）：探一个无监听的回环端口（未连接 UDP
    // 不吃 ICMP 差错 → select 超时）→ 探活失败且无中继在位 → offline
    probed = rpc_outcome_json(service.probe_device(json::array({"dev1", "127.0.0.1", "1"})));
    EXPECT_EQ(probed["state"], "offline");
    EXPECT_EQ(probed["detail"], "echo timeout");
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["devices"][0]["state"], "offline");
    EXPECT_EQ(status["summary"]["offline"], 1);

    // 中继恢复：可达 + relay → online/relay；时钟推过 stale 开窗 →
    // 惰性清扫翻 offline（detail=timeout）
    falcon::daemon::rpc::ChannelObservation relay2;
    relay2.reachable = true;
    relay2.using_relay = true;
    relay2.at = 1010;
    service.report_channel("dev1", relay2);
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["devices"][0]["state"], "online");
    EXPECT_EQ(status["devices"][0]["path"], "relay");
    *now = 1030;  // 超过 stale_seconds=10 的无观察窗
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["devices"][0]["state"], "offline");
    EXPECT_EQ(status["devices"][0]["path"], "");
    EXPECT_EQ(status["devices"][0]["detail"], "timeout");
    EXPECT_EQ(status["summary"]["offline"], 1);
}

/// HTTP 全链回环：配对入册 → falcon.connectionStatus 离线播种 →
/// falcon.connectionProbe 真实探活翻 online/direct → 死端口回落 offline；
/// 过滤未知 id / 探未知设备 / 坏参数各自报错。
TEST(JsonRpcServerConnectionTest, ConnectionRpcLoopbackStatusAndProbe) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::PairingService pairing(
        pairing_store_path("conn-b").generic_string());
    falcon::daemon::rpc::DeviceConnectionService service;
    service.set_pairing_service(&pairing);
    server.set_pairing_service(&pairing);
    server.set_device_connection_service(&service);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // 配对入册（NAS 本地流）；台账同源播种进连接状态表
    json started = call("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result")) << started.dump();
    json confirmed = call(
        "falcon.pairConfirm",
        json::array({started["result"]["code"], "客厅 NAS", "dev2"}));
    ASSERT_TRUE(confirmed.contains("result"));

    json status = call("falcon.connectionStatus", json::array());
    ASSERT_TRUE(status.contains("result")) << status.dump();
    ASSERT_EQ(status["result"]["devices"].size(), 1u);
    EXPECT_EQ(status["result"]["devices"][0]["id"], "dev2");
    EXPECT_EQ(status["result"]["devices"][0]["state"], "offline");
    EXPECT_EQ(status["result"]["summary"]["offline"], 1);

    // 真实 UDP 回声探活经 RPC：翻 online/direct
    UdpEchoServer echo;
    ASSERT_TRUE(echo.ok());
    json probed = call("falcon.connectionProbe",
                       json::array({"dev2", "127.0.0.1",
                                    std::to_string(echo.port())}));
    ASSERT_TRUE(probed.contains("result")) << probed.dump();
    EXPECT_EQ(probed["result"]["state"], "online");
    EXPECT_EQ(probed["result"]["path"], "direct");
    status = call("falcon.connectionStatus", json::array());
    EXPECT_EQ(status["result"]["summary"]["direct"], 1);
    EXPECT_EQ(status["result"]["summary"]["online"], 1);

    // 死端口：探活失败且无中继 → offline
    probed = call("falcon.connectionProbe",
                  json::array({"dev2", "127.0.0.1", "1"}));
    ASSERT_TRUE(probed.contains("result"));
    EXPECT_EQ(probed["result"]["state"], "offline");
    EXPECT_EQ(probed["result"]["detail"], "echo timeout");

    // 错误面：过滤 id 未知 / 探未知设备 / 参数形状
    json unknown = call("falcon.connectionStatus",
                        json::array({"no-such"}));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    unknown = call("falcon.connectionProbe",
                   json::array({"no-such", "127.0.0.1", "1"}));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    json bad = call("falcon.connectionProbe", json::array({"dev2"}));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);
    bad = call("falcon.connectionProbe",
               json::array({"dev2", "127.0.0.1", "not-a-port"}));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);
    bad = call("falcon.connectionProbe",
               json::array({"dev2", "127.0.0.1", "70000"}));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);
}

/// 方法登记与未注入服务：system.listMethods 含两方法；未注入时
/// -32603 与 browse/pair 族同语义。
TEST(JsonRpcServerConnectionTest, MethodsListedAndServiceUnavailableError) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    json req = {{"jsonrpc", "2.0"}, {"id", 1},
                {"method", "falcon.connectionStatus"},
                {"params", json::array()}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32603);

    json lm = {{"jsonrpc", "2.0"}, {"id", 2},
               {"method", "system.listMethods"}, {"params", json::array()}};
    json listed = jsonrpc_call("127.0.0.1", server.port(), lm);
    ASSERT_TRUE(listed.contains("result"));
    int connection_methods = 0;
    for (const auto& m : listed["result"]) {
        const std::string name = m.get<std::string>();
        if (name.rfind("falcon.connection", 0) == 0) ++connection_methods;
    }
    EXPECT_EQ(connection_methods, 3);  // status / probe / check（UI-D2D-001）
}

// ---- 设备传送（todo DDC-005b）：falcon.transfer* 三方法 ----------------

namespace {

/// 轮询等待传送行落到终态（worker 异步推进；20ms 步进 + 总超时）
bool wait_transfer_terminal(falcon::daemon::rpc::TransferService& svc,
                            const std::string& id, std::string& status_out,
                            int timeout_ms = 10000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        falcon::daemon::rpc::TransferRecord r;
        if (svc.record_snapshot(id, r) && r.status != "queued" &&
            r.status != "sending") {
            status_out = r.status;
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

/// 随机内容文件（确定性 mt19937，回归可复现）
std::filesystem::path make_random_file(const std::filesystem::path& dir,
                                       const std::string& name,
                                       std::size_t size) {
    std::filesystem::create_directories(dir);
    std::mt19937 rng(12345 + static_cast<unsigned>(size));
    std::vector<char> data(size);
    for (auto& b : data) {
        b = static_cast<char>(rng() & 0xff);
    }
    const auto path = dir / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return path;
}

std::string file_sha256(const std::filesystem::path& path) {
    return falcon::FileHasher::calculate_streaming(
        path.generic_string(), falcon::HashAlgorithm::SHA256);
}

/// 一对服务的回环装配：两服务 + 回环 transport 互投（测试各用例复用）
struct TransferLoopbackPair {
    falcon::daemon::rpc::TransferTransport ta;
    falcon::daemon::rpc::TransferTransport tb;
    falcon::daemon::rpc::TransferService sender;
    falcon::daemon::rpc::TransferService receiver;

    TransferLoopbackPair(
        falcon::daemon::rpc::TransferService::Config scfg,
        falcon::daemon::rpc::TransferService::Config rcfg)
        : sender(scfg), receiver(rcfg) {
        falcon::daemon::rpc::wire_loopback_transport(ta, tb);
        // 回环方向：sender 经 ta.send 出帧 → wire_loopback 落到 tb.deliver
        // → 必须投给 receiver；receiver 回帧经 tb.send → ta.deliver → sender
        ta.deliver = [this](const std::vector<uint8_t>& f) {
            sender.enqueue_inbound(f);
        };
        tb.deliver = [this](const std::vector<uint8_t>& f) {
            receiver.enqueue_inbound(f);
        };
        sender.bind_transport(&ta);
        receiver.bind_transport(&tb);
    }
};

} // namespace

/// 真实回环端到端（设计 §7 验收 1/2/5 形状，daemon 侧引擎）：多 CHUNK
/// 停等重装 + SHA-256 终验 + 原子改名 + 空文件往返，字节级相等。
TEST(JsonRpcServerTransferTest, TransferLoopbackEndsToEnd) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto big = make_random_file(tmp / "src", "报告 final v2.bin",
                                      1536 * 1024);  // 多 CHUNK + UTF-8 空格名
    const std::string expect_sha = file_sha256(big);

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 64 * 1024;
    rcfg.max_frame_bytes = 128 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);

    json submitted = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({"peer-b", big.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    const std::string id = submitted["id"];
    EXPECT_EQ(submitted["direction"], "send");

    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, id, status));
    EXPECT_EQ(status, "done");
    falcon::daemon::rpc::TransferRecord send_row;
    ASSERT_TRUE(pair.sender.record_snapshot(id, send_row));
    EXPECT_EQ(send_row.transferred, send_row.size);
    EXPECT_EQ(send_row.sha256, expect_sha);

    // 接收侧同一 id 对账 + 台账同形状（界面同一数据源）
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(pair.receiver.record_snapshot(id, recv_row));
    EXPECT_EQ(recv_row.direction, "receive");
    EXPECT_EQ(recv_row.status, "done");
    EXPECT_EQ(recv_row.transferred, recv_row.size);

    // 字节级相等 + 终验哈希 + .part 无残留
    const auto dest = recv_dir / "报告 final v2.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    {
        // 流必须在本作用域内关掉：Windows 上未关闭的 ifstream 会锁住文件，
        // 后面 remove_all(tmp) 会抛 "being used by another process"
        std::ifstream a(big, std::ios::binary), b(dest, std::ios::binary);
        ASSERT_TRUE(a && b);
        EXPECT_EQ(std::string(std::istreambuf_iterator<char>(a),
                              std::istreambuf_iterator<char>()),
                  std::string(std::istreambuf_iterator<char>(b),
                              std::istreambuf_iterator<char>()));
    }
    int entries = 0;
    for (const auto& e : std::filesystem::directory_iterator(recv_dir)) {
        (void)e;
        ++entries;
    }
    EXPECT_EQ(entries, 1);  // 只有成品，无 .part

    // 空文件往返（验收 5）：OFFER → ACCEPT → 无 CHUNK → DONE → RESULT
    const auto empty = make_random_file(tmp / "src", "empty.bin", 0);
    json submitted2 = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({"peer-b", empty.generic_string()})));
    ASSERT_TRUE(submitted2.contains("id"));
    std::string status2;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, submitted2["id"], status2));
    EXPECT_EQ(status2, "done");
    EXPECT_TRUE(std::filesystem::exists(recv_dir / "empty.bin"));

    // 收尾不清错：残留文件被占用时不能让用例以未捕获异常收场
    std::error_code cleanup_ec;
    std::filesystem::remove_all(tmp, cleanup_ec);
}

/// 提交期帧预算门 + 投递失败立即收口（DDC-005b "OFFER stall" 回归）：
/// 超预算的 chunk 必须在 submit 阶段被拒，而不是把帧发出去等看门狗；
/// 传输缝回 false 时对应传送必须立即 failed，不留 "sending" 行。
TEST(JsonRpcServerTransferTest, SubmitRejectsChunkAboveFrameBudget) {
    const auto tmp = std::filesystem::temp_directory_path() /
                     ("falcon-xfer-budget-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto src = make_random_file(tmp / "src", "budget.bin", 4096);

    falcon::daemon::rpc::TransferService::Config cfg;
    cfg.chunk_size = 64 * 1024;  // 64 KiB 载荷塞不进默认 65507 字节帧预算
    falcon::daemon::rpc::TransferService svc(cfg);
    // 先满足「传输已绑定」前置条件，才能落到帧预算门
    falcon::daemon::rpc::TransferTransport bound;
    bound.send = [](const std::vector<uint8_t>&) { return true; };
    bound.deliver = [](const std::vector<uint8_t>&) {};
    svc.bind_transport(&bound);

    json submitted = rpc_outcome_json(svc.submit_transfer(
        json::array({"peer-b", src.generic_string()})));
    ASSERT_TRUE(submitted.contains("error")) << submitted.dump();
    EXPECT_EQ(submitted["error"]["code"], -32000);
    EXPECT_NE(std::string(submitted["error"]["message"])
                  .find("frame budget"),
              std::string::npos)
        << submitted["error"]["message"].dump();
    // 被拒的提交不入册
    EXPECT_FALSE(submitted.contains("id"));

    std::filesystem::remove_all(tmp);
}

TEST(JsonRpcServerTransferTest, TransportRefusalFailsTransferImmediately) {
    const auto tmp = std::filesystem::temp_directory_path() /
                     ("falcon-xfer-refuse-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto src = make_random_file(tmp / "src", "refuse.bin", 4096);

    falcon::daemon::rpc::TransferService::Config cfg;
    cfg.watchdog_seconds = 30;  // 必须靠投递回执收口，而不是等超时
    falcon::daemon::rpc::TransferService svc(cfg);

    // 缝回 false = 帧没有真的出去（通道断/超出数据报上限）
    falcon::daemon::rpc::TransferTransport dead;
    dead.send = [](const std::vector<uint8_t>&) { return false; };
    dead.deliver = [](const std::vector<uint8_t>&) {};
    svc.bind_transport(&dead);

    json submitted = rpc_outcome_json(svc.submit_transfer(
        json::array({"peer-b", src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    const std::string id = submitted["id"];

    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(svc, id, status, 5000))
        << "transfer must settle without waiting out the 30s watchdog";
    EXPECT_EQ(status, "failed");
    falcon::daemon::rpc::TransferRecord row;
    ASSERT_TRUE(svc.record_snapshot(id, row));
    EXPECT_EQ(row.reason, "send failed");

    std::filesystem::remove_all(tmp);
}

/// 拒绝/超时/取消路径（验收 4 + 看门狗 §6）：终验名已存在 → refused
/// exists；发送侧尺寸门 → failed size；黑洞传输等帧 → timeout；用户
/// 取消 → canceled；接收侧坏名 → REFUSE name 且不入册。
TEST(JsonRpcServerTransferTest, TransferRefuseTimeoutCancelPaths) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-bad-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.save_dir = recv_dir.generic_string();

    // ① 终名已存在 → REFUSE exists → 发送侧 refused
    const auto src1 = make_random_file(tmp / "src", "dup.bin", 16 * 1024);
    std::filesystem::create_directories(recv_dir);
    { std::ofstream touch(recv_dir / "dup.bin", std::ios::binary); }
    {
        TransferLoopbackPair pair(scfg, rcfg);
        json s = rpc_outcome_json(pair.sender.submit_transfer(
            json::array({"peer-b", src1.generic_string()})));
        std::string st;
        ASSERT_TRUE(wait_transfer_terminal(pair.sender, s["id"], st));
        EXPECT_EQ(st, "refused");
        falcon::daemon::rpc::TransferRecord r;
        ASSERT_TRUE(pair.sender.record_snapshot(s["id"], r));
        EXPECT_EQ(r.reason, "exists");
        // 接收侧被拒 OFFER 不入册
        EXPECT_TRUE(pair.receiver.records_snapshot().empty());
    }

    // ② 发送侧尺寸门（worker 上限 1 KiB，文件 16 KiB）→ failed size，
    //    帧不出门（黑洞对端收不到任何帧）
    const auto src2 = make_random_file(tmp / "src", "big.bin", 16 * 1024);
    {
        falcon::daemon::rpc::TransferService::Config tiny = scfg;
        tiny.max_file_size = 1024;
        falcon::daemon::rpc::TransferTransport blackhole;
        blackhole.send = [](const std::vector<uint8_t>&) { return true; };
        falcon::daemon::rpc::TransferService solo(tiny);
        solo.bind_transport(&blackhole);
        json s = rpc_outcome_json(solo.submit_transfer(json::array({"peer-b", src2.generic_string()})));
        std::string st;
        ASSERT_TRUE(wait_transfer_terminal(solo, s["id"], st));
        EXPECT_EQ(st, "failed");
        falcon::daemon::rpc::TransferRecord r;
        ASSERT_TRUE(solo.record_snapshot(s["id"], r));
        EXPECT_EQ(r.reason, "size");
    }

    // ③ 黑洞传输等帧超时 → failed timeout（watchdog 1s）
    {
        falcon::daemon::rpc::TransferService::Config slow = scfg;
        slow.watchdog_seconds = 1;
        falcon::daemon::rpc::TransferTransport blackhole;
        blackhole.send = [](const std::vector<uint8_t>&) { return true; };
        falcon::daemon::rpc::TransferService solo(slow);
        solo.bind_transport(&blackhole);
        json s = rpc_outcome_json(solo.submit_transfer(json::array({"peer-b", src2.generic_string()})));
        std::string st;
        ASSERT_TRUE(wait_transfer_terminal(solo, s["id"], st, 5000));
        EXPECT_EQ(st, "failed");
        falcon::daemon::rpc::TransferRecord r;
        ASSERT_TRUE(solo.record_snapshot(s["id"], r));
        EXPECT_EQ(r.reason, "timeout");
    }

    // ④ 用户取消（黑洞传输在途取消）→ canceled
    {
        falcon::daemon::rpc::TransferTransport blackhole;
        blackhole.send = [](const std::vector<uint8_t>&) { return true; };
        falcon::daemon::rpc::TransferService solo(scfg);
        solo.bind_transport(&blackhole);
        json s = rpc_outcome_json(solo.submit_transfer(json::array({"peer-b", src2.generic_string()})));
        const std::string id = s["id"];
        json c = rpc_outcome_json(solo.cancel_transfer(json::array({id})));
        ASSERT_TRUE(c.contains("id")) << c.dump();
        std::string st;
        ASSERT_TRUE(wait_transfer_terminal(solo, id, st));
        EXPECT_EQ(st, "canceled");
        // 终态行再取消 → -32000
        json again = rpc_outcome_json(solo.cancel_transfer(json::array({id})));
        ASSERT_TRUE(again.contains("error"));
        EXPECT_EQ(again["error"]["code"], -32000);
    }

    // ⑤ 接收侧坏名（../ 路径分隔）→ REFUSE reason=name 且不入册
    {
        TransferLoopbackPair pair(scfg, rcfg);
        // 手工构造 OFFER 帧（绕过发送侧的文件名门，直测接收侧净化）
        std::vector<uint8_t> frame = falcon::daemon::rpc::make_transfer_frame(
            0x01, json{{"id", "xfer-evil"}, {"name", "../evil.bin"},
                       {"size", 8}, {"sha256", std::string(64, 'a')},
                       {"chunk", 65536}});
        std::vector<std::vector<uint8_t>> replies;
        pair.tb.send = [&](const std::vector<uint8_t>& f) {
            replies.push_back(f);  // 捕获接收侧回帧
            return true;
        };
        pair.receiver.enqueue_inbound(frame);
        for (int i = 0; i < 50 && replies.empty(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_EQ(replies.size(), 1u);
        std::uint8_t type = 0;
        json body;
        std::vector<uint8_t> payload;
        ASSERT_TRUE(falcon::daemon::rpc::parse_transfer_frame(
            replies[0], type, body, payload));
        EXPECT_EQ(type, 0x03);  // REFUSE
        EXPECT_EQ(body["reason"], "name");
        EXPECT_TRUE(pair.receiver.records_snapshot().empty());
    }

    std::filesystem::remove_all(tmp);
}

/// RPC 面回环：HTTP 提交 → 状态查询轮询到 done → 成品字节一致；错误面
/// （未绑定传输缝 / 非常规文件 / 坏参数 / 未知 id 取消与查询）；
/// listMethods 含三方法。
TEST(JsonRpcServerTransferTest, TransferRpcLoopbackSubmitStatusCancel) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-rpc-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "rpc.bin", 300 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);

    // daemon 侧服务 = 发送端；对端接收服务在测试体，回环 transport 互投
    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.save_dir = recv_dir.generic_string();
    falcon::daemon::rpc::TransferService daemon_side(scfg);
    falcon::daemon::rpc::TransferService peer_side(rcfg);
    falcon::daemon::rpc::TransferTransport ta, tb;
    falcon::daemon::rpc::wire_loopback_transport(ta, tb);
    // daemon 侧 = 发送端：ta.send 出帧 → tb.deliver → 对端接收服务；
    // 对端回帧 → ta.deliver → daemon 侧
    ta.deliver = [&daemon_side](const std::vector<uint8_t>& f) {
        daemon_side.enqueue_inbound(f);
    };
    tb.deliver = [&peer_side](const std::vector<uint8_t>& f) {
        peer_side.enqueue_inbound(f);
    };
    daemon_side.bind_transport(&ta);
    peer_side.bind_transport(&tb);
    server.set_transfer_service(&daemon_side);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // 提交（params[0]=对端 id、params[1]=本地路径）→ id
    json submitted = call("falcon.transferSubmit",
                          json::array({"peer-x", src.generic_string()}));
    ASSERT_TRUE(submitted.contains("result")) << submitted.dump();
    const std::string id = submitted["result"]["id"];
    EXPECT_EQ(submitted["result"]["direction"], "send");

    // 状态查询轮询到终态（worker 异步推进）
    std::string final_status;
    for (int i = 0; i < 500; ++i) {
        json st = call("falcon.transferStatus", json::array({id}));
        ASSERT_TRUE(st.contains("result")) << st.dump();
        const auto& rows = st["result"]["transfers"];
        ASSERT_EQ(rows.size(), 1u);
        const std::string s = rows[0]["status"];
        if (s != "queued" && s != "sending") {
            final_status = s;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_EQ(final_status, "done");

    // 汇总面 + 成品字节一致 + 接收侧台账
    json st = call("falcon.transferStatus", json::array());
    ASSERT_TRUE(st.contains("result"));
    EXPECT_EQ(st["result"]["summary"]["done"], 1);
    const auto dest = recv_dir / "rpc.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(peer_side.record_snapshot(id, recv_row));
    EXPECT_EQ(recv_row.direction, "receive");
    EXPECT_EQ(recv_row.status, "done");

    // 错误面：未知 id 查询与取消 → -32000；目录（非常规文件）→ -32000；
    // 坏参数形状 → -32602
    json unknown = call("falcon.transferStatus", json::array({"no-such"}));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    unknown = call("falcon.transferCancel", json::array({"no-such"}));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    json notfile = call("falcon.transferSubmit",
                        json::array({"peer-x", (tmp / "src").generic_string()}));
    ASSERT_TRUE(notfile.contains("error"));
    EXPECT_EQ(notfile["error"]["code"], -32000);
    json bad = call("falcon.transferSubmit", json::array({"peer-x"}));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);

    // 未绑定传输缝的独立服务：submit 报 -32000（设备通道未接线前的诚实面）
    {
        falcon::daemon::rpc::TransferService unbound;
        json err = rpc_outcome_json(unbound.submit_transfer(
            json::array({"peer-x", src.generic_string()})));
        ASSERT_TRUE(err.contains("error"));
        EXPECT_EQ(err["error"]["code"], -32000);
    }

    // listMethods：falcon.transfer* 恰四个（transferFrame = 临时帧泵面）
    json lm = call("system.listMethods", json::array());
    ASSERT_TRUE(lm.contains("result"));
    int transfer_methods = 0;
    for (const auto& m : lm["result"]) {
        const std::string name = m.get<std::string>();
        if (name.rfind("falcon.transfer", 0) == 0) ++transfer_methods;
    }
    EXPECT_EQ(transfer_methods, 4);

    std::filesystem::remove_all(tmp);
}


// ---- UI-D2D-001：RPC 帧泵传输面（falcon.transferFrame + 路由 + 探针） ----

#include "rpc/rpc_transfer_transport.hpp"

namespace {

/// 测试文件临时根（一用例一 tag；pid 兜底防串扰）
std::filesystem::path d2d_tmp_dir(const char* tag) {
    return std::filesystem::temp_directory_path()
           / ("falcon-d2d-" + std::string(tag) + "-"
              + std::to_string(getpid()));
}

/// 帧泵缝类型（可读别名）
using PostFrameFn = std::function<falcon::daemon::rpc::RpcDispatchOutcome(
    const std::string& endpoint, const std::string& frame_hex,
    const std::string& self_endpoint)>;

/// 单个 transport 的最小 Deps（各用例按需覆盖字段）
falcon::daemon::rpc::RpcTransferTransport::Deps base_deps(
    const std::string& self, PostFrameFn post) {
    falcon::daemon::rpc::RpcTransferTransport::Deps deps;
    deps.self_endpoint = self;
    deps.post_frame = std::move(post);
    return deps;
}

} // namespace

/// 路由登记（UI-D2D-001 核心机制）：submit observer 登记 transfer id →
/// 对端台账 endpoint（出站寻址源）；accept_inbound 登记发送侧自报基址
///（回帧寻址源）；无路由的出站帧丢弃；形状非法的入站帧拒收。
TEST(RpcTransferTransportTest, RoutesSubmitInboundAndDropsUnrouted) {
    std::vector<std::string> posted_to;
    std::vector<std::string> posted_self;

    falcon::daemon::rpc::RpcTransferTransport::Deps deps =
        base_deps("a-base", [&](const std::string& endpoint,
                                const std::string& frame_hex,
                                const std::string& self) {
            (void)frame_hex;
            posted_to.push_back(endpoint);
            posted_self.push_back(self);
            return nlohmann::json{{"accepted", true}};
        });
    deps.resolve_endpoint = [](const std::string& device_id) {
        return device_id == "dev-b" ? std::string("10.0.0.9:6800")
                                    : std::string{};
    };
    std::vector<std::vector<uint8_t>> sunk;
    deps.inbound_sink = [&](const std::vector<uint8_t>& f) {
        sunk.push_back(f);
    };
    falcon::daemon::rpc::RpcTransferTransport rt(deps);

    // submit observer：dev-b 有台账基址 → 路由登记；未知设备 → 空路由
    rt.observe_submit("t1", "dev-b");
    rt.observe_submit("t2", "dev-unknown");
    EXPECT_TRUE(rt.has_route("t1"));
    EXPECT_TRUE(rt.has_route("t2"));  // 登记了（空串），出站时按空丢弃
    EXPECT_FALSE(rt.has_route("t9"));

    // 出站：t1 有非空路由 → 帧泵收到对端基址 + 本端自报基址
    std::vector<uint8_t> offer = falcon::daemon::rpc::make_transfer_frame(
        0x01, json{{"id", "t1"}, {"name", "a.bin"}, {"size", 1},
                   {"sha256", std::string(64, 'a')}, {"chunk", 65536}});
    rt.transport().send(offer);
    ASSERT_EQ(posted_to.size(), 1u);
    EXPECT_EQ(posted_to[0], "10.0.0.9:6800");
    EXPECT_EQ(posted_self[0], "a-base");

    // 出站：t9 无路由 → 丢弃（看门狗按等帧超时收口，不猜地址）
    std::vector<uint8_t> orphan = falcon::daemon::rpc::make_transfer_frame(
        0x01, json{{"id", "t9"}, {"name", "x.bin"}, {"size", 1},
                   {"sha256", std::string(64, 'b')}, {"chunk", 65536}});
    rt.transport().send(orphan);
    EXPECT_EQ(posted_to.size(), 1u);

    // 入站：发送侧自报基址登记回帧路由 + 帧投入站汇
    std::vector<uint8_t> accept = falcon::daemon::rpc::make_transfer_frame(
        0x02, json{{"id", "t3"}});
    EXPECT_TRUE(rt.accept_inbound("10.0.0.7:6800", accept));
    ASSERT_EQ(sunk.size(), 1u);
    EXPECT_EQ(sunk[0], accept);
    ASSERT_TRUE(rt.has_route("t3"));
    // 回帧走入站登记的路由
    rt.transport().send(accept);
    ASSERT_EQ(posted_to.size(), 2u);
    EXPECT_EQ(posted_to[1], "10.0.0.7:6800");

    // 入站形状非法（坏头）→ 拒收不投汇
    EXPECT_FALSE(rt.accept_inbound("10.0.0.7:6800", {0x00, 0x01}));
    EXPECT_EQ(sunk.size(), 1u);
}

/// 帧泵回环全链（协议面复用 DDC-005b 停等引擎）：两 TransferService +
/// 两 RpcTransferTransport 互为对端（假泵直投对端 accept_inbound），
/// 多 CHUNK 文件字节级往返。出站路由两条登记路径都真实参与：发送侧
/// submit observer（台账基址）+ 接收侧入站自报基址（回帧寻址）。
TEST(RpcTransferTransportTest, FramePumpLoopbackTransfersFile) {
    const auto tmp = d2d_tmp_dir("pump");
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "pump.bin", 700 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 64 * 1024;
    rcfg.max_frame_bytes = 128 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    falcon::daemon::rpc::TransferService sender(scfg);
    falcon::daemon::rpc::TransferService receiver(rcfg);

    // 互相直投的对端指针（两 transport 循环引用；submit 前已就位）
    falcon::daemon::rpc::RpcTransferTransport* peer_a = nullptr;
    falcon::daemon::rpc::RpcTransferTransport* peer_b = nullptr;
    // A（发送侧）：出站路由来自 submit observer；假泵把 hex 帧投到 B
    // 入站（自报 a-base，B 据此登记回帧路由）。B 的回帧全部走 A 站
    // 入站登记的路由，本侧出站只会在 submit 时打台账学到的对端基址
    falcon::daemon::rpc::RpcTransferTransport::Deps da = base_deps(
        "a-base", [&peer_b](const std::string& endpoint,
                            const std::string& frame_hex,
                            const std::string& self) {
            EXPECT_EQ(endpoint, "b-base");
            EXPECT_EQ(self, "a-base");
            EXPECT_NE(peer_b, nullptr);
            if (peer_b) {
                EXPECT_TRUE(peer_b->accept_inbound(
                    self, hex_to_frame_bytes(frame_hex)));
            }
            return nlohmann::json{{"accepted", true}};
        });
    // 台账基址与对端自报基址是同一地址（生产同形）：两路路由登记
    // 同源，OFFER 出站打 b-base、回帧后路由仍为 b-base
    da.resolve_endpoint = [](const std::string& id) {
        return id == "dev-b" ? std::string("b-base") : std::string{};
    };
    da.inbound_sink = [&sender](const std::vector<uint8_t>& f) {
        // A 入站 = B 的回帧（ACCEPT/ACK/RESULT）→ 发送侧服务
        sender.enqueue_inbound(f);
    };
    falcon::daemon::rpc::RpcTransferTransport ra(std::move(da));
    // B（接收侧）：台账不可知（接收侧回帧路由 = 入站自报基址）；假泵
    // 把回帧投到 A 入站（自报 b-base）
    falcon::daemon::rpc::RpcTransferTransport::Deps db = base_deps(
        "b-base", [&peer_a](const std::string& endpoint,
                            const std::string& frame_hex,
                            const std::string& self) {
            EXPECT_EQ(endpoint, "a-base");
            EXPECT_EQ(self, "b-base");
            EXPECT_NE(peer_a, nullptr);
            if (peer_a) {
                EXPECT_TRUE(peer_a->accept_inbound(
                    self, hex_to_frame_bytes(frame_hex)));
            }
            return nlohmann::json{{"accepted", true}};
        });
    db.inbound_sink = [&receiver](const std::vector<uint8_t>& f) {
        // B 入站 = A 的出站帧（OFFER/CHUNK/DONE）→ 接收侧服务
        receiver.enqueue_inbound(f);
    };
    falcon::daemon::rpc::RpcTransferTransport rb(std::move(db));
    peer_a = &ra;
    peer_b = &rb;

    sender.bind_transport(&ra.transport());
    sender.set_submit_observer([&ra](const std::string& id,
                                     const std::string& device) {
        ra.observe_submit(id, device);
    });
    receiver.bind_transport(&rb.transport());

    json submitted = rpc_outcome_json(sender.submit_transfer(
        json::array({"dev-b", src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(sender, submitted["id"], status));
    EXPECT_EQ(status, "done");

    const auto dest = recv_dir / "pump.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(receiver.record_snapshot(submitted["id"], recv_row));
    EXPECT_EQ(recv_row.direction, "receive");
    EXPECT_EQ(recv_row.status, "done");

    std::filesystem::remove_all(tmp);
}

/// falcon.transferFrame 分派面：未注入帧泵 -32603；坏 hex（奇数长/非
/// hex 位/空帧/坏头）-32602；合法帧 accepted + 投入站汇 + 自报基址
/// 登记；secret 配置时走既有 token 闸（-32001）——pairExchange 的豁免
/// 不覆盖本方法（临时传输面的鉴权边界，header 注记）。
TEST(JsonRpcServerTransferTest, TransferFrameDispatchAndTokenGate) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // 未注入帧泵：-32603（与 browse/pair/connection 族同语义）
    json resp = call("falcon.transferFrame", json::array({"00"}));
    ASSERT_TRUE(resp.contains("error")) << resp.dump();
    EXPECT_EQ(resp["error"]["code"], -32603);

    std::vector<std::vector<uint8_t>> sunk;
    falcon::daemon::rpc::RpcTransferTransport::Deps deps = base_deps(
        "self-base", [](const std::string&, const std::string&,
                        const std::string&) {
            return nlohmann::json{{"accepted", true}};
        });
    deps.inbound_sink = [&](const std::vector<uint8_t>& f) {
        sunk.push_back(f);
    };
    falcon::daemon::rpc::RpcTransferTransport rt(std::move(deps));
    server.set_transfer_transport(&rt);

    // 坏 hex：奇数长度 / 非 hex 位 / 空帧 / 缺参
    resp = call("falcon.transferFrame", json::array({"abc"}));
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);
    resp = call("falcon.transferFrame", json::array({"zz"}));
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);
    resp = call("falcon.transferFrame", json::array({""}));
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);
    resp = call("falcon.transferFrame", json::array());
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);

    // 合法帧（类型字节任意——形状门在分派层，协议语义在引擎）：
    // accepted true + 投入站汇 + 自报基址登记为回帧路由
    std::vector<uint8_t> frame = falcon::daemon::rpc::make_transfer_frame(
        0x02, json{{"id", "t-frame"}});
    const std::string hex = frames_to_hex(frame);
    resp = call("falcon.transferFrame",
                json::array({hex, "10.0.0.5:6800"}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["accepted"], true);
    ASSERT_EQ(sunk.size(), 1u);
    EXPECT_EQ(sunk[0], frame);
    EXPECT_TRUE(rt.has_route("t-frame"));

    // 形状非法的载荷（头部长度超出实际）→ -32602
    resp = call("falcon.transferFrame", json::array({"0001020304"}));
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);
    EXPECT_EQ(sunk.size(), 1u);

    // token 闸：无 token 直打 → -32001
    json gated = jsonrpc_call("127.0.0.1", server.port(),
                              {{"jsonrpc", "2.0"}, {"id", 2},
                               {"method", "falcon.transferFrame"},
                               {"params", json::array({hex})}});
    ASSERT_TRUE(gated.contains("error"));
    EXPECT_EQ(gated["error"]["code"], -32001);
    EXPECT_EQ(sunk.size(), 1u);
}

// ---- DDC-008a 入站授权门：接收侧处理 OFFER 前按发送方设备 id 查表 ----

namespace {

/// DDC-008a 用合法 64-hex 设备 id（DevicePermissionStore::grant 要求形状）
std::string device_id_from_seed(const std::string& seed) {
    static const char* hexdigits = "0123456789abcdef";
    std::string id(64, '0');
    for (std::size_t i = 0; i < id.size(); ++i) {
        id[i] = hexdigits[(static_cast<unsigned char>(seed[i % seed.size()]) +
                           i) % 16];
    }
    return id;
}

} // namespace

/// 授权门未放行（default-deny）：OFFER 在落账/落盘之前被拒，发送方收
/// REFUSE(unauthorized)，接收侧零台账、目录都不创建（撤权后的形状同此）
TEST(JsonRpcServerTransferTest, InboundAuthorizerDeniesUngrantedSender) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "denied.bin", 64 * 1024);

    falcon::net::DevicePermissionStore grants;  // 空表 = 全部默认拒绝
    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 16 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 16 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);
    pair.receiver.set_inbound_authorizer(
        [&grants](const std::string& peer) {
            return grants.check(peer,
                                falcon::net::DeviceCapability::kFileTransfer);
        });

    const std::string peer = device_id_from_seed("dev-a");
    json submitted = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({peer, src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    const std::string id = submitted["id"];

    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, id, status));
    EXPECT_EQ(status, "refused");
    falcon::daemon::rpc::TransferRecord send_row;
    ASSERT_TRUE(pair.sender.record_snapshot(id, send_row));
    EXPECT_EQ(send_row.reason, "unauthorized");

    // 接收侧：无台账行、无落盘目录（先于校验/落账/落盘的证明）
    falcon::daemon::rpc::TransferRecord recv_row;
    EXPECT_FALSE(pair.receiver.record_snapshot(id, recv_row));
    EXPECT_FALSE(std::filesystem::exists(recv_dir));
    std::filesystem::remove_all(tmp);
}

/// 授权门放行：获准设备的传送照常走完（字节级一致 + SHA 终验），
/// 接收台账 from 记账（发送方自报，DDC-002b 前的过渡形态）
TEST(JsonRpcServerTransferTest, InboundAuthorizerAllowsGrantedSender) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-ok-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "granted.bin", 200 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::net::DevicePermissionStore grants;
    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 32 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 32 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);
    pair.receiver.set_inbound_authorizer(
        [&grants](const std::string& peer) {
            return grants.check(peer,
                                falcon::net::DeviceCapability::kFileTransfer);
        });

    const std::string peer = device_id_from_seed("dev-a");
    grants.grant(peer, falcon::net::DeviceCapability::kFileTransfer, "tester");

    json submitted = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({peer, src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    const std::string id = submitted["id"];

    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, id, status));
    EXPECT_EQ(status, "done");

    const auto dest = recv_dir / "granted.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(pair.receiver.record_snapshot(id, recv_row));
    EXPECT_EQ(recv_row.status, "done");
    EXPECT_EQ(recv_row.device_id, peer);
    std::filesystem::remove_all(tmp);
}

/// 撤权即刻生效：先传成功，revoke 后的新请求被拒（reason=unauthorized，
/// 非 exists——门先于一切校验），早前成品不受影响
TEST(JsonRpcServerTransferTest, InboundAuthorizerRevokedSenderRejectedAgain) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-rev-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "gated.bin", 96 * 1024);

    falcon::net::DevicePermissionStore grants;
    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 16 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 16 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);
    pair.receiver.set_inbound_authorizer(
        [&grants](const std::string& peer) {
            return grants.check(peer,
                                falcon::net::DeviceCapability::kFileTransfer);
        });

    const std::string peer = device_id_from_seed("dev-a");
    grants.grant(peer, falcon::net::DeviceCapability::kFileTransfer, "tester");
    json first = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({peer, src.generic_string()})));
    ASSERT_TRUE(first.contains("id"));
    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, first["id"], status));
    ASSERT_EQ(status, "done");

    grants.revoke(peer, falcon::net::DeviceCapability::kFileTransfer,
                  "tester");
    json second = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({peer, src.generic_string()})));
    ASSERT_TRUE(second.contains("id"));
    const std::string id2 = second["id"];
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, id2, status));
    EXPECT_EQ(status, "refused");
    falcon::daemon::rpc::TransferRecord send_row;
    ASSERT_TRUE(pair.sender.record_snapshot(id2, send_row));
    EXPECT_EQ(send_row.reason, "unauthorized");

    // 第二次请求零台账零落盘；第一份成品原样在位
    falcon::daemon::rpc::TransferRecord recv_row;
    EXPECT_FALSE(pair.receiver.record_snapshot(id2, recv_row));
    EXPECT_TRUE(std::filesystem::exists(recv_dir / "gated.bin"));
    EXPECT_FALSE(std::filesystem::exists(recv_dir / "gated.bin.part"));
    std::filesystem::remove_all(tmp);
}

/// 未设授权门 = 既有行为不变（回归守卫：授权面默认收起）
TEST(JsonRpcServerTransferTest, NoInboundAuthorizerKeepsLegacyAccept) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-legacy-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "legacy.bin", 64 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 16 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 16 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);  // 不调 set_inbound_authorizer

    json submitted = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({"peer-b", src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    std::string status;
    ASSERT_TRUE(
        wait_transfer_terminal(pair.sender, submitted["id"], status));
    EXPECT_EQ(status, "done");
    ASSERT_TRUE(std::filesystem::exists(recv_dir / "legacy.bin"));
    EXPECT_EQ(file_sha256(recv_dir / "legacy.bin"), expect_sha);
    std::filesystem::remove_all(tmp);
}

/// 伪造/缺 from 的 OFFER 同形走 default-deny：手工构造帧直投接收侧，
/// REFUSE(unauthorized) 可在发送侧拦到（门先于 auto_accept/name/size 校验）
TEST(JsonRpcServerTransferTest, ForgedOfferWithoutGrantRefusedBeforeState) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-forge-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";

    falcon::net::DevicePermissionStore grants;  // 空表
    falcon::daemon::rpc::TransferService::Config scfg;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.save_dir = recv_dir.generic_string();
    falcon::daemon::rpc::TransferTransport ta, tb;
    falcon::daemon::rpc::TransferService sender(scfg), receiver(rcfg);
    falcon::daemon::rpc::wire_loopback_transport(ta, tb);
    std::mutex frames_mu;
    std::vector<std::vector<uint8_t>> sender_frames;
    ta.deliver = [&](const std::vector<uint8_t>& f) {
        {
            std::lock_guard<std::mutex> lock(frames_mu);
            sender_frames.push_back(f);
        }
        sender.enqueue_inbound(f);
    };
    tb.deliver = [&](const std::vector<uint8_t>& f) {
        receiver.enqueue_inbound(f);
    };
    sender.bind_transport(&ta);
    receiver.bind_transport(&tb);
    receiver.set_inbound_authorizer([&grants](const std::string& peer) {
        return grants.check(peer,
                            falcon::net::DeviceCapability::kFileTransfer);
    });

    // 形状合法但无 from 字段（缺 from 同空串 → default-deny 拒绝）
    receiver.enqueue_inbound(falcon::daemon::rpc::make_transfer_frame(
        0x01, json{{"id", "t-forge"},
                   {"name", "forge.bin"},
                   {"size", 4},
                   {"sha256", std::string(64, 'a')},
                   {"chunk", 1024}}));

    // 形状合法、from 是合法但未获准的 64-hex
    receiver.enqueue_inbound(falcon::daemon::rpc::make_transfer_frame(
        0x01, json{{"id", "t-forge2"},
                   {"from", device_id_from_seed("dev-b")},
                   {"name", "forge2.bin"},
                   {"size", 4},
                   {"sha256", std::string(64, 'b')},
                   {"chunk", 1024}}));

    // 同步锚：两帧的 REFUSE 都回到发送侧（不猜 worker 时序）。锁只在
    // 读取瞬间持有——sleep 必须在锁外，否则 worker 的 deliver 被饿死
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(frames_mu);
            if (sender_frames.size() >= 2u) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_EQ(sender_frames.size(), 2u);

    for (int i = 0; i < 2; ++i) {
        std::vector<std::vector<uint8_t>> frames;
        {
            std::lock_guard<std::mutex> lock(frames_mu);
            frames = sender_frames;
        }
        std::uint8_t type = 0;
        nlohmann::json body;
        std::vector<uint8_t> payload;
        ASSERT_TRUE(falcon::daemon::rpc::parse_transfer_frame(
            frames[static_cast<std::size_t>(i)], type, body, payload));
        EXPECT_EQ(type, 0x03);  // REFUSE
        EXPECT_EQ(body["reason"], "unauthorized");
        EXPECT_EQ(body["id"], i == 0 ? "t-forge" : "t-forge2");
    }
    // 接收侧零状态：无台账行、无落盘目录
    EXPECT_TRUE(receiver.records_snapshot().empty());
    EXPECT_FALSE(std::filesystem::exists(recv_dir));
    std::filesystem::remove_all(tmp);
}

/// falcon.connectionCheck（UI-D2D-001 在线探针）：台账 endpoint 缺失 →
/// offline + 重配对文案（非错误，UI 置灰数据源）；探活成功 →
/// online/direct "rpc probe ok"；失败 → offline "rpc probe failed"；
/// 未配探针 + 有 endpoint → -32000；未知设备 -32000 / 缺参 -32602；
/// connectionStatus 行携带 endpoint 字段（置灰判定的另一数据源）。
TEST(JsonRpcServerConnectionTest, ConnectionCheckRpcProbeSeam) {
    falcon::daemon::rpc::PairingService pairing(
        pairing_store_path("check-probe").generic_string());
    json started = rpc_outcome_json(pairing.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    // NAS 本地流入册：无 endpoint（本地确认/旧台账路径）
    json confirmed = rpc_outcome_json(pairing.confirm_pairing(
        json::array({started["code"], "书房笔记本", "dev3"})));
    ASSERT_TRUE(confirmed.contains("paired"));

    falcon::daemon::rpc::DeviceConnectionService service;
    service.set_pairing_service(&pairing);

    // endpoint 缺失：offline + 原因文案（不是错误）
    json checked = rpc_outcome_json(service.check_device(json::array({"dev3"})));
    EXPECT_EQ(checked["state"], "offline");
    EXPECT_EQ(checked["endpoint"], "");
    EXPECT_EQ(checked["detail"], "no endpoint known; re-pair with endpoint");
    json status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["summary"]["offline"], 1);
    ASSERT_EQ(status["devices"].size(), 1u);
    EXPECT_EQ(status["devices"][0]["endpoint"], "");

    // 未知设备 → -32000；缺参 → -32602
    json unknown = rpc_outcome_json(service.check_device(json::array({"no-such"})));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    json bad = rpc_outcome_json(service.check_device(json::array()));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);

    // pair_enter 回环入册一台带 endpoint 的设备（fake 泵；应答侧经
    // params[1] 学到发起侧自报基址）
    falcon::daemon::rpc::PairingService peer(
        pairing_store_path("check-probe-peer").generic_string(), 120);
    json started2 = rpc_outcome_json(peer.start_pairing(json::array()));
    ASSERT_TRUE(started2.contains("code"));
    falcon::daemon::rpc::PairingService initiator(
        pairing_store_path("check-probe-init").generic_string(), 120);
    initiator.set_pair_pump([&peer](const std::string&,
                                    const std::string& frame_hex)
                                -> falcon::daemon::rpc::RpcDispatchOutcome {
        return peer.pair_exchange(json::array({frame_hex, "10.0.0.2:6800"}));
    });
    json entered = rpc_outcome_json(initiator.pair_enter(
        json::array({pairing_code_body(started2["code"].get<std::string>()),
                     "10.0.0.9:6800"})));
    ASSERT_TRUE(entered.contains("state")) << entered.dump();
    ASSERT_EQ(initiator.devices().size(), 1u);
    ASSERT_EQ(peer.devices().size(), 1u);
    // 发起侧学到拨号基址；应答侧学到自报基址；pairStatus 同源暴露
    EXPECT_EQ(initiator.devices()[0].endpoint, "10.0.0.9:6800");
    EXPECT_EQ(peer.devices()[0].endpoint, "10.0.0.2:6800");
    json ps = peer.pair_status(json::array());
    ASSERT_EQ(ps["devices"].size(), 1u);
    EXPECT_EQ(ps["devices"][0]["endpoint"], "10.0.0.2:6800");

    // 台账 JSON 往返：endpoint 落盘、重实例恢复
    const auto init_store =
        pairing_store_path("check-probe-init").generic_string();
    {
        falcon::daemon::rpc::PairingService reloaded(init_store, 120);
        ASSERT_EQ(reloaded.devices().size(), 1u);
        EXPECT_EQ(reloaded.devices()[0].endpoint, "10.0.0.9:6800");
    }

    // 探针缝：注入 fake probe 逐态翻转（服务需挂在 initiator 台账上）
    falcon::daemon::rpc::DeviceConnectionService probed;
    probed.set_pairing_service(&initiator);
    const std::string dev_id = initiator.devices()[0].id;

    // 未配探针 + 有 endpoint → -32000（诚实面，不静默 offline）
    json noprobe = rpc_outcome_json(probed.check_device(json::array({dev_id})));
    ASSERT_TRUE(noprobe.contains("error")) << noprobe.dump();
    EXPECT_EQ(noprobe["error"]["code"], -32000);
    EXPECT_NE(noprobe["error"]["message"].get<std::string>().find("probe"),
              std::string::npos);

    std::atomic<bool> last_probe_ok{false};
    probed.set_rpc_probe([&last_probe_ok](const std::string& endpoint) {
        EXPECT_EQ(endpoint, "10.0.0.9:6800");
        return last_probe_ok.load();
    });
    // 失败 → offline + rpc probe failed
    json down = rpc_outcome_json(probed.check_device(json::array({dev_id})));
    EXPECT_EQ(down["state"], "offline");
    EXPECT_EQ(down["detail"], "rpc probe failed");
    // 成功 → online/direct + rpc probe ok，汇总对应
    last_probe_ok = true;
    json up = rpc_outcome_json(probed.check_device(json::array({dev_id})));
    EXPECT_EQ(up["state"], "online");
    EXPECT_EQ(up["path"], "direct");
    EXPECT_EQ(up["detail"], "rpc probe ok");
    json s2 = rpc_outcome_json(probed.connection_status(json::array()));
    EXPECT_EQ(s2["summary"]["online"], 1);
    EXPECT_EQ(s2["summary"]["direct"], 1);
}

/// UI-D2D-001 全链路（两台真 daemon 回环 HTTP）：真配对（pair 泵随帧
/// 自报基址 → 双向台账互学 endpoint）→ A 经 RPC 提交已下载文件 → 帧泵
/// 传输（OFFER/CHUNK/ACK/DONE/RESULT 走 falcon.transferFrame）→ B 落盘
/// → SHA-256 与源文件一致；离线/无路由路径由单元测试覆盖。
TEST(JsonRpcServerTransferTest, TransferOverRpcFramesHttpEndToEnd) {
    const auto tmp = d2d_tmp_dir("e2e");
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "e2e 报告.bin", 300 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::DownloadEngine ea, eb;
    falcon::daemon::rpc::JsonRpcServerConfig cga;
    cga.listen_port = 0;  // 未配 secret：临时传输面的默认姿势（header 注记）
    falcon::daemon::rpc::JsonRpcServerConfig cgb;
    cgb.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer sa(&ea, cga);
    falcon::daemon::rpc::JsonRpcServer sb(&eb, cgb);

    falcon::daemon::rpc::PairingService pa(
        pairing_store_path("e2e-t-init").generic_string(), 120);
    falcon::daemon::rpc::PairingService pb(
        pairing_store_path("e2e-t-peer").generic_string(), 120);

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 64 * 1024;
    rcfg.max_frame_bytes = 128 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    falcon::daemon::rpc::TransferService xa(scfg);
    falcon::daemon::rpc::TransferService xb(rcfg);

    // 生产同形装配（main.cpp 接线同构）：resolve 扫台账、入站投汇、
    // 出站 JsonRpcClient POST falcon.transferFrame（无 secret、随帧
    // 自报本端基址）
    auto make_deps = [&](const std::string& self_base,
                         falcon::daemon::rpc::PairingService* ledger,
                         falcon::daemon::rpc::TransferService* sink) {
        falcon::daemon::rpc::RpcTransferTransport::Deps deps;
        deps.self_endpoint = self_base;
        deps.resolve_endpoint = [ledger](const std::string& device_id)
            -> std::string {
            for (const auto& d : ledger->devices()) {
                if (d.id == device_id) return d.endpoint;
            }
            return {};
        };
        deps.inbound_sink = [sink](const std::vector<uint8_t>& f) {
            sink->enqueue_inbound(f);
        };
        deps.post_frame =
            [self_base](const std::string& endpoint,
                        const std::string& frame_hex,
                        const std::string&)
                -> falcon::daemon::rpc::RpcDispatchOutcome {
            std::string base = endpoint;
            if (base.rfind("http://", 0) != 0) base = "http://" + base;
            while (!base.empty() && base.back() == '/') base.pop_back();
            const std::string url =
                base.size() >= 8
                        && base.compare(base.size() - 8, 8, "/jsonrpc") == 0
                    ? base
                    : base + "/jsonrpc";
            falcon::daemon::rpc::JsonRpcClientConfig cfg;
            cfg.url = url;
            cfg.secret.clear();
            cfg.timeout_seconds = 10;
            falcon::daemon::rpc::JsonRpcClient client(cfg);
            falcon::daemon::rpc::JsonRpcError err;
            auto r = client.call("falcon.transferFrame",
                                 json::array({frame_hex, self_base}), &err);
            if (!r) {
                return falcon::daemon::rpc::RpcDispatchFailure{
                    err.code, err.message};
            }
            return *r;
        };
        return deps;
    };

    ASSERT_TRUE(sa.start());
    ASSERT_TRUE(sb.start());
    const std::string a_base = "127.0.0.1:" + std::to_string(sa.port());
    const std::string b_base = "127.0.0.1:" + std::to_string(sb.port());

    falcon::daemon::rpc::RpcTransferTransport ra(make_deps(a_base, &pa, &xa));
    falcon::daemon::rpc::RpcTransferTransport rb(make_deps(b_base, &pb, &xb));
    xa.bind_transport(&ra.transport());
    xa.set_submit_observer([&ra](const std::string& id,
                                 const std::string& device) {
        ra.observe_submit(id, device);
    });
    xb.bind_transport(&rb.transport());

    sa.set_pairing_service(&pa);
    sb.set_pairing_service(&pb);
    sa.set_transfer_service(&xa);
    sb.set_transfer_service(&xb);
    sa.set_transfer_transport(&ra);
    sb.set_transfer_transport(&rb);

    // 真配对（发起泵随帧自报 a_base → 应答侧台账学到发起侧基址）
    json started = jsonrpc_call(
        "127.0.0.1", sb.port(),
        {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.pairStart"},
         {"params", json::array()}});
    ASSERT_TRUE(started.contains("result")) << started.dump();
    const std::string code = started["result"]["code"];

    pa.set_pair_pump([&a_base](const std::string& base_url,
                               const std::string& frame_hex) {
        falcon::daemon::rpc::JsonRpcClientConfig cfg;
        cfg.url = "http://" + base_url + "/jsonrpc";
        cfg.timeout_seconds = 10;
        falcon::daemon::rpc::JsonRpcClient client(cfg);
        falcon::daemon::rpc::JsonRpcError err;
        // 随帧自报本端基址（main.cpp 生产泵同形）
        auto r = client.call("falcon.pairExchange",
                             json::array({frame_hex, a_base}), &err);
        if (!r) {
            return json{{"error",
                         json{{"code", err.code},
                              {"message", err.message}}}};
        }
        return *r;
    });
    json entered = rpc_outcome_json(pa.pair_enter(json::array({pairing_code_body(code), b_base})));
    ASSERT_TRUE(entered.contains("state")) << entered.dump();
    ASSERT_EQ(pa.devices().size(), 1u);
    EXPECT_EQ(pa.devices()[0].endpoint, b_base);
    ASSERT_EQ(pb.devices().size(), 1u);
    EXPECT_EQ(pb.devices()[0].endpoint, a_base);
    const std::string dev_b = entered["device"]["id"];

    // A 经 RPC 提交（台账 device id + 本地路径）
    json submitted = jsonrpc_call(
        "127.0.0.1", sa.port(),
        {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.transferSubmit"},
         {"params", json::array({dev_b, src.generic_string()})}});
    ASSERT_TRUE(submitted.contains("result")) << submitted.dump();
    const std::string tid = submitted["result"]["id"];
    EXPECT_EQ(submitted["result"]["direction"], "send");

    // 轮询 A 状态面到终态；接收侧同 id done + SHA-256 一致
    std::string final_status;
    for (int i = 0; i < 500; ++i) {
        falcon::daemon::rpc::TransferRecord r;
        if (xa.record_snapshot(tid, r) && r.status != "queued" &&
            r.status != "sending") {
            final_status = r.status;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_EQ(final_status, "done");

    const auto dest = recv_dir / "e2e 报告.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(xb.record_snapshot(tid, recv_row));
    EXPECT_EQ(recv_row.direction, "receive");
    EXPECT_EQ(recv_row.status, "done");
    EXPECT_EQ(recv_row.transferred, recv_row.size);

    int entries = 0;
    for (const auto& e : std::filesystem::directory_iterator(recv_dir)) {
        (void)e;
        ++entries;
    }
    EXPECT_EQ(entries, 1);  // 只有成品，无 .part

    std::filesystem::remove_all(tmp);
}

// ---- DDC-008b/008c 能力门：X-Falcon-Device 自报身份按设备授权 ----

namespace {

/// 门测试专用协议处理器（与覆盖测试 StubHandler 同形）：test:// 即刻
/// 完成，addUri 成功路径离线可复现
class GateProbeHandler final : public falcon::IProtocolHandler,
                             public falcon::test::LegacyTestHandlerMixin<GateProbeHandler> {
public:
    std::string protocol_name() const override { return "test"; }

    std::vector<std::string> supported_schemes() const override { return {"test"}; }

    bool can_handle(const std::string& url) const override {
        return url.rfind("test://", 0) == 0;
    }

    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "stub.bin";
        info.total_size = 100;
        info.supports_resume = true;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        task->update_progress(100, 100, 0);
        task->set_status(falcon::TaskStatus::Completed);
    }

    void pause(falcon::DownloadTask::Ptr task) override {
        task->set_status(falcon::TaskStatus::Paused);
    }

    void resume(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        task->set_status(falcon::TaskStatus::Downloading);
    }

    void cancel(falcon::DownloadTask::Ptr task) override {
        task->set_status(falcon::TaskStatus::Cancelled);
    }

    bool supports_resume() const override { return true; }
};

/// 门测试机架：引擎（GateProbeHandler）+ 授权表 + 服务器（能力门 →
/// store.check）已组装。grant_nas/grant_browse 决定测试设备（固定
/// device()）预授哪个家族；browse_service 可空（浏览面用例注入）
struct CapabilityGateRig {
    falcon::DownloadEngine engine;
    falcon::net::DevicePermissionStore store;
    std::unique_ptr<falcon::daemon::rpc::JsonRpcServer> server;

    CapabilityGateRig(bool grant_nas, bool grant_browse,
                      falcon::daemon::rpc::BrowseService* browse_service = nullptr) {
        engine.register_handler(std::make_unique<GateProbeHandler>());
        falcon::daemon::rpc::JsonRpcServerConfig cfg;
        cfg.listen_port = 0;
        cfg.secret = "t";  // token:t 才会被剥离（同 ListDir 测试约定）
        cfg.bind_address = "127.0.0.1";
        server = std::make_unique<falcon::daemon::rpc::JsonRpcServer>(&engine, cfg);
        server->set_capability_gate(
            [this](const std::string& peer, falcon::net::DeviceCapability cap) {
                return store.check(peer, cap);
            });
        if (browse_service) server->set_browse_service(browse_service);
        if (grant_nas) {
            store.grant(device(), falcon::net::DeviceCapability::kNasTaskManage,
                        "test-admin");
        }
        if (grant_browse) {
            store.grant(device(), falcon::net::DeviceCapability::kStorageBrowse,
                        "test-admin");
        }
    }

    bool start() { return server->start(); }
    uint16_t port() const { return server->port(); }
    std::string device() const { return device_id_from_seed("gate-dev"); }
};

} // namespace

/// 门未设 = 既有行为不变：带 X-Falcon-Device 头照常放行（头无消费方）
TEST(JsonRpcServerCapabilityGateTest, UnsetGateKeepsLegacyAcceptWithDeviceHeader) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<GateProbeHandler>());
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    json add = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/legacy"})})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", server.port(), add,
                                       device_id_from_seed("some-dev"));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_FALSE(resp["result"].get<std::string>().empty());
}

/// 门已设：缺头 / 未授设备同形 -32002，引擎零任务（拒绝先于分发触达）；
/// 未列入家族的方法（getGlobalStat）不受门约束，缺头照样可达
TEST(JsonRpcServerCapabilityGateTest, GateRefusesMissingHeaderAndForeignDevice) {
    CapabilityGateRig rig(/*grant_nas=*/true, /*grant_browse=*/false);
    ASSERT_TRUE(rig.start());

    json add = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/deny"})})}};

    json no_hdr = jsonrpc_call_as_device("127.0.0.1", rig.port(), add, "");
    ASSERT_TRUE(no_hdr.contains("error")) << no_hdr.dump();
    EXPECT_EQ(no_hdr["error"]["code"], -32002);

    json foreign = jsonrpc_call_as_device("127.0.0.1", rig.port(), add,
                                          device_id_from_seed("stranger"));
    ASSERT_TRUE(foreign.contains("error")) << foreign.dump();
    EXPECT_EQ(foreign["error"]["code"], -32002);

    EXPECT_TRUE(rig.engine.get_all_tasks().empty());

    json stat = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.daemon.stats"},
                 {"params", json::array({"token:t"})}};
    json stat_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), stat, "");
    EXPECT_TRUE(stat_resp.contains("result")) << stat_resp.dump();
}

/// 授准设备：addUri → gid → tellStatus 全链放行（任务管理面）
TEST(JsonRpcServerCapabilityGateTest, GrantedDeviceAddsAndInspects) {
    CapabilityGateRig rig(/*grant_nas=*/true, /*grant_browse=*/false);
    ASSERT_TRUE(rig.start());
    const std::string dev = rig.device();

    json add = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/ok"})})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), add, dev);
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    const std::string gid = resp["result"].get<std::string>();

    json tell = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.task.get"},
                 {"params", json::array({"token:t", gid})}};
    json tell_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), tell, dev);
    ASSERT_TRUE(tell_resp.contains("result")) << tell_resp.dump();
    EXPECT_TRUE(tell_resp["result"].is_object());
}

/// 撤权即刻生效：后续任务操作 -32002（default-deny）；拒绝路径不动
/// 任务本体——重授后同一 gid 仍可查
TEST(JsonRpcServerCapabilityGateTest, RevokeRefusesOpsAndTaskStaysIntact) {
    CapabilityGateRig rig(/*grant_nas=*/true, /*grant_browse=*/false);
    ASSERT_TRUE(rig.start());
    const std::string dev = rig.device();

    json add = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/revoke"})})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), add, dev);
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    const std::string gid = resp["result"].get<std::string>();

    rig.store.revoke(dev, falcon::net::DeviceCapability::kNasTaskManage,
                     "test-admin");

    json pause = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.task.pause"},
                  {"params", json::array({"token:t", gid})}};
    json denied = jsonrpc_call_as_device("127.0.0.1", rig.port(), pause, dev);
    ASSERT_TRUE(denied.contains("error")) << denied.dump();
    EXPECT_EQ(denied["error"]["code"], -32002);

    // 重授（新版本）：任务未被拒绝路径破坏
    rig.store.grant(dev, falcon::net::DeviceCapability::kNasTaskManage,
                    "test-admin");
    json tell = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.task.get"},
                 {"params", json::array({"token:t", gid})}};
    json tell_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), tell, dev);
    EXPECT_TRUE(tell_resp.contains("result")) << tell_resp.dump();
}

/// 家族隔离（任务面 → 浏览面）：kNasTaskManage 授权不覆盖
/// falcon.listDir/listStorages，未授家族同 -32002（缺头亦然）
TEST(JsonRpcServerCapabilityGateTest, TaskGrantDoesNotCoverBrowseFamily) {
    BrowseTempRoot root("gatenobrowse");
    falcon::daemon::rpc::BrowseService service(root.root.generic_string());
    CapabilityGateRig rig(/*grant_nas=*/true, /*grant_browse=*/false, &service);
    ASSERT_TRUE(rig.start());
    const std::string dev = rig.device();

    json list = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.listDir"},
                 {"params", json::array({"token:t", "/"})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), list, dev);
    ASSERT_TRUE(resp.contains("error")) << resp.dump();
    EXPECT_EQ(resp["error"]["code"], -32002);

    json storages = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.listStorages"},
                     {"params", json::array({"token:t"})}};
    json storages_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), storages, dev);
    ASSERT_TRUE(storages_resp.contains("error")) << storages_resp.dump();
    EXPECT_EQ(storages_resp["error"]["code"], -32002);

    json no_hdr = jsonrpc_call_as_device("127.0.0.1", rig.port(), list, "");
    ASSERT_TRUE(no_hdr.contains("error"));
    EXPECT_EQ(no_hdr["error"]["code"], -32002);
}

/// 浏览面授准（DDC-008c）：listDir 放行；任务面未授反向隔离（addUri
/// 仍拒）；越界路径落到内容围栏（-32000，非门 -32002——两层互不冒充）
TEST(JsonRpcServerCapabilityGateTest, BrowseGrantAllowsListDirAndEscapeStillContained) {
    BrowseTempRoot root("gatebrowse");
    falcon::daemon::rpc::BrowseService service(root.root.generic_string());
    CapabilityGateRig rig(/*grant_nas=*/false, /*grant_browse=*/true, &service);
    ASSERT_TRUE(rig.start());
    const std::string dev = rig.device();

    json list = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.listDir"},
                 {"params", json::array({"token:t", "/"})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), list, dev);
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["path"], "/");
    ASSERT_EQ(resp["result"]["entries"].size(), 2u);

    json add = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/browse-dev"})})}};
    json add_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), add, dev);
    ASSERT_TRUE(add_resp.contains("error")) << add_resp.dump();
    EXPECT_EQ(add_resp["error"]["code"], -32002);

    json esc = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.listDir"},
                {"params", json::array({"token:t", "/../../etc"})}};
    json esc_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), esc, dev);
    ASSERT_TRUE(esc_resp.contains("error")) << esc_resp.dump();
    EXPECT_EQ(esc_resp["error"]["code"], -32000);
}
