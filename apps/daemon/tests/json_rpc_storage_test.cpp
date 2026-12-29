// JSON-RPC × TaskStorage 集成测试。
//
// 覆盖持久化层与 RPC 查询/删除的联动：
// - 重启后只存在于数据库中的终态历史对 tellStatus/tellStopped/getGlobalStat 可见
// - 引擎内存态优先，storage 仅作回落
// - removeDownloadResult / purgeDownloadResult 同时清理引擎与数据库
// - pauseAll 的暂停状态同步落库
// - forceShutdown 触发停机回调

#include "rpc/json_rpc_server.hpp"
#include <falcon/task_files/trash_store.hpp>
#include "storage/task_storage.hpp"
#include "storage/task_credential_store.hpp"

#include <csignal>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <falcon/download_engine.hpp>
#include "legacy_test_session.hpp"
#include <falcon/download_task.hpp>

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
#include <algorithm>
#include <future>
#include <iostream>
#include <sqlite3.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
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

static std::optional<std::string> exchange_loopback(uint16_t port, const std::string& payload) {
    ensure_winsock_started();
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    ScopedFd fd(::socket(AF_INET, SOCK_STREAM, 0));
    if (fd.fd < 0) return std::nullopt;

#ifdef _WIN32
    DWORD timeout_ms = 5000;
    ::setsockopt(fd.fd, SOL_SOCKET, SO_RCVTIMEO,
                 reinterpret_cast<const char*>(&timeout_ms), sizeof(timeout_ms));
#else
    timeval tv{};
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    ::setsockopt(fd.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

    for (int attempt = 0; attempt < 100; ++attempt) {
        if (::connect(fd.fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) break;
        if (attempt == 99) return std::nullopt;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    std::size_t sent = 0;
    while (sent < payload.size()) {
        const auto chunk_len = static_cast<
#ifdef _WIN32
            int
#else
            std::size_t
#endif
            >(payload.size() - sent);
        const recv_send_size_t n = ::send(fd.fd, payload.data() + sent, chunk_len, 0);
        if (n <= 0) return std::nullopt;
        sent += static_cast<std::size_t>(n);
    }

    std::string buf;
    char tmp[4096];
    while (true) {
        const recv_send_size_t n = ::recv(fd.fd, tmp, sizeof(tmp), 0);
        if (n == 0) break;
        if (n < 0) return std::nullopt;
        buf.append(tmp, tmp + n);
        if (buf.size() > 4 * 1024 * 1024) return std::nullopt;
    }
    return buf;
}

static std::string make_http_post(const std::string& body) {
    std::string http;
    http += "POST /jsonrpc HTTP/1.1\r\n";
    http += "Host: 127.0.0.1\r\n";
    http += "Content-Type: application/json\r\n";
    http += "Connection: close\r\n";
    http += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    http += body;
    return http;
}

static std::string gid_of(falcon::TaskId id) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(id));
    return std::string(buf);
}

// download() 会阻塞到 release/取消或任务进入 Paused/终态，让测试可以
// 确定性地构造"正在下载"的任务；pause/resume/cancel 同步改状态。
class BlockingHandler final : public falcon::IProtocolHandler,
                             public falcon::test::LegacyTestHandlerMixin<BlockingHandler> {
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
        info.filename = "blocking.bin";
        info.total_size = 1000;
        info.supports_resume = true;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        running_.fetch_add(1);
        while (!task->is_finished() && task->status() != falcon::TaskStatus::Paused) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        running_.fetch_sub(1);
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

    void wait_until_idle() {
        while (running_.load() > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

private:
    std::atomic<int> running_{0};
};

class JsonRpcStorageTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine_.register_handler(std::make_unique<BlockingHandler>());

        falcon::daemon::TaskStorageConfig storage_cfg;  // :memory:
        storage_ = std::make_unique<falcon::daemon::TaskStorage>(storage_cfg);
        ASSERT_TRUE(storage_->initialize());

        cfg_.listen_port = 0;
        cfg_.secret.clear();
        cfg_.allow_origin_all = false;
        cfg_.bind_address = "127.0.0.1";

        server_ = std::make_unique<falcon::daemon::rpc::JsonRpcServer>(
            &engine_, cfg_, storage_.get());
        ASSERT_TRUE(server_->start());
        ASSERT_NE(server_->port(), 0);
    }

    void TearDown() override {
        // 解除所有阻塞中的 download()（cancel 同步置终态），再收掉服务器
        ReleaseBlockingTasks();
        if (server_) server_->stop();
    }

    void ReleaseBlockingTasks() {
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
    }

    json call(const std::string& method, json params) {
        json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", std::move(params)}};
        auto full = exchange_loopback(server_->port(), make_http_post(req.dump()));
        EXPECT_TRUE(full.has_value());
        if (!full.has_value()) return json();
        const std::string sep = "\r\n\r\n";
        auto pos = full->find(sep);
        EXPECT_NE(pos, std::string::npos);
        if (pos == std::string::npos) return json();
        return json::parse(full->substr(pos + sep.size()));
    }

    // 等待任务进入活动态（避免 addUri 返回后任务尚未被工作线程启动的竞态）
    void wait_until_active(falcon::TaskId id) {
        auto task = engine_.get_task(id);
        ASSERT_TRUE(task);
        for (int i = 0; i < 2500 && !task->is_active(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ASSERT_TRUE(task->is_active());
    }

    // 向 storage 直接插入一条记录（绕过 RPC，模拟重启前遗留的数据）
    void seed_record(falcon::TaskId id, falcon::TaskStatus status,
                     const std::string& url, falcon::Bytes downloaded) {
        falcon::daemon::TaskRecord record;
        record.id = id;
        record.url = url;
        record.output_path = "/downloads/seed_" + std::to_string(static_cast<long long>(id)) + ".bin";
        record.status = status;
        record.progress = 1.0;
        record.total_bytes = 1000;
        record.downloaded_bytes = downloaded;
        record.created_at = std::chrono::system_clock::now();
        record.updated_at = std::chrono::system_clock::now();
        ASSERT_EQ(storage_->create_task(record), id);
    }

    falcon::DownloadEngine engine_;
    std::unique_ptr<falcon::daemon::TaskStorage> storage_;
    falcon::daemon::rpc::JsonRpcServerConfig cfg_;
    std::unique_ptr<falcon::daemon::rpc::JsonRpcServer> server_;
};

// ---------------------------------------------------------------------------
// 查询回落：重启后仅存于数据库的历史任务
// ---------------------------------------------------------------------------

TEST_F(JsonRpcStorageTest, TellStatusFallsBackToStorageRecord) {
    seed_record(42, falcon::TaskStatus::Completed, "test://seed-42", 1000);

    json resp = call("falcon.task.get", json::array({gid_of(42)}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["status"], "complete");
    EXPECT_EQ(resp["result"]["completedLength"], "1000");
    EXPECT_EQ(resp["result"]["files"][0]["path"], "/downloads/seed_42.bin");
    // UI-DL-002：旧记录无 completed_at → 不写 completedAt，UI 显示空值
    EXPECT_FALSE(resp["result"].contains("completedAt"));
}

// 带 completed_at 的记录（重启前已完成）：tellStatus 回读 epoch 秒字符串
TEST_F(JsonRpcStorageTest, TellStatusReturnsCompletedAtFromRecord) {
    falcon::daemon::TaskRecord record;
    record.id = 43;
    record.url = "test://seed-43";
    record.output_path = "/downloads/seed_43.bin";
    record.status = falcon::TaskStatus::Completed;
    record.progress = 1.0;
    record.total_bytes = 1000;
    record.downloaded_bytes = 1000;
    record.created_at = std::chrono::system_clock::now();
    record.updated_at = std::chrono::system_clock::now();
    const auto completed =
        std::chrono::system_clock::time_point(std::chrono::seconds(1764730000));
    record.completed_at = completed;
    ASSERT_EQ(storage_->create_task(record), falcon::TaskId{43});

    json resp = call("falcon.task.get", json::array({gid_of(43)}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    ASSERT_TRUE(resp["result"].contains("completedAt")) << resp.dump();
    EXPECT_EQ(resp["result"]["completedAt"].get<std::string>(), "1764730000");
}

TEST_F(JsonRpcStorageTest, TellStatusPrefersEngineState) {
    // 引擎任务与历史记录互不干扰：查询引擎任务返回引擎侧数据
    seed_record(42, falcon::TaskStatus::Completed, "test://seed-42", 1000);

    json add = call("falcon.task.create",
                    json::array({json::array({"test://live"}),
                                 json{{"dir", ::testing::TempDir()}, {"out", "engine.bin"}}}));
    ASSERT_TRUE(add.contains("result")) << add.dump();

    json resp = call("falcon.task.get", json::array({add["result"].get<std::string>()}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_NE(resp["result"]["files"][0]["path"].get<std::string>().find("engine.bin"),
              std::string::npos);
}

TEST_F(JsonRpcStorageTest, AddUriPersistenceConflictRollsBackEngineTask) {
    seed_record(1, falcon::TaskStatus::Completed, "test://existing-id", 17);

    const auto response = call(
        "falcon.task.create",
        json::array({json::array({"test://persistence-conflict"}),
                     json{{"dir", ::testing::TempDir()}, {"out", "conflict.bin"}}}));

    ASSERT_TRUE(response.contains("error")) << response.dump();
    EXPECT_EQ(response["error"]["code"], -32000);
    EXPECT_FALSE(engine_.get_task(1));
    ASSERT_TRUE(storage_->task_exists(1));
    EXPECT_EQ(storage_->get_task(1)->url, "test://existing-id");
}

TEST_F(JsonRpcStorageTest, TellStatusUnknownGidIsError) {
    json resp = call("falcon.task.get", json::array({"00000000000fffffff"}));
    ASSERT_TRUE(resp.contains("error")) << resp.dump();
    EXPECT_EQ(resp["error"]["code"], 2);
}

TEST_F(JsonRpcStorageTest, TellStoppedIncludesStorageHistory) {
    seed_record(42, falcon::TaskStatus::Completed, "test://seed-42", 1000);
    seed_record(43, falcon::TaskStatus::Failed, "test://seed-43", 400);

    json resp = call("falcon.task.stopped", json::array({0, 10}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    ASSERT_EQ(resp["result"].size(), 2u);

    bool saw_complete = false, saw_error = false;
    for (const auto& entry : resp["result"]) {
        if (entry["status"] == "complete") saw_complete = true;
        if (entry["status"] == "error") saw_error = true;
    }
    EXPECT_TRUE(saw_complete);
    EXPECT_TRUE(saw_error);
}

TEST_F(JsonRpcStorageTest, GetGlobalStatCountsStorageHistory) {
    seed_record(42, falcon::TaskStatus::Completed, "test://seed-42", 1000);

    json resp = call("falcon.daemon.stats", json::array());
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["numStopped"].get<std::string>(), "1");
    EXPECT_EQ(resp["result"]["numActive"].get<std::string>(), "0");
}

TEST_F(JsonRpcStorageTest, TellWaitingDeduplicatesEngineAndStorage) {
    // 引擎中的暂停任务与 storage 中同 id 的记录只应出现一次
    json add = call("falcon.task.create",
                    json::array({json::array({"test://wait-me"}),
                                 json{{"dir", ::testing::TempDir()}}}));
    ASSERT_TRUE(add.contains("result")) << add.dump();

    json pause = call("falcon.task.pause", json::array({add["result"].get<std::string>()}));
    ASSERT_TRUE(pause.contains("result")) << pause.dump();

    json resp = call("falcon.task.waiting", json::array({0, 10}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"].size(), 1u);
    EXPECT_EQ(resp["result"][0]["status"], "paused");
}

// ---------------------------------------------------------------------------
// 元数据查询：引擎任务与 storage 记录两条路径
// ---------------------------------------------------------------------------

TEST_F(JsonRpcStorageTest, GetOptionEchoesTaskOptions) {
    // addUri 阶段会真实创建输出目录，用平台临时目录保证各环境可写
    const std::string dir =
        (std::filesystem::temp_directory_path() / "falcon_rpc_getopt").string();
    json add = call("falcon.task.create",
                    json::array({json::array({"test://opts"}),
                                 json{{"dir", dir}, {"out", "named.bin"},
                                      {"max-download-limit", "4096"}}}));
    ASSERT_TRUE(add.contains("result")) << add.dump();

    json resp = call("falcon.task.options", json::array({add["result"].get<std::string>()}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["dir"], dir);
    EXPECT_EQ(resp["result"]["out"], "named.bin");
    EXPECT_EQ(resp["result"]["max-download-limit"], "4096");
}

TEST_F(JsonRpcStorageTest, GetFilesFromStorageRecord) {
    seed_record(42, falcon::TaskStatus::Completed, "test://seed-42", 1000);

    json resp = call("falcon.task.files", json::array({gid_of(42)}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    ASSERT_EQ(resp["result"].size(), 1u);
    EXPECT_EQ(resp["result"][0]["path"], "/downloads/seed_42.bin");
    EXPECT_EQ(resp["result"][0]["selected"], "true");
    EXPECT_EQ(resp["result"][0]["uris"][0]["uri"], "test://seed-42");
}

TEST_F(JsonRpcStorageTest, GetUrisReturnsTaskUrl) {
    seed_record(42, falcon::TaskStatus::Completed, "test://seed-42", 1000);

    json resp = call("falcon.task.sources", json::array({gid_of(42)}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    ASSERT_EQ(resp["result"].size(), 1u);
    EXPECT_EQ(resp["result"][0]["uri"], "test://seed-42");
}

// ---------------------------------------------------------------------------
// 删除联动：引擎与数据库一起清理
// ---------------------------------------------------------------------------

TEST_F(JsonRpcStorageTest, RemoveDownloadResultDeletesRecord) {
    seed_record(42, falcon::TaskStatus::Completed, "test://seed-42", 1000);

    json resp = call("falcon.history.remove", json::array({gid_of(42)}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"], "OK");
    EXPECT_FALSE(storage_->task_exists(42));

    json gone = call("falcon.task.get", json::array({gid_of(42)}));
    EXPECT_TRUE(gone.contains("error"));
}

TEST_F(JsonRpcStorageTest, RemoveDownloadResultUnknownGidIsError) {
    json resp = call("falcon.history.remove", json::array({"00000000000ffffffe"}));
    ASSERT_TRUE(resp.contains("error")) << resp.dump();
    EXPECT_EQ(resp["error"]["code"], 2);
}

TEST_F(JsonRpcStorageTest, PurgeDownloadResultClearsEngineAndStorage) {
    seed_record(42, falcon::TaskStatus::Completed, "test://seed-42", 1000);

    // 制造一个引擎侧任务（阻塞中的非终态任务不会被 purge 波及）
    json add = call("falcon.task.create",
                    json::array({json::array({"test://keep-active"}),
                                 json{{"dir", ::testing::TempDir()}}}));
    ASSERT_TRUE(add.contains("result")) << add.dump();

    json resp = call("falcon.history.clear", json::array());
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"], "OK");

    // 终态历史全部清除
    json stopped = call("falcon.task.stopped", json::array({0, 10}));
    ASSERT_TRUE(stopped.contains("result")) << stopped.dump();
    EXPECT_EQ(stopped["result"].size(), 0u);
    EXPECT_EQ(storage_->count_tasks_by_status(falcon::TaskStatus::Completed) +
                  storage_->count_tasks_by_status(falcon::TaskStatus::Failed) +
                  storage_->count_tasks_by_status(falcon::TaskStatus::Cancelled), 0);
}

// ---------------------------------------------------------------------------
// 批量控制与会话
// ---------------------------------------------------------------------------

TEST_F(JsonRpcStorageTest, PauseAllPersistsPausedStatus) {
    json add = call("falcon.task.create",
                    json::array({json::array({"test://pause-me"}),
                                 json{{"dir", ::testing::TempDir()}}}));
    ASSERT_TRUE(add.contains("result")) << add.dump();
    const auto tid = static_cast<falcon::TaskId>(
        std::stoull(add["result"].get<std::string>(), nullptr, 16));

    // 等 addUri 的任务真正进入活动态，保证 pauseAll 的"受影响任务"收集到它
    wait_until_active(tid);

    json resp = call("falcon.task.pauseAll", json::array());
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"], "OK");

    auto record = storage_->get_task(tid);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->status, falcon::TaskStatus::Paused);
}

TEST_F(JsonRpcStorageTest, PauseAndCancel) {
    json add = call("falcon.task.create",
                    json::array({json::array({"test://force"}),
                                 json{{"dir", ::testing::TempDir()}}}));
    ASSERT_TRUE(add.contains("result")) << add.dump();
    const std::string gid = add["result"].get<std::string>();

    json fp = call("falcon.task.pause", json::array({gid}));
    ASSERT_TRUE(fp.contains("result")) << fp.dump();
    EXPECT_EQ(fp["result"], gid);

    json fr = call("falcon.task.cancel", json::array({gid}));
    ASSERT_TRUE(fr.contains("result")) << fr.dump();
    EXPECT_EQ(fr["result"], gid);
}

TEST_F(JsonRpcStorageTest, ForceShutdownTriggersHandler) {
    std::atomic<bool> shutdown_requested{false};
    server_->set_shutdown_handler([&shutdown_requested] { shutdown_requested.store(true); });

    json resp = call("falcon.daemon.shutdown", json::array());
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"], "OK");
    EXPECT_TRUE(shutdown_requested.load());
}

TEST_F(JsonRpcStorageTest, SessionInfo) {
    json info = call("falcon.daemon.session", json::array());
    ASSERT_TRUE(info.contains("result")) << info.dump();
    EXPECT_FALSE(info["result"]["sessionId"].get<std::string>().empty());

}

// ---------------------------------------------------------------------------
// 全局选项
// ---------------------------------------------------------------------------

TEST_F(JsonRpcStorageTest, GlobalOptionRoundTrip) {
    json change = call("falcon.daemon.configure",
                       json::array({json{{"max-overall-download-limit", "12345"},
                                          {"max-concurrent-downloads", "3"}}}));
    ASSERT_TRUE(change.contains("result")) << change.dump();
    EXPECT_EQ(change["result"], "OK");

    json after = call("falcon.daemon.options", json::array());
    ASSERT_TRUE(after.contains("result")) << after.dump();
    EXPECT_EQ(after["result"]["max-overall-download-limit"], "12345");
    EXPECT_EQ(after["result"]["max-concurrent-downloads"], "3");

    EXPECT_EQ(engine_.get_global_speed_limit(), falcon::BytesPerSecond{12345});
    EXPECT_EQ(engine_.get_max_concurrent_tasks(), std::size_t{3});

    // "none" 表示取消限制
    json none = call("falcon.daemon.configure",
                     json::array({json{{"max-overall-download-limit", "none"}}}));
    ASSERT_TRUE(none.contains("result")) << none.dump();
    EXPECT_EQ(engine_.get_global_speed_limit(), falcon::BytesPerSecond{0});

    // 未知键报错
    json unknown = call("falcon.daemon.configure",
                        json::array({json{{"unsupported-key", "1"}}}));
    EXPECT_TRUE(unknown.contains("error")) << unknown.dump();
}

TEST_F(JsonRpcStorageTest, UnpauseAllSyncsPausedTasksToStorage) {
    json add = call("falcon.task.create", json::array({json::array({"test://unpause.bin"})}));
    ASSERT_TRUE(add.contains("result")) << add.dump();
    const std::string gid = add["result"].get<std::string>();
    const auto id = static_cast<falcon::TaskId>(std::stoull(gid, nullptr, 16));
    wait_until_active(id);

    // pause：storage 状态同步为 Paused
    json paused = call("falcon.task.pause", json::array({gid}));
    ASSERT_TRUE(paused.contains("result")) << paused.dump();
    auto record = storage_->get_task(id);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->status, falcon::TaskStatus::Paused);

    // unpauseAll：收集 Paused 任务 → 恢复 → 按引擎当前状态落库
    json unpaused = call("falcon.task.resumeAll", json::array());
    ASSERT_TRUE(unpaused.contains("result")) << unpaused.dump();

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        record = storage_->get_task(id);
        ASSERT_TRUE(record.has_value());
        if (record->status != falcon::TaskStatus::Paused) break;
        ASSERT_LT(std::chrono::steady_clock::now(), deadline)
            << "storage status stuck at Paused after unpauseAll";
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

TEST_F(JsonRpcStorageTest, UnpauseSyncsResumedTaskToStorage) {
    json add = call("falcon.task.create", json::array({json::array({"test://unpause-one.bin"})}));
    ASSERT_TRUE(add.contains("result")) << add.dump();
    const std::string gid = add["result"].get<std::string>();
    const auto id = static_cast<falcon::TaskId>(std::stoull(gid, nullptr, 16));
    wait_until_active(id);

    ASSERT_TRUE(call("falcon.task.pause", json::array({gid})).contains("result"));
    auto record = storage_->get_task(id);
    ASSERT_TRUE(record.has_value());
    EXPECT_EQ(record->status, falcon::TaskStatus::Paused);

    // 单任务 unpause：resume 成功后按引擎当前状态落库（区别于 unpauseAll
    // 的批量收集路径）
    json resumed = call("falcon.task.resume", json::array({gid}));
    ASSERT_TRUE(resumed.contains("result")) << resumed.dump();

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        record = storage_->get_task(id);
        ASSERT_TRUE(record.has_value());
        if (record->status != falcon::TaskStatus::Paused) break;
        ASSERT_LT(std::chrono::steady_clock::now(), deadline)
            << "storage status stuck at Paused after unpause";
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

TEST_F(JsonRpcStorageTest, TellWaitingIncludesStorageOnlyRecords) {
    // 引擎侧 Paused 任务 + storage 侧引擎没有的遗留记录，tellWaiting 取并集
    auto task = engine_.add_task("test://engine-waiting.bin");
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(task->pause());
    seed_record(3001, falcon::TaskStatus::Pending, "test://storage-only.bin", 100);

    json waiting = call("falcon.task.waiting", json::array({0, 10}));
    ASSERT_TRUE(waiting.contains("result")) << waiting.dump();
    bool found_engine = false, found_storage = false;
    for (const auto& item : waiting["result"]) {
        if (item["gid"] == gid_of(task->id())) found_engine = true;
        if (item["gid"] == gid_of(3001)) found_storage = true;
    }
    EXPECT_TRUE(found_engine) << waiting.dump();
    EXPECT_TRUE(found_storage) << waiting.dump();
}

} // namespace
#include <filesystem>
#include <fstream>

// falcon.renameTask：重启后只有 storage 记录（无引擎任务）——记录路径
// 分支同样改名成功并回写记录（todo UI-DL-006 重启保持语义）。
TEST_F(JsonRpcStorageTest, RenameTaskOnStorageOnlyRecordUpdatesRecord) {
    const std::string dir = ::testing::TempDir();
    const std::string src = dir + "falcon-rename-store-src.bin";
    {
        std::ofstream out(src, std::ios::binary);
        ASSERT_TRUE(out.is_open());
        out << "rec";
    }

    falcon::daemon::TaskRecord record;
    record.id = 44;
    record.url = "test://seed-44";
    record.output_path = src;
    record.status = falcon::TaskStatus::Completed;
    record.progress = 1.0;
    record.total_bytes = 1000;
    record.downloaded_bytes = 1000;
    record.created_at = std::chrono::system_clock::now();
    record.updated_at = std::chrono::system_clock::now();
    record.completed_at =
        std::chrono::system_clock::time_point(std::chrono::seconds(1764730000));
    ASSERT_EQ(storage_->create_task(record), falcon::TaskId{44});

    auto renamed =
        call("falcon.renameTask", json::array({gid_of(44), "falcon-rename-store-dst.bin"}));
    ASSERT_TRUE(renamed.contains("result")) << renamed.dump();

    const std::string dst = dir + "falcon-rename-store-dst.bin";
    EXPECT_FALSE(std::filesystem::exists(src));
    ASSERT_TRUE(std::filesystem::exists(dst));

    // 记录路径已回写：tellStatus 走 storage 记录分支
    json resp = call("falcon.task.get", json::array({gid_of(44)}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["files"][0]["path"], dst);
    // 改路径不动完成时刻（UI-DL-002 的值保持）
    EXPECT_EQ(resp["result"]["completedAt"].get<std::string>(), "1764730000");

    // storage 直读一致
    auto stored = storage_->get_task(falcon::TaskId{44});
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->output_path, dst);

    (void)std::filesystem::remove(dst);
}

// falcon.moveTask：重启后 storage-only 记录分支——磁盘移动到新目录
// （目标目录自动创建）+ 记录回写 + tellStatus 路径更新 + completedAt 保持。
TEST_F(JsonRpcStorageTest, MoveTaskOnStorageOnlyRecordUpdatesRecord) {
    const std::string dir = ::testing::TempDir();
    const std::string src = dir + "falcon-move-store-src.bin";
    {
        std::ofstream out(src, std::ios::binary);
        ASSERT_TRUE(out.is_open());
        out << "rec";
    }

    falcon::daemon::TaskRecord record;
    record.id = 45;
    record.url = "test://seed-45";
    record.output_path = src;
    record.status = falcon::TaskStatus::Completed;
    record.progress = 1.0;
    record.total_bytes = 1000;
    record.downloaded_bytes = 1000;
    record.created_at = std::chrono::system_clock::now();
    record.updated_at = std::chrono::system_clock::now();
    record.completed_at =
        std::chrono::system_clock::time_point(std::chrono::seconds(1764730000));
    ASSERT_EQ(storage_->create_task(record), falcon::TaskId{45});

    const std::string target_dir = dir + "falcon-move-store-target";
    auto moved = call("falcon.moveTask", json::array({gid_of(45), target_dir}));
    ASSERT_TRUE(moved.contains("result")) << moved.dump();

    const std::string dst =
        (std::filesystem::path(target_dir) /
         "falcon-move-store-src.bin").string();
    EXPECT_FALSE(std::filesystem::exists(src));
    ASSERT_TRUE(std::filesystem::exists(dst));

    // 记录路径已回写：tellStatus 走 storage 记录分支
    json resp = call("falcon.task.get", json::array({gid_of(45)}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["files"][0]["path"], dst);
    // 移路径不动完成时刻（UI-DL-002 的值保持）
    EXPECT_EQ(resp["result"]["completedAt"].get<std::string>(), "1764730000");

    // storage 直读一致
    auto stored = storage_->get_task(falcon::TaskId{45});
    ASSERT_TRUE(stored.has_value());
    EXPECT_EQ(stored->output_path, dst);

    (void)std::filesystem::remove_all(target_dir);
}

TEST_F(JsonRpcStorageTest, PurgeTaskOnStorageOnlyRecordRetainsRecordOnFileError) {
    const auto output = std::filesystem::path(::testing::TempDir()) /
                        "falcon-rpc-purge-test-output";
    ASSERT_TRUE(std::filesystem::create_directory(output));

    falcon::daemon::TaskRecord record;
    record.id = 45;
    record.url = "test://seed-45";
    record.output_path = output.string();
    record.status = falcon::TaskStatus::Completed;
    ASSERT_EQ(storage_->create_task(record), falcon::TaskId{45});

    const auto rejected = call("falcon.purgeTask", json::array({gid_of(45)}));
    EXPECT_TRUE(rejected.contains("error")) << rejected.dump();
    EXPECT_TRUE(storage_->task_exists(falcon::TaskId{45}));
    ASSERT_TRUE(std::filesystem::remove(output));
    {
        std::ofstream file(output);
        ASSERT_TRUE(file.is_open());
        file << "completed file";
    }

    const auto purged = call("falcon.purgeTask", json::array({gid_of(45)}));
    ASSERT_TRUE(purged.contains("result")) << purged.dump();
    EXPECT_FALSE(std::filesystem::exists(output));
    EXPECT_FALSE(storage_->task_exists(falcon::TaskId{45}));
}

// falcon.trashTask storage-only 分支（重启后引擎无此任务，只剩记录）：
// 条目元数据来自记录、记录删除、成品文件移入暂存区；到期清理经独立
// store 实例重载 trash.json 后由 purge_expired 收走条目与暂存文件
//（daemon 启动 / trashTask 时触发，保留期常量在 main）。
TEST_F(JsonRpcStorageTest, TrashTaskOnStorageOnlyRecordAndExpirySweep) {
    const std::string dir = ::testing::TempDir();
    const std::string src = dir + "falcon-trash-store-src.bin";
    {
        std::ofstream out(src, std::ios::binary);
        ASSERT_TRUE(out.is_open());
        out << "rec";
    }

    falcon::daemon::TaskRecord record;
    record.id = 45;
    record.url = "test://seed-45";
    record.output_path = src;
    record.status = falcon::TaskStatus::Completed;
    record.progress = 1.0;
    record.total_bytes = 1000;
    record.downloaded_bytes = 1000;
    record.created_at = std::chrono::system_clock::now();
    record.updated_at = std::chrono::system_clock::now();
    record.completed_at =
        std::chrono::system_clock::time_point(std::chrono::seconds(1764730000));
    ASSERT_EQ(storage_->create_task(record), falcon::TaskId{45});

    const std::string tdir = dir + "falcon-trash-store";
    falcon::TrashStore store(tdir);
    server_->set_trash_store(&store);

    auto trashed = call("falcon.trashTask", json::array({gid_of(45)}));
    ASSERT_TRUE(trashed.contains("result")) << trashed.dump();
    EXPECT_EQ(trashed["result"].get<std::string>(), gid_of(45));

    // 记录已删：tellStatus 的 storage 回落不再命中
    auto status = call("falcon.task.get", json::array({gid_of(45)}));
    ASSERT_TRUE(status.contains("error")) << status.dump();
    EXPECT_FALSE(storage_->task_exists(falcon::TaskId{45}));

    // 条目来自记录，成品文件已移入暂存区
    auto listed = call("falcon.trashList", json::array());
    ASSERT_TRUE(listed.contains("result")) << listed.dump();
    ASSERT_EQ(listed["result"].size(), 1u);
    EXPECT_EQ(listed["result"][0]["status"], "completed");
    EXPECT_EQ(listed["result"][0]["outputPath"], src);
    EXPECT_EQ(listed["result"][0]["fileInTrash"], true);
    EXPECT_EQ(listed["result"][0]["totalBytes"], 1000);
    const std::string trash_path =
        listed["result"][0]["trashFilePath"].get<std::string>();
    EXPECT_FALSE(std::filesystem::exists(src));
    ASSERT_TRUE(std::filesystem::exists(trash_path));

    // 到期清理：独立实例重载持久化清单（模拟下次 daemon 启动），
    // 回拨保留期边界 → 条目与暂存文件一并收走
    const auto now_epoch = std::chrono::duration_cast<std::chrono::seconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();
    falcon::TrashStore reloaded(tdir);
    EXPECT_EQ(reloaded.size(), 1u);
    EXPECT_EQ(reloaded.purge_expired(30, now_epoch), 0);      // 未到期
    EXPECT_EQ(reloaded.size(), 1u);
    EXPECT_EQ(reloaded.purge_expired(30, now_epoch + 31 * 24 * 3600), 1);
    EXPECT_EQ(reloaded.size(), 0u);
    EXPECT_FALSE(std::filesystem::exists(trash_path));

    (void)std::filesystem::remove_all(tdir);
}

// falcon.trashTask 活动任务分支：BlockingHandler 卡在 download()，
// trashTask 先取消（DownloadTask::cancel 同步调 handler cancel 再置
// Cancelled）后移除；条目状态 cancelled、半成品不移动、记录删除。
TEST_F(JsonRpcStorageTest, TrashTaskCancelsActiveTask) {
    const std::string tdir = ::testing::TempDir() + "falcon-trash-active";
    falcon::TrashStore store(tdir);
    server_->set_trash_store(&store);

    json add = call("falcon.task.create",
                    json::array({json::array({"test://trash-active"}),
                                 json{{"dir", ::testing::TempDir()}}}));
    ASSERT_TRUE(add.contains("result")) << add.dump();
    const auto tid = static_cast<falcon::TaskId>(
        std::stoull(add["result"].get<std::string>(), nullptr, 16));
    wait_until_active(tid);

    auto trashed = call("falcon.trashTask",
                        json::array({add["result"].get<std::string>()}));
    ASSERT_TRUE(trashed.contains("result")) << trashed.dump();

    // 任务出引擎、记录删除
    auto gone = call("falcon.task.get",
                     json::array({add["result"].get<std::string>()}));
    ASSERT_TRUE(gone.contains("error")) << gone.dump();
    EXPECT_FALSE(storage_->task_exists(tid));

    // 条目状态 cancelled（取消/失败半成品只记录不移动）
    auto listed = call("falcon.trashList", json::array());
    ASSERT_TRUE(listed.contains("result")) << listed.dump();
    ASSERT_EQ(listed["result"].size(), 1u);
    EXPECT_EQ(listed["result"][0]["status"], "cancelled");
    EXPECT_EQ(listed["result"][0]["fileInTrash"], false);
    EXPECT_EQ(listed["result"][0]["url"], "test://trash-active");

    (void)std::filesystem::remove_all(tdir);
}

TEST_F(JsonRpcStorageTest, TrashStoreFailureKeepsTaskAndStorageRecord) {
    // A regular file at the store path prevents the manifest from being
    // persisted; add must fail before cancelling or deleting the task.
    const auto blocker = std::filesystem::temp_directory_path() /
        ("falcon-trash-store-blocker-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    {
        std::ofstream out(blocker);
        ASSERT_TRUE(out.good());
    }
    falcon::TrashStore store((blocker / "nested").string());
    server_->set_trash_store(&store);
    const auto added = call(
        "falcon.task.create",
        json::array({json::array({"test://trash-store-unavailable"}),
                     json{{"dir", ::testing::TempDir()}}}));
    ASSERT_TRUE(added.contains("result")) << added.dump();
    const auto id = static_cast<falcon::TaskId>(
        std::stoull(added["result"].get<std::string>(), nullptr, 16));

    const auto trashed = call("falcon.trashTask", json::array({added["result"]}));
    ASSERT_TRUE(trashed.contains("error")) << trashed.dump();
    EXPECT_EQ(trashed["error"]["code"], -32000);
    ASSERT_TRUE(engine_.get_task(id));
    EXPECT_EQ(engine_.get_task(id)->status(), falcon::TaskStatus::Downloading);
    EXPECT_TRUE(storage_->task_exists(id));
    EXPECT_EQ(store.size(), 0u);
    std::filesystem::remove(blocker);
}

TEST(TaskQueryScaleTest, StableHundredThousandRowHistoryDuringConcurrentProgress) {
    namespace fs = std::filesystem;
    using Clock = std::chrono::steady_clock;
    using Store = falcon::daemon::TaskStorage;
    using Query = falcon::daemon::TaskQueryOptions;
    using Server = falcon::daemon::rpc::JsonRpcServer;
    struct Temp {
        fs::path path = fs::temp_directory_path() / ("falcon-history-" +
            std::to_string(Clock::now().time_since_epoch().count()));
        ~Temp() { std::error_code ec; fs::remove_all(path, ec); }
    } temp;
    ASSERT_TRUE(fs::create_directories(temp.path));
    falcon::daemon::TaskStorageConfig config;
    config.db_path = (temp.path / "history.db").string();
    Store db(config);
    ASSERT_TRUE(db.initialize());
    sqlite3* raw = nullptr;
    ASSERT_EQ(sqlite3_open(config.db_path.c_str(), &raw), SQLITE_OK);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> conn(raw, sqlite3_close);
    // Deliberately tie creation timestamps across all three terminal states.
    ASSERT_EQ(sqlite3_exec(raw, R"sql(
        WITH RECURSIVE ids(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM ids WHERE n<100000)
        INSERT INTO tasks(id,url,output_path,status,created_at,updated_at)
            SELECT n,'test://source/'||n,'/data/item-'||n,4+(n%3),101,101 FROM ids;
        INSERT INTO tasks(id,url,output_path,status,created_at,updated_at)
            VALUES(100001,'test://other','/data/other',2,0,0);
    )sql", nullptr, nullptr, nullptr), SQLITE_OK);
    falcon::DownloadEngine engine;
    Server server(&engine, {}, &db);
    auto active = std::async(std::launch::async, [&] {
        std::vector<long long> latency;
        for (int i = 1; i <= 250; ++i) {
            const auto t = Clock::now();
            if (!db.update_progress(100001, i, 0.25, 100, 1000)) break;
            latency.push_back(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-t).count());
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return latency;
    });
    Query query;
    query.include_options = false;
    query.statuses = {falcon::TaskStatus::Completed, falcon::TaskStatus::Failed,
                      falcon::TaskStatus::Cancelled};
    query.limit = 100;
    falcon::daemon::TaskQueryMetrics metrics;
    query.metrics = &metrics;
    std::vector<long long> latency;
    std::size_t serialized = 0;
    for (const auto offset : {0, 50000, 99900}) {
        query.offset = offset;
        const auto start = Clock::now();
        const auto page = db.list_tasks(query);
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count();
        ASSERT_EQ(page.size(), 100u);
        EXPECT_EQ(page.front().id, 100000u - static_cast<unsigned>(offset));
        EXPECT_EQ(metrics.candidates, static_cast<std::size_t>(offset + 100));
        std::cout << "History offset=" << offset << " candidates=" << metrics.candidates
                  << " rows=" << metrics.returned << " VM=" << metrics.vm_steps
                  << " query_us=" << us << '\n';
    }
    for (int offset = 0; offset < 100000; offset += 2000) {
        const auto t = Clock::now();
        auto result = server.dispatch_rpc("falcon.task.stopped", nlohmann::json::array({offset, 2000}));
        latency.push_back(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-t).count());
        ASSERT_TRUE(std::holds_alternative<nlohmann::json>(result));
        const auto& items = std::get<nlohmann::json>(result);
        ASSERT_EQ(items.size(), 2000u);
        for (const auto& item : items) {
            ASSERT_EQ(std::stoull(item.at("gid").get<std::string>(), nullptr, 16), 100000u - serialized);
            ++serialized;
        }
    }
    EXPECT_EQ(serialized, 100000u);
    const auto stats = server.dispatch_rpc("falcon.daemon.stats", nlohmann::json::array());
    ASSERT_TRUE(std::holds_alternative<nlohmann::json>(stats));
    EXPECT_EQ(std::get<nlohmann::json>(stats).at("numStopped"), "100000");
    auto writes = active.get();
    ASSERT_EQ(writes.size(), 250u);
    std::sort(writes.begin(), writes.end());
    std::sort(latency.begin(), latency.end());
    std::cout << "History serialized=" << serialized << " page=2000 page_p95_us="
              << latency[47] << " writes=" << writes.size() << " write_p95_us="
              << writes[237] << " write_max_us=" << writes.back() << '\n';
}

TEST(TaskCredentialRpcTest, MissingCredentialReferenceReturnsStructuredError) {
    namespace fs = std::filesystem;
    using Store = falcon::daemon::TaskStorage;
    using Server = falcon::daemon::rpc::JsonRpcServer;
    using Failure = falcon::daemon::rpc::RpcDispatchFailure;
    struct Temp {
        fs::path path = fs::temp_directory_path() / ("falcon-cred-rpc-" +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Temp() { fs::create_directories(path); }
        ~Temp() { std::error_code ec; fs::remove_all(path, ec); }
    } temp;
    falcon::daemon::TaskStorageConfig config;
    config.db_path = (temp.path / "tasks.db").string();
    Store db(config);
    ASSERT_TRUE(db.initialize());
    falcon::daemon::TaskRecord record;
    record.id = 77;
    record.url = "test://cred-rpc";
    record.status = falcon::TaskStatus::Completed;
    record.options.proxy_password = "FICTIONAL-RPC-SECRET-2b9e";
    ASSERT_EQ(db.create_task(record), 77u);

    sqlite3* raw = nullptr;
    ASSERT_EQ(sqlite3_open(config.db_path.c_str(), &raw), SQLITE_OK);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> conn(raw, sqlite3_close);
    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(raw, "SELECT options_json FROM tasks WHERE id=77;", -1,
                                 &stmt, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    const auto options = nlohmann::json::parse(
        reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0)));
    sqlite3_finalize(stmt);
    const auto ref = options.at("proxy_password_ref").get<std::string>();
    EXPECT_EQ(options.dump().find("FICTIONAL-RPC-SECRET-2b9e"), std::string::npos);

    falcon::DownloadEngine engine;
    Server server(&engine, {}, &db);
    const auto options_request = nlohmann::json::array({"000000000000004d"});
    auto before = server.dispatch_rpc("falcon.task.options", options_request);
    ASSERT_TRUE(std::holds_alternative<nlohmann::json>(before));
    EXPECT_EQ(std::get<nlohmann::json>(before).at("all-proxy-passwd"), "FICTIONAL-RPC-SECRET-2b9e");

    ASSERT_TRUE(db.credential_store()->erase(ref));
    auto result = server.dispatch_rpc("falcon.task.options", options_request);
    ASSERT_TRUE(std::holds_alternative<Failure>(result));
    const auto& failure = std::get<Failure>(result);
    EXPECT_EQ(failure.code, -32021);
    EXPECT_NE(failure.message.find(ref), std::string::npos) << failure.message;
}
