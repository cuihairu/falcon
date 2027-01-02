
// WebSocketRpcClient × 真实 JsonRpcServer 回环测试。
// 覆盖：WS 握手与 RPC 往返、token 认证、服务器通知接收（事件流驱动桌面端
// 的核心路径）、断线后自动重连、服务器停机时挂起请求失败返回、并发调用
// 的 id 匹配、客户端掩码帧编码。

#include "rpc/json_rpc_server.hpp"
#include "rpc/progress_notification_codec.hpp"
#include "rpc/websocket_rpc_client.hpp"
#include "rpc/websocket_frame.hpp"

#include <falcon/detail/injection.hpp>
#include <falcon/download_engine.hpp>
#include "legacy_test_session.hpp"
#include <falcon/download_task.hpp>

#include <csignal>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cctype>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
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
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
#else
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "websocket_rpc_client_test_common.hpp"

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
using falcon::daemon::rpc::JsonRpcClientConfig;
using falcon::daemon::rpc::JsonRpcError;
using falcon::daemon::rpc::JsonRpcServer;
using falcon::daemon::rpc::JsonRpcServerConfig;
using falcon::daemon::rpc::WebSocketRpcClient;
using falcon::daemon::rpc::WS_OP_BINARY;
using falcon::daemon::rpc::WS_OP_CLOSE;
using falcon::daemon::rpc::WS_OP_PING;
using falcon::daemon::rpc::WS_OP_PONG;
using falcon::daemon::rpc::WS_OP_TEXT;
using falcon::daemon::rpc::WsFrameParser;

// 任务开始后立即完成：产生 onDownloadStart → onDownloadComplete 通知链
class AutoCompleteHandler final : public falcon::IProtocolHandler,
                             public falcon::test::LegacyTestHandlerMixin<AutoCompleteHandler> {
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
        info.filename = "ws-client.bin";
        info.total_size = 100;
        info.supports_resume = false;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        task->set_status(falcon::TaskStatus::Downloading);
        task->update_progress(25, 100, 32);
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

    bool supports_resume() const override { return false; }
};

} // namespace

class WsRpcClientTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine_.register_handler(std::make_unique<AutoCompleteHandler>());

        cfg_.listen_port = 0;
        cfg_.secret = "ws-client-secret";
        cfg_.allow_origin_all = false;
        cfg_.bind_address = "127.0.0.1";

        start_server();
    }

    void TearDown() override {
        for (const auto& task : engine_.get_all_tasks()) {
            if (task && !task->is_finished()) task->cancel();
        }
        for (int i = 0; i < 2500; ++i) {
            bool all_done = true;
            for (const auto& task : engine_.get_all_tasks()) {
                if (task && !task->is_finished()) {
                    all_done = false;
                    break;
                }
            }
            if (all_done) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (server_) server_->stop();
    }

    void start_server() {
        server_ = std::make_unique<JsonRpcServer>(&engine_, cfg_, /*storage=*/nullptr);
        ASSERT_TRUE(server_->start());
        ASSERT_NE(server_->port(), 0);
    }

    JsonRpcClientConfig client_config() const {
        JsonRpcClientConfig cfg;
        cfg.url = "ws://127.0.0.1:" + std::to_string(server_->port()) + "/jsonrpc";
        cfg.secret = cfg_.secret;
        cfg.timeout_seconds = 5;
        return cfg;
    }

    /// 添加一个任务并等 daemon 侧进入完成（保证通知链走完）
    void add_task(const std::string& name) {
        falcon::DownloadOptions options;
        options.output_directory = ::testing::TempDir();
        auto task = engine_.add_task("test://" + name, options);
        ASSERT_TRUE(task);
        (void)engine_.start_task(task->id());
    }

    falcon::DownloadEngine engine_;
    JsonRpcServerConfig cfg_;
    std::unique_ptr<JsonRpcServer> server_;
};

namespace {


TEST_F(WsRpcClientTest, ConnectAndCallRoundtrip) {
    WebSocketRpcClient client(client_config());
    EXPECT_FALSE(client.is_connected());
    ASSERT_TRUE(client.connect());
    EXPECT_TRUE(client.is_connected());
    // 幂等 connect
    EXPECT_TRUE(client.connect());

    JsonRpcError err;
    auto result = client.call("falcon.task.active", json::array(), &err);
    ASSERT_TRUE(result) << err.message;
    EXPECT_TRUE(result->is_array());
    EXPECT_FALSE(err.is_error());

    client.disconnect();
    EXPECT_FALSE(client.is_connected());
}

TEST_F(WsRpcClientTest, ConvenienceMethodsMatchHttpClient) {
    WebSocketRpcClient client(client_config());
    ASSERT_TRUE(client.connect());

    JsonRpcError err;
    nlohmann::json options = nlohmann::json::object();
    options["dir"] = ::testing::TempDir();
    auto gid = client.add_uri({"test://ws-convenience"}, options, &err);
    ASSERT_TRUE(gid) << err.message;
    EXPECT_FALSE(gid->empty());

    auto stat = client.get_global_stat(&err);
    ASSERT_TRUE(stat) << err.message;
    EXPECT_TRUE(stat->contains("downloadSpeed"));
}

TEST_F(WsRpcClientTest, CallWithSecretAuth) {
    WebSocketRpcClient client(client_config());
    ASSERT_TRUE(client.connect());

    // 无 secret 的客户端 → 认证失败 -32001
    JsonRpcClientConfig anon_cfg = client_config();
    anon_cfg.secret.clear();
    WebSocketRpcClient anon(anon_cfg);
    ASSERT_TRUE(anon.connect());
    JsonRpcError err;
    auto refused = anon.call("falcon.task.active", json::array(), &err);
    ASSERT_FALSE(refused);
    EXPECT_EQ(err.code, -32001);
}

TEST_F(WsRpcClientTest, ReceivesNotifications) {
    WebSocketRpcClient client(client_config());

    std::mutex m;
    std::condition_variable cv;
    std::vector<std::pair<std::string, std::string>> notifications;
    client.set_notification_handler([&](const std::string& method,
                                        const std::string& params_json) {
        std::lock_guard<std::mutex> lock(m);
        notifications.emplace_back(method, params_json);
        cv.notify_all();
    });

    ASSERT_TRUE(client.connect());

    // 经同一连接 addUri → daemon 引擎事件 → WS 通知回流
    JsonRpcError err;
    nlohmann::json options = nlohmann::json::object();
    options["dir"] = ::testing::TempDir();
    auto gid = client.add_uri({"test://ws-notify"}, options, &err);
    ASSERT_TRUE(gid) << err.message;

    bool got = false;
    {
        std::unique_lock<std::mutex> lock(m);
        got = cv.wait_for(lock, std::chrono::seconds(5),
                          [&]() { return !notifications.empty(); });
    }
    ASSERT_TRUE(got) << "no notification received";

    {
        std::lock_guard<std::mutex> lock(m);
        bool saw_state_notification = false;
        for (const auto& [method, params_json] : notifications) {
            if (method == "falcon.task.started" || method == "falcon.task.completed") {
                saw_state_notification = true;
                auto params = json::parse(params_json);
                ASSERT_TRUE(params.is_array());
                ASSERT_FALSE(params.empty());
                EXPECT_EQ(params[0]["gid"], *gid);
            }
        }
        EXPECT_TRUE(saw_state_notification);
    }

    client.disconnect();
}

TEST(ProgressNotificationCodecTest, PreservesLegacyWireShapeAndLargeCounters) {
    using namespace falcon::daemon::rpc;
    TaskProgressNotification notification;
    notification.task_id = "0000000000000042";
    notification.state = "active";
    notification.progress = 0.25;
    notification.total_bytes = UINT64_C(18446744073709551615);
    notification.completed_bytes = UINT64_C(9007199254740993);
    notification.download_bytes_per_second = UINT64_C(4294967296);

    const auto params = encode_progress_notification_params(notification);
    ASSERT_EQ(params.size(), 1u);
    EXPECT_EQ(params[0]["gid"], notification.task_id);
    EXPECT_EQ(params[0]["progress"], 0.25);
    EXPECT_EQ(params[0]["totalLength"], "18446744073709551615");
    EXPECT_EQ(params[0]["completedLength"], "9007199254740993");
    EXPECT_EQ(params[0]["downloadSpeed"], "4294967296");

    auto decoded = decode_progress_notification_params(params);
    ASSERT_TRUE(std::holds_alternative<TaskProgressNotification>(decoded));
    const auto& roundtrip = std::get<TaskProgressNotification>(decoded);
    EXPECT_EQ(roundtrip.task_id, notification.task_id);
    EXPECT_EQ(roundtrip.state, notification.state);
    EXPECT_EQ(roundtrip.total_bytes, notification.total_bytes);
    EXPECT_EQ(roundtrip.completed_bytes, notification.completed_bytes);
    EXPECT_EQ(roundtrip.download_bytes_per_second,
              notification.download_bytes_per_second);
}

TEST(ProgressNotificationCodecTest, AcceptsOptionalStatusAndUnknownFields) {
    using namespace falcon::daemon::rpc;
    const auto decoded = decode_progress_notification_params(
        json::array({{{"gid", "task"}, {"progress", 0.0},
                      {"totalLength", "0"}, {"completedLength", "0"},
                      {"downloadSpeed", "0"}, {"futureField", true}}}));
    ASSERT_TRUE(std::holds_alternative<TaskProgressNotification>(decoded));
    EXPECT_FALSE(std::get<TaskProgressNotification>(decoded).state.has_value());
}

TEST(ProgressNotificationCodecTest, AcceptsNumericCountersAndRejectsInvalidShapes) {
    using namespace falcon::daemon::rpc;
    using falcon::daemon::rpc::RpcFailure;

    const auto numeric = decode_progress_notification_params(
        json::array({{{"gid", "task"}, {"progress", 0.75},
                      {"totalLength", 100u}, {"completedLength", 50},
                      {"downloadSpeed", 25u}, {"status", "active"}}}));
    ASSERT_TRUE(std::holds_alternative<TaskProgressNotification>(numeric));
    const auto& n = std::get<TaskProgressNotification>(numeric);
    EXPECT_EQ(n.total_bytes, 100u);
    EXPECT_EQ(n.completed_bytes, 50u);
    EXPECT_EQ(n.download_bytes_per_second, 25u);
    ASSERT_TRUE(n.state.has_value());
    EXPECT_EQ(*n.state, "active");

    for (const auto& params : std::vector<json>{
             json::object(), json::array(), json::array({1}),
             json::array({{{"progress", 0.5}}})}) {
        const auto decoded = decode_progress_notification_params(params);
        ASSERT_TRUE(std::holds_alternative<RpcFailure>(decoded));
        EXPECT_EQ(std::get<RpcFailure>(decoded).code, -32603);
    }
    auto bad_progress = json::array({{{"gid", "task"},
                                     {"totalLength", "0"},
                                     {"completedLength", "0"},
                                     {"downloadSpeed", "0"}}});
    const auto progress_failure = decode_progress_notification_params(bad_progress);
    ASSERT_TRUE(std::holds_alternative<RpcFailure>(progress_failure));
    EXPECT_NE(std::get<RpcFailure>(progress_failure).message.find("progress must be a number"),
              std::string::npos);

    auto bad_status = json::array({{{"gid", "task"}, {"progress", 0.5},
                                    {"totalLength", "0"}, {"completedLength", "0"},
                                    {"downloadSpeed", "0"}, {"status", 42}}});
    const auto status_failure = decode_progress_notification_params(bad_status);
    ASSERT_TRUE(std::holds_alternative<RpcFailure>(status_failure));
    EXPECT_NE(std::get<RpcFailure>(status_failure).message.find("status must be a string"),
              std::string::npos);
}

TEST(ProgressNotificationCodecTest, RejectsMalformedCountersAndProgress) {
    using namespace falcon::daemon::rpc;
    const auto valid = json::array({{{"gid", "task"}, {"progress", 0.5},
                                     {"totalLength", "10"},
                                     {"completedLength", "5"},
                                     {"downloadSpeed", "1"}}});
    for (const auto& [field, value] : std::vector<std::pair<std::string, json>>{
             {"progress", 1.1}, {"totalLength", "18446744073709551616"},
             {"completedLength", -1}, {"downloadSpeed", "1.2"}}) {
        auto malformed = valid;
        malformed[0][field] = value;
        const auto decoded = decode_progress_notification_params(malformed);
        EXPECT_TRUE(std::holds_alternative<RpcFailure>(decoded)) << field;
    }
}

TEST_F(WsRpcClientTest, DeliversTypedProgressAndIgnoresUnknownNotificationsForCalls) {
    using falcon::daemon::rpc::TaskProgressNotification;
    WebSocketRpcClient client(client_config());
    std::mutex m;
    std::condition_variable cv;
    std::optional<TaskProgressNotification> progress;
    bool saw_unknown = false;
    client.set_notification_handler([&](const std::string& method,
                                        const std::string&) {
        if (method == "falcon.future") {
            std::lock_guard<std::mutex> lock(m);
            saw_unknown = true;
            cv.notify_all();
        }
    });
    client.set_progress_notification_handler([&](const TaskProgressNotification& value) {
        std::lock_guard<std::mutex> lock(m);
        progress = value;
        cv.notify_all();
    });
    ASSERT_TRUE(client.connect());

    JsonRpcError err;
    const auto gid = client.add_uri({"test://typed-progress"}, json::object(), &err);
    ASSERT_TRUE(gid) << err.message;
    {
        std::unique_lock<std::mutex> lock(m);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(5),
                                [&] { return progress.has_value(); }));
        EXPECT_EQ(progress->task_id, *gid);
        EXPECT_DOUBLE_EQ(progress->progress, 0.25);
        EXPECT_EQ(progress->total_bytes, 100u);
        EXPECT_EQ(progress->completed_bytes, 25u);
        EXPECT_EQ(progress->download_bytes_per_second, 32u);
    }

    for (int i = 0; i < 100 && server_->websocket_client_count() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    server_->broadcast_notification("falcon.future", "[]");
    {
        std::unique_lock<std::mutex> lock(m);
        ASSERT_TRUE(cv.wait_for(lock, std::chrono::seconds(2), [&] { return saw_unknown; }));
    }
    const auto stat = client.get_global_stat(&err);
    ASSERT_TRUE(stat) << err.message;
    EXPECT_TRUE(stat->contains("downloadSpeed"));
}

TEST_F(WsRpcClientTest, ReconnectAfterDisconnect) {
    WebSocketRpcClient client(client_config());
    ASSERT_TRUE(client.connect());

    client.disconnect();
    EXPECT_FALSE(client.is_connected());

    // call 自动重连（桌面端断线自愈路径）
    JsonRpcError err;
    auto result = client.call("falcon.daemon.stats", json::array(), &err);
    ASSERT_TRUE(result) << err.message;
    EXPECT_TRUE(client.is_connected());
}

TEST_F(WsRpcClientTest, CallFailsAfterServerStop) {
    WebSocketRpcClient client(client_config());
    ASSERT_TRUE(client.connect());

    JsonRpcError err;
    auto ok = client.call("falcon.daemon.stats", json::array(), &err);
    ASSERT_TRUE(ok) << err.message;

    server_->stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // 服务器关闭订阅连接 → 读线程断开 → call 重连失败（端口已无监听）
    auto failed = client.call("falcon.daemon.stats", json::array(), &err);
    ASSERT_FALSE(failed);
    EXPECT_EQ(err.code, -32000);
}

TEST_F(WsRpcClientTest, ConcurrentCallsMatchTheirIds) {
    WebSocketRpcClient client(client_config());
    ASSERT_TRUE(client.connect());

    std::atomic<int> succeeded{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&client, &succeeded, t]() {
            for (int i = 0; i < 10; ++i) {
                JsonRpcError err;
                const char* method =
                    (t % 2 == 0) ? "falcon.task.active" : "falcon.daemon.stats";
                auto r = client.call(method, json::array(), &err);
                if (r && !err.is_error()) succeeded.fetch_add(1);
            }
        });
    }
    for (auto& worker : workers) worker.join();
    EXPECT_EQ(succeeded.load(), 40);
}


// ---- 便捷方法全簇：14 个转发方法的 method/params 形状与响应解包 ----

TEST_F(WsRpcClientTest, ConvenienceMethodsFullSuite) {
    RawWsServer raw;
    raw.on_request = [](const json& req) {
        const std::string method = req.value("method", "");
        json resp = {{"jsonrpc", "2.0"}, {"id", req.value("id", json())}};
        if (method == "falcon.task.get") {
            resp["result"] = json{{"gid", "gid-1"}, {"status", "active"}};
        } else if (method == "falcon.task.active" || method == "falcon.task.waiting" ||
                   method == "falcon.task.stopped") {
            resp["result"] = json::array();
        } else if (method == "falcon.daemon.stats") {
            resp["result"] = json{{"downloadSpeed", "0"}, {"numActive", "0"}};
        } else if (method == "falcon.daemon.configure" ||
                   method == "falcon.history.clear" ||
                   method == "falcon.history.remove" ||
                   method == "falcon.daemon.shutdown") {
            resp["result"] = "OK";
        } else {
            resp["result"] = "gid-1";  // addUri/pause/unpause/remove/changePriority
        }
        return resp.dump();
    };

    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());
    EXPECT_EQ(raw.request_line(), "GET /jsonrpc HTTP/1.1");

    JsonRpcError err;
    EXPECT_EQ(client.add_uri({"u1", "u2"}, json{{"dir", "/tmp"}}, &err).value_or(""),
              "gid-1");
    EXPECT_EQ(client.pause("g1", &err).value_or(""), "gid-1");
    EXPECT_EQ(client.unpause("g1", &err).value_or(""), "gid-1");
    EXPECT_EQ(client.remove("g1", &err).value_or(""), "gid-1");
    EXPECT_EQ(client.change_priority("g1", 2, &err).value_or(""), "gid-1");
    auto st = client.tell_status("g1", &err);
    ASSERT_TRUE(st) << err.message;
    EXPECT_EQ((*st)["gid"], "gid-1");
    EXPECT_TRUE(client.tell_active(&err)->empty());
    EXPECT_TRUE(client.tell_waiting(&err)->empty());
    EXPECT_TRUE(client.tell_stopped(&err)->empty());
    auto stat = client.get_global_stat(&err);
    ASSERT_TRUE(stat) << err.message;
    EXPECT_EQ((*stat)["downloadSpeed"], "0");
    EXPECT_TRUE(
        client.change_global_option(json{{"max-overall-download-limit", "0"}}, &err));
    EXPECT_TRUE(client.purge_download_result(&err));
    EXPECT_TRUE(client.remove_download_result("g9", &err));
    EXPECT_TRUE(client.shutdown(&err));
    EXPECT_FALSE(err.is_error());

    // 服务器侧请求形状断言：每个便捷方法的 params 归一（无 secret 时无 token）
    std::map<std::string, json> by_method;
    for (const auto& m : raw.messages()) {
        if (m.opcode != WS_OP_TEXT) continue;
        const json req = json::parse(m.payload);
        by_method[req["method"]] = req["params"];
    }
    ASSERT_EQ(by_method.size(), 14u);
    EXPECT_EQ(by_method["falcon.task.create"],
              json::array({json::array({"u1", "u2"}), json{{"dir", "/tmp"}}}));
    EXPECT_EQ(by_method["falcon.task.pause"], json::array({"g1"}));
    EXPECT_EQ(by_method["falcon.task.resume"], json::array({"g1"}));
    EXPECT_EQ(by_method["falcon.task.cancel"], json::array({"g1"}));
    EXPECT_EQ(by_method["falcon.task.setPriority"], json::array({"g1", 2}));
    EXPECT_EQ(by_method["falcon.task.get"], json::array({"g1"}));
    EXPECT_EQ(by_method["falcon.task.active"], json::array());
    EXPECT_EQ(by_method["falcon.task.waiting"], json::array({0, 10000}));
    EXPECT_EQ(by_method["falcon.task.stopped"], json::array({0, 10000}));
    EXPECT_EQ(by_method["falcon.daemon.stats"], json::array());
    EXPECT_EQ(by_method["falcon.daemon.configure"],
              json::array({json{{"max-overall-download-limit", "0"}}}));
    EXPECT_EQ(by_method["falcon.history.clear"], json::array());
    EXPECT_EQ(by_method["falcon.history.remove"], json::array({"g9"}));
    EXPECT_EQ(by_method["falcon.daemon.shutdown"], json::array());
}

// add_uri 的 result 非字符串 → -32600（as_gid 防御分支）
TEST(WsRpcClientEdge, AddUriRejectsNonStringGid) {
    RawWsServer raw;
    raw.on_request = [](const json& req) {
        return json{{"jsonrpc", "2.0"},
                    {"id", req["id"]},
                    {"result", 42}}
            .dump();
    };
    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());

    JsonRpcError err;
    auto gid = client.add_uri({"test://x"}, json::object(), &err);
    EXPECT_FALSE(gid);
    EXPECT_EQ(err.code, -32600);
    EXPECT_NE(err.message.find("gid"), std::string::npos);
}

// expect_ok 的两类失败：result 非字符串 / 字符串但非 "OK"
TEST(WsRpcClientEdge, ExpectOkRejectsBadResults) {
    RawWsServer raw;
    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());

    raw.on_request = [](const json& req) {
        return json{{"jsonrpc", "2.0"}, {"id", req["id"]}, {"result", 1}}.dump();
    };
    JsonRpcError err;
    EXPECT_FALSE(client.purge_download_result(&err));
    EXPECT_EQ(err.code, -32600);
    EXPECT_NE(err.message.find("OK"), std::string::npos);

    raw.on_request = [](const json& req) {
        return json{{"jsonrpc", "2.0"}, {"id", req["id"]}, {"result", "NG"}}.dump();
    };
    err = JsonRpcError{};
    EXPECT_FALSE(client.change_global_option(json{{"k", "v"}}, &err));
    EXPECT_EQ(err.code, -32600);
}

// 非数组 params 归一为空数组（服务器回显 params 证明形状）
TEST(WsRpcClientEdge, CallNormalizesNonArrayParams) {
    RawWsServer raw;
    raw.on_request = [](const json& req) {
        return json{{"jsonrpc", "2.0"},
                    {"id", req["id"]},
                    {"result", req["params"]}}
            .dump();
    };
    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());

    JsonRpcError err;
    auto result = client.call("system.echo", json{{"k", "v"}}, &err);
    ASSERT_TRUE(result) << err.message;
    EXPECT_EQ(*result, json::array());
    EXPECT_FALSE(err.is_error());

    for (const auto& m : raw.messages()) {
        if (m.opcode == WS_OP_TEXT) {
            EXPECT_EQ(json::parse(m.payload)["params"], json::array());
        }
    }
}

// 响应既无 result 也无 error → -32600
TEST(WsRpcClientEdge, CallReportsMissingResultAndError) {
    RawWsServer raw;
    raw.on_request = [](const json& req) {
        return json{{"jsonrpc", "2.0"}, {"id", req["id"]}}.dump();
    };
    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());

    JsonRpcError err;
    auto result = client.call("falcon.task.active", json::array(), &err);
    EXPECT_FALSE(result);
    EXPECT_EQ(err.code, -32600);
    EXPECT_NE(err.message.find("neither result nor error"), std::string::npos);
}

// 通知/进度回调抛异常不得把读线程带崩，后续 RPC 仍可正常使用。
TEST(WsRpcClientEdge, ThrowingNotificationHandlersDoNotKillReaderThread) {
    RawWsServer raw;
    raw.on_connected = [](RawWsServer& server, int fd) {
        server.send_server_frame(
            fd, WS_OP_TEXT,
            json{{"jsonrpc", "2.0"},
                 {"method", "falcon.onProgress"},
                 {"params", json::array({json{{"gid", "42"},
                                              {"progress", 0.5},
                                              {"totalLength", "100"},
                                              {"completedLength", "50"},
                                              {"downloadSpeed", "0"}}})}}
                .dump());
    };
    raw.on_request = [](const json& req) {
        return json{{"jsonrpc", "2.0"}, {"id", req["id"]},
                    {"result", json::object()}}
            .dump();
    };
    WebSocketRpcClient client(raw_client_config(raw.url()));
    std::atomic<int> calls{0};
    client.set_notification_handler([&](const std::string&, const std::string&) {
        ++calls;
        throw std::runtime_error("notification handler failed");
    });
    client.set_progress_notification_handler(
        [&](const falcon::daemon::rpc::TaskProgressNotification&) {
            ++calls;
            throw std::runtime_error("progress handler failed");
        });
    ASSERT_TRUE(client.connect());

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (calls.load() < 2 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_GE(calls.load(), 2);
    JsonRpcError err;
    auto result = client.call("falcon.task.active", json::array(), &err);
    EXPECT_TRUE(result) << err.message;
}

// 服务器收到请求但永不应答 → 超时 -32000（等待槽移除，迟到响应将被丢弃）
TEST(WsRpcClientEdge, CallTimesOutWithoutResponse) {
    RawWsServer raw;  // 未设 on_request：不应答
    WebSocketRpcClient client(raw_client_config(raw.url(), /*timeout=*/1));
    ASSERT_TRUE(client.connect());

    const auto t0 = std::chrono::steady_clock::now();
    JsonRpcError err;
    auto result = client.call("falcon.task.active", json::array(), &err);
    const auto elapsed = std::chrono::steady_clock::now() - t0;
    EXPECT_FALSE(result);
    EXPECT_EQ(err.code, -32000);
    EXPECT_EQ(err.message, "WebSocket request timed out");
    EXPECT_GE(elapsed, std::chrono::milliseconds(900));
}

// 请求在途时连接断开 → 挂起调用被 -32000 "connection closed" 唤醒
TEST(WsRpcClientEdge, CallFailsWhenConnectionDropsMidRequest) {
    RawWsServer raw;  // 不应答，收妥请求后由测试主动断连
    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());

    JsonRpcError err;
    std::optional<nlohmann::json> result;
    std::thread caller([&]() {
        result = client.call("falcon.daemon.stats", json::array(), &err);
    });
    ASSERT_TRUE(raw.wait_for_request(std::chrono::seconds(5)));
    raw.close_all();
    caller.join();

    EXPECT_FALSE(result);
    EXPECT_EQ(err.code, -32000);
    EXPECT_EQ(err.message, "connection closed");
}

// 服务器 ping → 客户端回 pong（心跳保活路径）
TEST(WsRpcClientEdge, ServerPingGetsPong) {
    RawWsServer raw;
    raw.on_connected = [](RawWsServer& s, int fd) {
        s.send_server_frame(fd, WS_OP_PING, "hb");
    };
    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());

    ASSERT_TRUE(raw.wait_for_msg(WS_OP_PONG, std::chrono::seconds(5)));
    bool saw_pong = false;
    for (const auto& m : raw.messages()) {
        if (m.opcode == WS_OP_PONG) {
            saw_pong = true;
            EXPECT_EQ(m.payload, "hb");
        }
    }
    EXPECT_TRUE(saw_pong);
}

// 服务器 close → 客户端回应 close 帧并结束会话
TEST(WsRpcClientEdge, ServerCloseEndsSession) {
    RawWsServer raw;
    raw.on_connected = [](RawWsServer& s, int fd) {
        s.send_server_frame(fd, WS_OP_CLOSE, "");
    };
    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());

    // 客户端回应 close 帧
    EXPECT_TRUE(raw.wait_for_msg(WS_OP_CLOSE, std::chrono::seconds(5)));
    // 会话收尾：connected_ 复位
    EXPECT_TRUE(raw_wait_until([&]() { return !client.is_connected(); },
                               std::chrono::seconds(5)));
}

// 客户端忽略 pong / binary 帧（非 text 非控制应答），会话保持可用
TEST(WsRpcClientEdge, ClientIgnoresPongAndBinaryFrames) {
    RawWsServer raw;
    raw.on_connected = [](RawWsServer& s, int fd) {
        s.send_server_frame(fd, WS_OP_BINARY, "blob");
        s.send_server_frame(fd, WS_OP_PONG, "stale");
    };
    raw.on_request = [](const json& req) {
        return json{{"jsonrpc", "2.0"},
                    {"id", req["id"]},
                    {"result", json::array()}}
            .dump();
    };
    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());

    JsonRpcError err;
    auto result = client.call("falcon.task.active", json::array(), &err);
    ASSERT_TRUE(result) << err.message;  // 忽略帧后连接仍可用
    EXPECT_FALSE(err.is_error());

    // 客户端不应答 pong、不转发 binary（给读线程留出处理窗口再断言）
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    for (const auto& m : raw.messages()) {
        EXPECT_NE(m.opcode, WS_OP_PONG);
        EXPECT_NE(m.opcode, WS_OP_BINARY);
    }
}

// ---- 握手容错簇 ----

// 响应头半截断连（无 \r\n\r\n 终结）→ 握手失败，不悬挂
TEST(WsRpcClientEdge, HandshakeFailsOnTruncatedHeader) {
    RawWsServer raw(RawWsServer::Handshake::TruncatedHeader);
    WebSocketRpcClient client(raw_client_config(raw.url(), /*timeout=*/2));
    EXPECT_FALSE(client.connect());
    EXPECT_FALSE(client.is_connected());
}

// 状态行非 101 → 握手失败
TEST(WsRpcClientEdge, HandshakeFailsOnNon101Status) {
    RawWsServer raw(RawWsServer::Handshake::Not101);
    WebSocketRpcClient client(raw_client_config(raw.url(), /*timeout=*/2));
    EXPECT_FALSE(client.connect());
    EXPECT_FALSE(client.is_connected());
}

// Sec-WebSocket-Accept 回显错误 → 握手失败（防跨协议握手混淆）
TEST(WsRpcClientEdge, HandshakeFailsOnBadAcceptKey) {
    RawWsServer raw(RawWsServer::Handshake::BadAccept);
    WebSocketRpcClient client(raw_client_config(raw.url(), /*timeout=*/2));
    EXPECT_FALSE(client.connect());
    EXPECT_FALSE(client.is_connected());
}

// 主机名不可解析（保留域 .invalid）→ connect 干净失败
TEST(WsRpcClientEdge, ConnectFailsOnUnresolvableHost) {
    WebSocketRpcClient client(
        raw_client_config("ws://nonexistent-falcon-test.invalid:12345/jsonrpc", 2));
    EXPECT_FALSE(client.connect());
    EXPECT_FALSE(client.is_connected());
}

// ---- URL 解析与运行期重定向 ----

// set_url 重定向端点：旧服务器下线后 call 仍成功 ⇒ 一定连到了新端点
TEST_F(WsRpcClientTest, SetUrlRedirectsToNewServer) {
    WebSocketRpcClient client(client_config());
    ASSERT_TRUE(client.connect());
    JsonRpcError err;
    ASSERT_TRUE(client.call("falcon.daemon.stats", json::array(), &err)) << err.message;

    JsonRpcServerConfig cfg2 = cfg_;
    cfg2.listen_port = 0;
    auto server2 = std::make_unique<JsonRpcServer>(&engine_, cfg2, /*storage=*/nullptr);
    ASSERT_TRUE(server2->start());
    ASSERT_NE(server2->port(), 0);
    ASSERT_NE(server2->port(), server_->port());

    client.set_url("ws://127.0.0.1:" + std::to_string(server2->port()) + "/jsonrpc");
    EXPECT_FALSE(client.is_connected());  // set_url 断开旧连接

    server_->stop();  // 旧端点下线：若仍指向旧端点 call 必然失败
    auto r = client.call("falcon.daemon.stats", json::array(), &err);
    ASSERT_TRUE(r) << err.message;
    EXPECT_TRUE(client.is_connected());

    client.disconnect();
    server2->stop();
}

// IPv6 字面量解析（[::1]:port）+ set_url 换回后恢复

// Cover the protocol-independent convenience wrappers on WebSocketRpcClient:
// create_task command shaping, transport/business error classification, and
// query_task_state decoding including numeric counter variants.
TEST(WsRpcClientEdge, CreateTaskAndQueryTaskStateCoverAllBranches) {
    using falcon::daemon::rpc::CreateTaskCommand;
    using falcon::daemon::rpc::CreateTaskResult;
    using falcon::daemon::rpc::RpcFailure;
    using falcon::daemon::rpc::TaskState;
    using falcon::daemon::rpc::WebSocketRpcClient;

    RawWsServer raw;
    std::function<json(const json&)> responder = [](const json& req) {
        return json{{"jsonrpc", "2.0"}, {"id", req["id"]}, {"result", "1a2b"}}.dump();
    };
    raw.on_request = [&responder](const json& req) { return responder(req); };

    WebSocketRpcClient client(raw_client_config(raw.url()));
    ASSERT_TRUE(client.connect());

    CreateTaskCommand empty;
    const auto empty_result = client.create_task(empty);
    ASSERT_TRUE(std::holds_alternative<RpcFailure>(empty_result));
    const auto& empty_failure = std::get<RpcFailure>(empty_result);
    EXPECT_EQ(empty_failure.kind, RpcFailure::Kind::Protocol);
    EXPECT_EQ(empty_failure.code, -32602);

    CreateTaskCommand full;
    full.sources = {"https://example.invalid/a.bin", "https://example.invalid/b.bin"};
    full.output_directory = "/tmp/falcon-out";
    full.output_filename = "a.bin";
    full.max_connections_per_source = 8;
    const auto created = client.create_task(full);
    ASSERT_TRUE(std::holds_alternative<CreateTaskResult>(created));
    EXPECT_EQ(std::get<CreateTaskResult>(created).task_id, "1a2b");

    json create_params;
    for (const auto& m : raw.messages()) {
        if (m.opcode != WS_OP_TEXT) continue;
        const json req = json::parse(m.payload);
        if (req.value("method", "") == "falcon.task.create") create_params = req["params"];
    }
    EXPECT_EQ(create_params,
              json::array({json(full.sources),
                           json{{"dir", full.output_directory},
                                {"out", full.output_filename},
                                {"max-connection-per-server", "8"}}}));

    // Non-gid result is a business error; transport error (-32000) maps to Transport.
    responder = [](const json& req) {
        return json{{"jsonrpc", "2.0"}, {"id", req["id"]}, {"result", 123}}.dump();
    };
    const auto bad_gid = client.create_task(full);
    ASSERT_TRUE(std::holds_alternative<RpcFailure>(bad_gid));
    EXPECT_EQ(std::get<RpcFailure>(bad_gid).kind, RpcFailure::Kind::Business);
    EXPECT_EQ(std::get<RpcFailure>(bad_gid).code, -32600);

    responder = [](const json& req) {
        return json{{"jsonrpc", "2.0"},
                    {"id", req["id"]},
                    {"error", json{{"code", -32000}, {"message", "offline"}}}}
            .dump();
    };
    const auto transport_failure = client.create_task(full);
    ASSERT_TRUE(std::holds_alternative<RpcFailure>(transport_failure));
    EXPECT_EQ(std::get<RpcFailure>(transport_failure).kind, RpcFailure::Kind::Transport);

    const auto transport_state = client.query_task_state("1a2b");
    ASSERT_TRUE(std::holds_alternative<RpcFailure>(transport_state));
    EXPECT_EQ(std::get<RpcFailure>(transport_state).kind, RpcFailure::Kind::Transport);

    responder = [](const json& req) {
        return json{{"jsonrpc", "2.0"},
                    {"id", req["id"]},
                    {"error", json{{"code", -32601}, {"message", "bad method"}}}}
            .dump();
    };
    const auto business_state = client.query_task_state("1a2b");
    ASSERT_TRUE(std::holds_alternative<RpcFailure>(business_state));
    EXPECT_EQ(std::get<RpcFailure>(business_state).kind, RpcFailure::Kind::Business);

    responder = [](const json& req) {
        return json{{"jsonrpc", "2.0"},
                    {"id", req["id"]},
                    {"result", json{{"gid", "1a2b"}, {"status", "unknown-state"}}}}
            .dump();
    };
    const auto decode_failure = client.query_task_state("1a2b");
    ASSERT_TRUE(std::holds_alternative<RpcFailure>(decode_failure));
    EXPECT_EQ(std::get<RpcFailure>(decode_failure).kind, RpcFailure::Kind::Decode);
    EXPECT_EQ(std::get<RpcFailure>(decode_failure).code, -32603);

    // Unsigned / integer / string counters and optional numSeeders.
    responder = [](const json& req) {
        return json{{"jsonrpc", "2.0"},
                    {"id", req["id"]},
                    {"result", json{{"gid", "1a2b"},
                                    {"status", "active"},
                                    {"totalLength", 1024u},
                                    {"completedLength", 512},
                                    {"downloadSpeed", "128"},
                                    {"numSeeders", "3"}}}}
            .dump();
    };
    const auto state = client.query_task_state("1a2b");
    ASSERT_TRUE(std::holds_alternative<TaskState>(state));
    const auto& decoded = std::get<TaskState>(state);
    EXPECT_EQ(decoded.task_id, "1a2b");
    EXPECT_EQ(decoded.state, "active");
    EXPECT_EQ(decoded.total_bytes, 1024u);
    EXPECT_EQ(decoded.completed_bytes, 512u);
    EXPECT_EQ(decoded.download_bytes_per_second, 128u);
    ASSERT_TRUE(decoded.peer_count.has_value());
    EXPECT_EQ(*decoded.peer_count, 3u);

    // A null result is decoded as an invalid TaskState payload.
    responder = [](const json& req) {
        return json{{"jsonrpc", "2.0"}, {"id", req["id"]}, {"result", nullptr}}.dump();
    };
    const auto null_state = client.query_task_state("1a2b");
    ASSERT_TRUE(std::holds_alternative<RpcFailure>(null_state));
    EXPECT_EQ(std::get<RpcFailure>(null_state).code, -32603);

    client.disconnect();
}

} // namespace
