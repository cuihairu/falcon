#include "rpc/json_rpc_server.hpp"
#include "rpc/browse_service.hpp"  // Web 端目录浏览（todo NAS-011）
#include "rpc/search_service.hpp"  // falcon.search
#include "storage/task_storage.hpp"  // falcon.search local 域（任务历史）
#include "rpc/pairing_service.hpp"
#include "rpc/connects_permission_store.hpp"

#include <falcon/connects/pairing.hpp>
#include <falcon/connects/pairing_codec.hpp> // Web 端设备配对（todo NAS-012）
#include "rpc/json_rpc_client.hpp" // DDC-004a 发起侧生产同形泵
#include "rpc/device_connection_service.hpp"  // 设备连接状态（todo DDC-005a）
#include "rpc/transfer_service.hpp"           // 设备传送（todo DDC-005b）
#include "rpc/web_console_assets.hpp"

#include <falcon/protocols/file_hash.hpp>
#include "legacy_test_session.hpp"  // FileHasher (final hash reconciliation)
#include <falcon/connects/device_types.hpp>  // DDC-008a 授权表门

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

TEST(JsonRpcServerTest, SearchUnavailableWhenServiceNotInjected) {
    using falcon::daemon::rpc::JsonRpcServer;
    falcon::DownloadEngine engine;
    JsonRpcServer server(&engine, {});  // search.enabled=false：未注入
    auto outcome = server.dispatch_rpc(
        "falcon.search", json::array({"ubuntu iso"}));
    ASSERT_TRUE(std::holds_alternative<JsonRpcServer::DispatchFailure>(outcome));
    const auto& failure = std::get<JsonRpcServer::DispatchFailure>(outcome);
    EXPECT_EQ(failure.code, -32603);
    EXPECT_NE(failure.message.find("Search service unavailable"), std::string::npos);
}

TEST(JsonRpcServerTest, SearchValidationAndUnavailableWithBadEnginesConfig) {
    using falcon::daemon::rpc::JsonRpcServer;
    falcon::DownloadEngine engine;
    // 指向不存在的 engines.json：插件的 load_config 必然失败，
    // 全程零外网请求即可断言服务的优雅失败与参数形状校验
    falcon::daemon::rpc::SearchService search(
        (std::filesystem::temp_directory_path() / "falcon-search-no-such-engines.json")
            .generic_string());
    JsonRpcServer server(&engine, {});
    server.set_search_service(&search);

    // engines 配置不可用 → -32603（优雅失败，不崩溃不发起请求）
    {
        auto outcome = server.dispatch_rpc("falcon.search", json::array({"kw"}));
        ASSERT_TRUE(std::holds_alternative<JsonRpcServer::DispatchFailure>(outcome));
        const auto& failure = std::get<JsonRpcServer::DispatchFailure>(outcome);
        EXPECT_EQ(failure.code, -32603);
        EXPECT_NE(failure.message.find("Search unavailable"), std::string::npos);
    }

    // 参数形状错误 → -32602：空 params / 空 keyword / 非对象 options /
    // 非整数 limit / 越界 limit
    for (const auto& bad : {json::array(),
                            json::array({""}),
                            json::array({"kw", 42}),
                            json::array({"kw", json{{"limit", "abc"}}}),
                            json::array({"kw", json{{"limit", 0}}})}) {
        auto outcome = server.dispatch_rpc("falcon.search", bad);
        ASSERT_TRUE(std::holds_alternative<JsonRpcServer::DispatchFailure>(outcome))
            << bad.dump();
        EXPECT_EQ(std::get<JsonRpcServer::DispatchFailure>(outcome).code, -32602)
            << bad.dump();
    }
}

TEST(JsonRpcServerTest, SearchScopesValidation) {
    using falcon::daemon::rpc::JsonRpcServer;
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::SearchService search("/nonexistent-engines.json");
    JsonRpcServer server(&engine, {});
    server.set_search_service(&search);

    // scopes 形状/取值错误 → -32602：非数组 / 空数组 / 未知域
    for (const auto& bad : {json::array({"kw", json{{"scopes", "network"}}}),
                            json::array({"kw", json{{"scopes", json::array()}}}),
                            json::array({"kw", json{{"scopes", json::array({"ftp"})}}}),
                            json::array({"kw", json{{"scopes", json::array({42})}}})}) {
        auto outcome = server.dispatch_rpc("falcon.search", bad);
        ASSERT_TRUE(std::holds_alternative<JsonRpcServer::DispatchFailure>(outcome))
            << bad.dump();
        EXPECT_EQ(std::get<JsonRpcServer::DispatchFailure>(outcome).code, -32602)
            << bad.dump();
    }
}

#ifdef FALCON_HAS_SQLITE3
TEST(JsonRpcServerTest, SearchLocalScopeMatchesTaskHistory) {
    using falcon::daemon::rpc::JsonRpcServer;
    falcon::DownloadEngine engine;

    // 内存 TaskStorage 塞两条任务历史：一条命中关键词、一条不命中
    falcon::daemon::TaskStorageConfig scfg;
    falcon::daemon::TaskStorage storage(scfg);
    ASSERT_TRUE(storage.initialize());
    falcon::daemon::TaskRecord hit;
    hit.url = "http://example.com/ubuntu-24.04.iso";
    hit.output_path = "/downloads/ubuntu-24.04.iso";
    hit.status = falcon::TaskStatus::Completed;
    hit.total_bytes = 4096;
    hit.downloaded_bytes = 4096;
    hit.progress = 1.0;
    ASSERT_NE(storage.create_task(hit), falcon::INVALID_TASK_ID);
    falcon::daemon::TaskRecord miss;
    miss.url = "http://example.com/readme.txt";
    miss.output_path = "/downloads/readme.txt";
    miss.status = falcon::TaskStatus::Completed;
    ASSERT_NE(storage.create_task(miss), falcon::INVALID_TASK_ID);

    falcon::daemon::rpc::SearchService search("/nonexistent-engines.json",
                                              &storage, nullptr);
    JsonRpcServer server(&engine, {});
    server.set_search_service(&search);

    auto outcome = server.dispatch_rpc(
        "falcon.search",
        json::array({"ubuntu", json{{"scopes", json::array({"local"})}}}));
    ASSERT_TRUE(std::holds_alternative<json>(outcome)) << outcome.index();
    const auto& arr = std::get<json>(outcome);
    ASSERT_EQ(arr.size(), 1u) << arr.dump();
    EXPECT_EQ(arr.at(0).at("scope"), "local");
    EXPECT_NE(arr.at(0).at("title").get<std::string>().find("ubuntu"),
              std::string::npos);
    EXPECT_EQ(arr.at(0).at("status"), "Completed");

    // 不命中关键词 → 空集
    auto none = server.dispatch_rpc(
        "falcon.search",
        json::array({"no-such-keyword-xyz", json{{"scopes", json::array({"local"})}}}));
    ASSERT_TRUE(std::holds_alternative<json>(none));
    EXPECT_TRUE(std::get<json>(none).empty());
}

#else
TEST(JsonRpcServerTest, LocalSearchWithoutDatabaseReturnsEmpty) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::SearchService search("/nonexistent-engines.json", nullptr, nullptr);
    falcon::daemon::rpc::JsonRpcServer server(&engine, {});
    server.set_search_service(&search);
    auto result = server.dispatch_rpc("falcon.search",
        json::array({"test", json{{"scopes", json::array({"local"})}}}));
    ASSERT_TRUE(std::holds_alternative<json>(result));
    EXPECT_EQ(std::get<json>(result), json::array());
}
#endif

TEST(JsonRpcServerTest, SearchCloudScopeEmptyWithoutBrowseService) {
    using falcon::daemon::rpc::JsonRpcServer;
    falcon::DownloadEngine engine;
    // 不注入 BrowseService：cloud 域优雅返回空集（不炸整单、零请求）
    falcon::daemon::rpc::SearchService search("/nonexistent-engines.json",
                                              nullptr, nullptr);
    JsonRpcServer server(&engine, {});
    server.set_search_service(&search);
    auto outcome = server.dispatch_rpc(
        "falcon.search",
        json::array({"kw", json{{"scopes", json::array({"cloud"})}}}));
    ASSERT_TRUE(std::holds_alternative<json>(outcome));
    EXPECT_TRUE(std::get<json>(outcome).empty());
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

#include "json_rpc_pairing_tests.inc"
#include "json_rpc_transfer_tests.inc"
#include "json_rpc_authorization_tests.inc"
