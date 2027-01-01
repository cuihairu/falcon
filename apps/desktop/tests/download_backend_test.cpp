// IDownloadBackend 两个实现的回环测试（纯 C++，不依赖 Qt）。
//
// - DaemonRpcBackend × 真实 JsonRpcServer：add/pause/resume/优先级/删除/
//   全局设置/快照与统计解析全链路
// - InProcessBackend × 默认引擎：拒绝不支持 URL、快照/统计查询不崩溃

#include "services/download_backend.hpp"
#include "services/task_snapshot_cache.hpp"
#include "scripted_http_server.hpp"

#include "rpc/json_rpc_server.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <falcon/download_engine.hpp>
#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/download_task.hpp>
#include <falcon/file_hash.hpp>
#include "legacy_test_session.hpp"
#include <falcon/pull/segmented_puller.hpp>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace falcon::desktop;
using json = nlohmann::json;

constexpr char kMultiSourceTestBody[] = "in-process-multi-source-options";

std::string multi_source_test_digest() {
    return falcon::FileHasher::calculate(
        kMultiSourceTestBody, sizeof(kMultiSourceTestBody) - 1,
        falcon::HashAlgorithm::SHA256);
}

// download() 阻塞到任务进入 Paused/终态（同 json_rpc_client_test 的 harness）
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
        while (!task->is_finished() && task->status() != falcon::TaskStatus::Paused) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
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

// 做种形态 handler（seed://）：download() 先发布做种快照（seeding_active=
// true），随后等待暂停/终态/停止做种请求——收到停止请求后发布终态做种
// 快照（数值与做种中可区分）并置 Completed（BT 插件同语义：终态由
// handler 落定，worker 只兜异常）
class SeedingHandler final : public falcon::IProtocolHandler,
                            public falcon::test::LegacyTestHandlerMixin<SeedingHandler> {
public:
    static constexpr double kActiveSeconds = 125.0;
    static constexpr std::uint64_t kActiveUploaded = 2048;
    static constexpr std::uint64_t kActiveUploadSpeed = 768;
    static constexpr double kFinalSeconds = 250.0;
    static constexpr std::uint64_t kFinalUploaded = 4096;

    std::string protocol_name() const override { return "seed"; }

    std::vector<std::string> supported_schemes() const override { return {"seed"}; }

    bool can_handle(const std::string& url) const override {
        return url.rfind("seed://", 0) == 0;
    }

    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "seeding.bin";
        info.total_size = 1000;
        info.supports_resume = true;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        falcon::SeedInfo info;
        info.uploaded_bytes = kActiveUploaded;
        info.upload_speed = kActiveUploadSpeed;
        info.upload_active = true;
        info.downloaded_bytes = 1000;
        info.total_size = 1000;
        info.seeded_seconds = kActiveSeconds;
        info.seeding_active = true;
        task->update_seed_info(info);

        while (!task->is_finished() && task->status() != falcon::TaskStatus::Paused &&
               !task->stop_seeding_requested()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }

        if (task->stop_seeding_requested() && !task->is_finished()) {
            falcon::SeedInfo final_info = info;
            final_info.uploaded_bytes = kFinalUploaded;
            final_info.upload_speed = 0;
            final_info.upload_active = false;
            final_info.seeded_seconds = kFinalSeconds;
            final_info.seeding_active = false;
            // BT 插件同语义：手动停止 → stop_reason="manual"
            final_info.stop_reason = "manual";
            task->update_seed_info(final_info);
            task->set_status(falcon::TaskStatus::Completed);
        }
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

/// 多源协议节点计数 mock（todo UI-DL-004）：发布一次节点计数后挂起，
/// 模拟 BT 下载期的监控周期发布；单源协议（BlockingHandler）则从不发布
class PeerCountsHandler final : public falcon::IProtocolHandler,
                              public falcon::test::LegacyTestHandlerMixin<PeerCountsHandler> {
public:
    static constexpr std::uint64_t kSeeders = 3;
    static constexpr std::uint64_t kConnections = 10;
    static constexpr std::uint64_t kDht = 6;
    static constexpr std::uint64_t kTracker = 4;
    static constexpr std::uint64_t kPex = 1;

    std::string protocol_name() const override { return "peers"; }

    std::vector<std::string> supported_schemes() const override { return {"peers"}; }

    bool can_handle(const std::string& url) const override {
        return url.rfind("peers://", 0) == 0;
    }

    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "peers.bin";
        info.total_size = 1000;
        info.supports_resume = true;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        falcon::PeerCounts peers;
        peers.seeders = kSeeders;
        peers.connections = kConnections;
        peers.dht = kDht;
        peers.tracker = kTracker;
        peers.pex = kPex;
        task->update_peer_counts(peers);

        // 挂起保持 active，让快照轮询有窗口取到计数；TearDown cancel 收口
        while (!task->is_finished() && task->status() != falcon::TaskStatus::Paused) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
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

/// 整文件校验 mock（todo UI-DL-005）：发布一次校验结果后挂起，模拟
/// Metalink 校验完成后发布；期望与实际不一致走失败结论路径
class VerificationHandler final : public falcon::IProtocolHandler,
                                 public falcon::test::LegacyTestHandlerMixin<VerificationHandler> {
public:
    static constexpr const char* kAlgorithm = "sha-256";
    static constexpr const char* kExpected = "aa11";
    static constexpr const char* kCalculated = "bb22";

    std::string protocol_name() const override { return "verify"; }

    std::vector<std::string> supported_schemes() const override { return {"verify"}; }

    bool can_handle(const std::string& url) const override {
        return url.rfind("verify://", 0) == 0;
    }

    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "verify.bin";
        info.total_size = 1000;
        info.supports_resume = true;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        falcon::VerificationInfo info;
        info.algorithm = kAlgorithm;
        info.expected_hash = kExpected;
        info.status = falcon::VerificationStatus::InProgress;
        task->update_verification(info);

        // Keep the observable hashing phase open long enough for the RPC
        // backend test to fetch it before the terminal snapshot is published.
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        info.calculated_hash = kCalculated;
        info.status = falcon::VerificationStatus::Failed;
        task->update_verification(info);

        // 挂起保持 active，让快照轮询有窗口取到结果；TearDown cancel 收口
        while (!task->is_finished() && task->status() != falcon::TaskStatus::Paused) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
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

class DownloadBackendTest : public ::testing::Test {
protected:
    // Parallel CTest workers use identical leaf names. Each engine owns
    // its target directory until all protocol sessions have shut down.
    falcon::testscripts::TempDir output_;
    std::string test_output_directory() const { return output_.string(); }

    void SetUp() override {
        engine_.register_handler(std::make_unique<BlockingHandler>());
        engine_.register_handler(std::make_unique<SeedingHandler>());
        engine_.register_handler(std::make_unique<PeerCountsHandler>());
        engine_.register_handler(std::make_unique<VerificationHandler>());

        cfg_.listen_port = 0;
        cfg_.secret = "test-secret";
        cfg_.allow_origin_all = false;
        cfg_.bind_address = "127.0.0.1";

        server_ = std::make_unique<falcon::daemon::rpc::JsonRpcServer>(
            &engine_, cfg_, /*storage=*/nullptr);
        ASSERT_TRUE(server_->start());
        ASSERT_NE(server_->port(), 0);

        falcon::daemon::rpc::JsonRpcClientConfig rpc_cfg;
        rpc_cfg.url = "http://127.0.0.1:" + std::to_string(server_->port()) + "/jsonrpc";
        rpc_cfg.secret = cfg_.secret;
        rpc_cfg.timeout_seconds = 5;

        daemon_backend_ = make_daemon_rpc_backend(std::move(rpc_cfg));
        ASSERT_TRUE(daemon_backend_);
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
        // The websocket RPC reader owns a long-lived server-side connection;
        // disconnect it before stopping the server so its worker can exit.
        daemon_backend_.reset();
        if (server_) server_->stop();
    }

    /// 添加一个活动任务并等待 daemon 侧进入 active
    falcon::TaskId add_active_task(const std::string& name) {
        falcon::DownloadOptions options;
        options.output_directory = test_output_directory();
        auto result = daemon_backend_->add_task("test://" + name, options, true);
        EXPECT_TRUE(result.ok) << result.error;
        EXPECT_NE(result.id, 0u);
        return result.id;
    }

    falcon::DownloadEngine engine_;
    falcon::daemon::rpc::JsonRpcServerConfig cfg_;
    std::unique_ptr<falcon::daemon::rpc::JsonRpcServer> server_;
    std::unique_ptr<IDownloadBackend> daemon_backend_;
};

TEST_F(DownloadBackendTest, DaemonAddTaskRoundTrip) {
    const auto id = add_active_task("backend-add");

    // addUri 返回与 daemon 侧任务真正进入 Downloading 之间是异步窗口
    // （TaskManager worker 出队启动）——立即断言会观察到 Pending
    // （本机实测 ~40% 命中），轮询等待状态到达后再断言其余字段
    std::vector<falcon::daemon::rpc::TaskSnapshot> tasks;
    bool downloading = false;
    for (int i = 0; i < 2500; ++i) {
        tasks = daemon_backend_->fetch_tasks();
        if (tasks.size() == 1 &&
            tasks[0].status == falcon::TaskStatus::Downloading) {
            downloading = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(downloading);
    EXPECT_EQ(tasks[0].id, id);
    EXPECT_EQ(tasks[0].status, falcon::TaskStatus::Downloading);
    EXPECT_EQ(tasks[0].url, "test://backend-add");
    // daemon 的 tellStatus 路径 = dir + URL 推断文件名；
    // 未传 out 选项时 handler 的 file_info 不参与
    // 拼接口径是 std::filesystem::path（原生分隔符），不能钉死 POSIX 字面量：
    // Windows 下同一份语义使用原生路径分隔符。
    const auto expected_output =
        (std::filesystem::path(test_output_directory()) / "backend-add").string();
    EXPECT_EQ(tasks[0].output_path, expected_output);
    EXPECT_EQ(tasks[0].total_bytes, 0u);
    EXPECT_EQ(tasks[0].priority, falcon::TaskPriority::Normal);

    auto stats = daemon_backend_->fetch_stats();
    ASSERT_TRUE(stats.has_value());
    EXPECT_GE(stats->active_tasks, 1u);
}

TEST_F(DownloadBackendTest, DaemonPauseResumePriorityRemove) {
    const auto id = add_active_task("backend-ctrl");

    EXPECT_TRUE(daemon_backend_->pause_task(id));
    EXPECT_TRUE(daemon_backend_->resume_task(id));
    EXPECT_TRUE(daemon_backend_->set_priority(id, falcon::TaskPriority::High));

    // 引擎侧确认优先级已经生效
    auto task = engine_.get_task(id);
    ASSERT_TRUE(task);
    EXPECT_EQ(task->get_priority(), falcon::TaskPriority::High);

    EXPECT_TRUE(daemon_backend_->remove_task(id));

    // aria2 语义：remove 后任务转入 stopped 列表（removed 状态），purge 前仍可见
    bool still_listed = false;
    falcon::TaskStatus status_after_remove = falcon::TaskStatus::Downloading;
    for (const auto& snap : daemon_backend_->fetch_tasks()) {
        if (snap.id == id) {
            still_listed = true;
            status_after_remove = snap.status;
        }
    }
    if (still_listed) {
        EXPECT_TRUE(status_after_remove == falcon::TaskStatus::Cancelled ||
                    status_after_remove == falcon::TaskStatus::Completed ||
                    status_after_remove == falcon::TaskStatus::Failed);
    }

    // aria2 不回报清除数量，实现固定返回 0
    EXPECT_EQ(daemon_backend_->remove_finished_tasks(), 0u);
}

TEST_F(DownloadBackendTest, DaemonNativeTaskLifecycleKeepsGid) {
    const auto gid = add_active_task("native-lifecycle");
    ASSERT_NE(gid, 0u);

    const auto wait_for_status = [this, gid](falcon::TaskStatus expected) {
        for (int i = 0; i < 2500; ++i) {
            for (const auto& snapshot : daemon_backend_->fetch_tasks()) {
                if (snapshot.id == gid && snapshot.status == expected) return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    };

    ASSERT_TRUE(wait_for_status(falcon::TaskStatus::Downloading));
    ASSERT_TRUE(daemon_backend_->pause_task(gid));
    ASSERT_TRUE(wait_for_status(falcon::TaskStatus::Paused));

    const auto paused = daemon_backend_->fetch_tasks();
    ASSERT_EQ(std::count_if(paused.begin(), paused.end(), [gid](const auto& item) {
                  return item.id == gid;
              }), 1);
    const auto paused_task = engine_.get_task(gid);
    ASSERT_TRUE(paused_task);
    EXPECT_EQ(paused_task->id(), gid);

    const bool resumed_request = daemon_backend_->resume_task(gid);
    ASSERT_TRUE(resumed_request)
        << "task status after rejected resume: "
        << static_cast<int>(engine_.get_task(gid)->status());
    ASSERT_TRUE(wait_for_status(falcon::TaskStatus::Downloading));
    const auto resumed = daemon_backend_->fetch_tasks();
    ASSERT_EQ(std::count_if(resumed.begin(), resumed.end(), [gid](const auto& item) {
                  return item.id == gid;
              }), 1);
    const auto resumed_task = engine_.get_task(gid);
    ASSERT_TRUE(resumed_task);
    EXPECT_EQ(resumed_task->id(), gid);
}

TEST_F(DownloadBackendTest, DaemonAddUriMultiSourceOptionsRoundTrip) {
    falcon::DownloadOptions options;
    options.output_directory = test_output_directory();
    options.pull_multi_source = true;
    options.expected_sha256 = multi_source_test_digest();

    const auto result = daemon_backend_->add_task(
        "test://multi-source-options", options, true);
    ASSERT_TRUE(result.ok) << result.error;
    const auto task = engine_.get_task(result.id);
    ASSERT_TRUE(task);
    EXPECT_TRUE(task->options().pull_multi_source);
    EXPECT_EQ(task->options().expected_sha256, options.expected_sha256);

    const auto default_id = add_active_task("multi-source-defaults");
    const auto default_task = engine_.get_task(default_id);
    ASSERT_TRUE(default_task);
    EXPECT_FALSE(default_task->options().pull_multi_source);
    EXPECT_TRUE(default_task->options().expected_sha256.empty());
}

TEST_F(DownloadBackendTest, DaemonRejectsUnsupportedUrl) {
    falcon::DownloadOptions options;
    auto result = daemon_backend_->add_task("no-such-scheme://x", options, true);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(result.id, 0u);
    EXPECT_FALSE(result.error.empty());
}

TEST_F(DownloadBackendTest, DaemonApplyGlobalSettings) {
    daemon_backend_->apply_global_settings(7, 8192, 4096);
    EXPECT_EQ(engine_.get_max_concurrent_tasks(), 7u);
    EXPECT_EQ(engine_.get_global_speed_limit(), falcon::BytesPerSecond{8192});
    EXPECT_EQ(engine_.get_global_upload_speed_limit(), falcon::BytesPerSecond{4096});
}

TEST_F(DownloadBackendTest, DaemonWakeCallbackOnNotification) {
    std::atomic<int> wakes{0};
    daemon_backend_->set_wake_callback([&wakes]() { wakes.fetch_add(1); });

    add_active_task("backend-wake");

    // daemon WebSocket 事件流通知（任务状态变更）应触发唤醒回调
    for (int i = 0; i < 2500 && wakes.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_GT(wakes.load(), 0);

    // 解除注册：返回后保证不再有在途调用
    daemon_backend_->set_wake_callback({});
}

TEST_F(DownloadBackendTest, DaemonSeedStatsSnapshotRoundtripAndStopSeeding) {
    falcon::DownloadOptions options;
    options.output_directory = test_output_directory();
    auto result = daemon_backend_->add_task("seed://roundtrip", options, true);
    ASSERT_TRUE(result.ok) << result.error;
    const auto id = result.id;

    // 等做种快照经 tellStatus Falcon 扩展字段（seedUploadedBytes 等）
    // 往返到达桌面快照——handler 发布之前 seeding_active 恒 false
    std::vector<falcon::daemon::rpc::TaskSnapshot> tasks;
    std::optional<falcon::daemon::rpc::TaskSnapshot> seeding_snap;
    for (int i = 0; i < 2500 && !seeding_snap; ++i) {
        tasks = daemon_backend_->fetch_tasks();
        for (const auto& t : tasks) {
            if (t.id == id && t.seeding_active) {
                seeding_snap = t;
                break;
            }
        }
        if (!seeding_snap) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    ASSERT_TRUE(seeding_snap);
    EXPECT_EQ(seeding_snap->seed_uploaded_bytes, SeedingHandler::kActiveUploaded);
    EXPECT_EQ(seeding_snap->upload_speed, SeedingHandler::kActiveUploadSpeed);
    EXPECT_TRUE(seeding_snap->upload_active);
    EXPECT_EQ(seeding_snap->seed_downloaded_bytes, 1000u);
    EXPECT_EQ(seeding_snap->seed_total_size, 1000u);
    EXPECT_DOUBLE_EQ(seeding_snap->seeded_seconds, SeedingHandler::kActiveSeconds);
    EXPECT_TRUE(seeding_snap->seeding_active);
    // 做种中无停止原因（daemon 未落终态，BT 插件只在做种停止时写 stop_reason）
    EXPECT_EQ(seeding_snap->seed_stop_reason, std::string());
    // ratio 分母 = max(downloaded, total_size) = 1000 → 2048/1000
    EXPECT_NEAR(seeding_snap->seed_ratio(), 2.048, 1e-9);

    // 手动停止做种：RPC falcon.stopSeeding → 粘性标志 → handler 终态收口
    EXPECT_TRUE(daemon_backend_->stop_seeding(id));

    std::optional<falcon::daemon::rpc::TaskSnapshot> stopped_snap;
    for (int i = 0; i < 2500 && !stopped_snap; ++i) {
        tasks = daemon_backend_->fetch_tasks();
        for (const auto& t : tasks) {
            if (t.id == id && !t.seeding_active &&
                t.seed_uploaded_bytes == SeedingHandler::kFinalUploaded) {
                stopped_snap = t;
                break;
            }
        }
        if (!stopped_snap) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    ASSERT_TRUE(stopped_snap);
    EXPECT_EQ(stopped_snap->upload_speed, 0u);
    EXPECT_FALSE(stopped_snap->upload_active);
    EXPECT_DOUBLE_EQ(stopped_snap->seeded_seconds, SeedingHandler::kFinalSeconds);
    EXPECT_FALSE(stopped_snap->seeding_active);
    EXPECT_EQ(stopped_snap->status, falcon::TaskStatus::Completed);
    // 停止原因全链往返：handler SeedInfo.stop_reason → tellStatus
    // seedStopReason → TaskSnapshot.seed_stop_reason
    EXPECT_EQ(stopped_snap->seed_stop_reason, std::string("manual"));
}

// 节点计数全链往返（todo UI-DL-004）：handler 发布 update_peer_counts
// → daemon tellStatus numSeeders/connections → 桌面快照可空字段
TEST_F(DownloadBackendTest, DaemonPeerCountsSnapshotRoundtrip) {
    falcon::DownloadOptions options;
    options.output_directory = test_output_directory();
    auto result = daemon_backend_->add_task("peers://roundtrip", options, true);
    ASSERT_TRUE(result.ok) << result.error;
    const auto id = result.id;

    std::optional<falcon::daemon::rpc::TaskSnapshot> snap;
    for (int i = 0; i < 2500 && !snap; ++i) {
        for (const auto& t : daemon_backend_->fetch_tasks()) {
            if (t.id == id && t.num_seeders.has_value()) {
                snap = t;
                break;
            }
        }
        if (!snap) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    ASSERT_TRUE(snap);
    ASSERT_TRUE(snap->num_seeders.has_value());
    EXPECT_EQ(*snap->num_seeders, PeerCountsHandler::kSeeders);
    ASSERT_TRUE(snap->num_connections.has_value());
    EXPECT_EQ(*snap->num_connections, PeerCountsHandler::kConnections);
    // 来源细分计数（todo UI-FIND-002）：经真实 tellStatus JSON 全链
    ASSERT_TRUE(snap->num_dht.has_value());
    EXPECT_EQ(*snap->num_dht, PeerCountsHandler::kDht);
    ASSERT_TRUE(snap->num_tracker.has_value());
    EXPECT_EQ(*snap->num_tracker, PeerCountsHandler::kTracker);
    ASSERT_TRUE(snap->num_pex.has_value());
    EXPECT_EQ(*snap->num_pex, PeerCountsHandler::kPex);
    // TearDown cancel 收口 handler 挂起循环
}

// 单源协议（BlockingHandler）从不发布 → 快照扩展字段恒 unset（空值非 0）
TEST_F(DownloadBackendTest, DaemonSingleSourceTaskKeepsExtensionFieldsUnset) {
    const auto id = add_active_task("peer-unset");

    std::optional<falcon::daemon::rpc::TaskSnapshot> snap;
    for (int i = 0; i < 250 && !snap; ++i) {
        for (const auto& t : daemon_backend_->fetch_tasks()) {
            if (t.id == id) {
                snap = t;
                break;
            }
        }
        if (!snap) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    ASSERT_TRUE(snap);
    EXPECT_FALSE(snap->num_seeders.has_value());
    EXPECT_FALSE(snap->num_connections.has_value());
    EXPECT_FALSE(snap->verification.has_value());
}

// 校验结果全链往返（todo UI-DL-005）：handler 发布 update_verification
// → daemon tellStatus verification* 字段组 → 桌面快照结构体
TEST_F(DownloadBackendTest, DaemonVerificationSnapshotRoundtrip) {
    falcon::DownloadOptions options;
    options.output_directory = test_output_directory();
    auto result = daemon_backend_->add_task("verify://roundtrip", options, true);
    ASSERT_TRUE(result.ok) << result.error;
    const auto id = result.id;

    std::optional<falcon::daemon::rpc::TaskSnapshot> in_progress;
    std::optional<falcon::daemon::rpc::TaskSnapshot> terminal;
    for (int i = 0; i < 2500 && !terminal; ++i) {
        for (const auto& t : daemon_backend_->fetch_tasks()) {
            if (t.id != id || !t.verification.has_value()) continue;
            using Status = falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status;
            if (t.verification->status == Status::InProgress) {
                in_progress = t;
            } else if (t.verification->status == Status::Failed) {
                terminal = t;
                break;
            }
        }
        if (!terminal) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    ASSERT_TRUE(in_progress);
    ASSERT_TRUE(in_progress->verification.has_value());
    EXPECT_TRUE(in_progress->verification->calculated.empty());
    EXPECT_EQ(in_progress->verification->status,
              falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::InProgress);
    ASSERT_TRUE(terminal);
    ASSERT_TRUE(terminal->verification.has_value());
    EXPECT_EQ(terminal->verification->algorithm,
              VerificationHandler::kAlgorithm);
    EXPECT_EQ(terminal->verification->expected,
              VerificationHandler::kExpected);
    EXPECT_EQ(terminal->verification->calculated,
              VerificationHandler::kCalculated);
    EXPECT_EQ(terminal->verification->status,
              falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::Failed);
    // TearDown cancel 收口 handler 挂起循环
}

TEST_F(DownloadBackendTest, DaemonStopSeedingErrorPaths) {
    // 非做种任务（BlockingHandler 从不发布做种快照）→ code 1 → false
    const auto id = add_active_task("stop-seed-err");
    EXPECT_FALSE(daemon_backend_->stop_seeding(id));

    // 不存在的 gid → code 2 → false
    EXPECT_FALSE(daemon_backend_->stop_seeding(0xDEADBEEFull));
}

TEST_F(DownloadBackendTest, DaemonApplySeedDefaultsSentinelAndExplicit) {
    daemon_backend_->apply_seed_defaults(2.5, 90);

    // 哨兵路径（IPC/扩展）：seed_ratio < 0 → 全局默认填充（两字段同填）
    falcon::DownloadOptions sentinel;
    sentinel.output_directory = test_output_directory();
    sentinel.seed_ratio = -1.0;
    auto r1 = daemon_backend_->add_task("test://seed-sentinel", sentinel, true);
    ASSERT_TRUE(r1.ok) << r1.error;
    auto t1 = engine_.get_task(r1.id);
    ASSERT_TRUE(t1);
    EXPECT_DOUBLE_EQ(t1->options().seed_ratio, 2.5);
    EXPECT_EQ(t1->options().seed_time_minutes, 90u);

    // 显式路径（对话框）：>= 0 两字段原样透传，不被全局默认覆写
    falcon::DownloadOptions explicit_opts;
    explicit_opts.output_directory = test_output_directory();
    explicit_opts.seed_ratio = 0.5;
    explicit_opts.seed_time_minutes = 30;
    auto r2 = daemon_backend_->add_task("test://seed-explicit", explicit_opts, true);
    ASSERT_TRUE(r2.ok) << r2.error;
    auto t2 = engine_.get_task(r2.id);
    ASSERT_TRUE(t2);
    EXPECT_DOUBLE_EQ(t2->options().seed_ratio, 0.5);
    EXPECT_EQ(t2->options().seed_time_minutes, 30u);
}

TEST_F(DownloadBackendTest, DaemonAddUriSeedOptionStringAndClamp) {
    // 直连 RPC：字符串形态解析 + 负值钳 0（daemon addUri 门禁语义）
    falcon::daemon::rpc::JsonRpcClientConfig rpc_cfg;
    rpc_cfg.url = "http://127.0.0.1:" + std::to_string(server_->port()) + "/jsonrpc";
    rpc_cfg.secret = cfg_.secret;
    rpc_cfg.timeout_seconds = 5;
    falcon::daemon::rpc::JsonRpcClient client(rpc_cfg);

    falcon::daemon::rpc::JsonRpcError err;
    auto gid = client.add_uri(
        {"seed://clamp"},
        json{{"seed-ratio", "-3.5"}, {"seed-time", "-7"}, {"dir", test_output_directory()}},
        &err);
    ASSERT_TRUE(gid) << (err.message.empty() ? "addUri failed" : err.message);
    const auto id = falcon::daemon::rpc::task_id_from_gid(*gid);
    ASSERT_TRUE(id);
    auto task = engine_.get_task(*id);
    ASSERT_TRUE(task);
    EXPECT_DOUBLE_EQ(task->options().seed_ratio, 0.0);
    EXPECT_EQ(task->options().seed_time_minutes, 0u);

    // 数值形态 + 合法值原样接受
    auto gid2 = client.add_uri(
        {"seed://clamp2"},
        json{{"seed-ratio", 1.5}, {"seed-time", 45}, {"dir", test_output_directory()}},
        &err);
    ASSERT_TRUE(gid2) << (err.message.empty() ? "addUri failed" : err.message);
    const auto id2 = falcon::daemon::rpc::task_id_from_gid(*gid2);
    ASSERT_TRUE(id2);
    auto task2 = engine_.get_task(*id2);
    ASSERT_TRUE(task2);
    EXPECT_DOUBLE_EQ(task2->options().seed_ratio, 1.5);
    EXPECT_EQ(task2->options().seed_time_minutes, 45u);
}

TEST_F(DownloadBackendTest, InProcessBackendBasics) {
    auto backend = make_inprocess_backend();
    ASSERT_TRUE(backend);

    // 默认引擎未链接内置协议时（stub），至少行为要一致：拒绝或受理
    auto tasks = backend->fetch_tasks();
    EXPECT_TRUE(tasks.empty());

    auto stats = backend->fetch_stats();
    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->total_tasks(), 0u);
    EXPECT_EQ(stats->download_speed, 0u);
}

TEST_F(DownloadBackendTest, InProcessMultiSourceOptionsReachHttpSourceProvider) {
    falcon::testscripts::ScriptedHttpServer http;
    http.start();
    falcon::testscripts::FakeResponse response;
    response.body = kMultiSourceTestBody;
    response.support_range = true;
    response.headers.emplace_back("Accept-Ranges", "bytes");
    http.set_response("/origin", response);
    http.set_response("/mirror", response);

    const auto digest = multi_source_test_digest();
    std::mutex provider_mutex;
    std::vector<std::string> discovered_digests;
    falcon::protocols::set_pull_source_provider(
        [&http, &provider_mutex, &discovered_digests](const std::string& value) {
            std::lock_guard<std::mutex> lock(provider_mutex);
            discovered_digests.push_back(value);
            return std::vector<std::string>{http.url("/mirror")};
        });
    struct ProviderReset {
        ~ProviderReset() {
            falcon::protocols::set_pull_source_provider(nullptr);
        }
    } reset_provider;

    // backend is declared after the server/provider and therefore stops its
    // engine before either callback capture or the local HTTP server is freed.
    auto backend = make_inprocess_backend();
    ASSERT_TRUE(backend);
    const auto run_id = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto output_dir = std::filesystem::path(::testing::TempDir()) /
                            ("in-process-p2sp-" + std::to_string(run_id));
    std::filesystem::create_directories(output_dir);

    falcon::DownloadOptions options;
    options.output_directory = output_dir.string();
    options.output_filename = "in-process-p2sp.bin";
    options.resume_enabled = false;
    options.max_connections = 2;
    options.pull_multi_source = true;
    options.expected_sha256 = digest;
    const auto result = backend->add_task(http.url("/origin"), options, true);
    ASSERT_TRUE(result.ok) << result.error;

    std::optional<falcon::daemon::rpc::TaskSnapshot> completed;
    for (int attempt = 0; attempt < 5000 && !completed; ++attempt) {
        for (const auto& snapshot : backend->fetch_tasks()) {
            if (snapshot.id == result.id &&
                snapshot.status == falcon::TaskStatus::Completed) {
                completed = snapshot;
                break;
            }
        }
        if (!completed) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(completed.has_value());
    ASSERT_TRUE(completed->verification.has_value());
    EXPECT_EQ(completed->verification->status,
              falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::Passed);

    {
        std::lock_guard<std::mutex> lock(provider_mutex);
        ASSERT_FALSE(discovered_digests.empty());
        EXPECT_TRUE(std::all_of(discovered_digests.begin(),
                                discovered_digests.end(),
                                [&digest](const auto& value) {
                                    return value == digest;
                                }));
    }
    EXPECT_GE(http.count_requests("/origin", "GET"), 1U);
    EXPECT_GE(http.count_requests("/mirror", "GET"), 1U);
    std::ifstream output(output_dir / options.output_filename, std::ios::binary);
    const std::string downloaded{std::istreambuf_iterator<char>(output),
                                 std::istreambuf_iterator<char>()};
    EXPECT_EQ(downloaded, response.body);
}

TEST_F(DownloadBackendTest, InProcessDefaultOptionsDoNotQuerySourceProvider) {
    falcon::testscripts::ScriptedHttpServer http;
    http.start();
    falcon::testscripts::FakeResponse response;
    response.body = "in-process-default-options";
    http.set_response("/origin", response);

    std::atomic<std::size_t> provider_calls{0};
    falcon::protocols::set_pull_source_provider(
        [&provider_calls](const std::string&) {
            provider_calls.fetch_add(1);
            return std::vector<std::string>{};
        });
    struct ProviderReset {
        ~ProviderReset() {
            falcon::protocols::set_pull_source_provider(nullptr);
        }
    } reset_provider;

    auto backend = make_inprocess_backend();
    ASSERT_TRUE(backend);
    const auto run_id = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto output_dir = std::filesystem::path(::testing::TempDir()) /
                            ("in-process-default-" + std::to_string(run_id));
    std::filesystem::create_directories(output_dir);

    falcon::DownloadOptions options;
    options.output_directory = output_dir.string();
    options.output_filename = "in-process-default.bin";
    options.resume_enabled = false;
    const auto result = backend->add_task(http.url("/origin"), options, true);
    ASSERT_TRUE(result.ok) << result.error;

    bool completed = false;
    for (int attempt = 0; attempt < 5000 && !completed; ++attempt) {
        for (const auto& snapshot : backend->fetch_tasks()) {
            if (snapshot.id == result.id &&
                snapshot.status == falcon::TaskStatus::Completed) {
                completed = true;
                break;
            }
        }
        if (!completed) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(completed);
    EXPECT_EQ(provider_calls.load(), 0U);
    EXPECT_EQ(http.count_requests("/origin", "GET"), 1U);
    EXPECT_EQ(http.count_requests("/mirror", "GET"), 0U);
    std::ifstream output(output_dir / options.output_filename, std::ios::binary);
    const std::string downloaded{std::istreambuf_iterator<char>(output),
                                 std::istreambuf_iterator<char>()};
    EXPECT_EQ(downloaded, response.body);
}

} // namespace

TEST_F(DownloadBackendTest, DaemonAddUriAutoFileRenamingMapped) {
    // UI-DL-008 重新下载依赖：desktop options_to_rpc 必须把
    // auto_file_renaming 透传为 auto-file-renaming 键（daemon 侧解析回
    // DownloadOptions），否则「同名不覆盖」在 daemon 模式失守
    falcon::DownloadOptions options;
    options.output_directory = test_output_directory();
    options.auto_file_renaming = true;
    const auto result = daemon_backend_->add_task("test://rename-flag", options, false);
    ASSERT_TRUE(result.ok) << result.error;
    auto task = engine_.get_task(result.id);
    ASSERT_TRUE(task);
    EXPECT_TRUE(task->options().auto_file_renaming);

    // 缺省（false）显式写键与键缺席同语义：仍是引擎缺省 false
    falcon::DownloadOptions defaults;
    const auto result2 = daemon_backend_->add_task("test://rename-flag-default", defaults, false);
    ASSERT_TRUE(result2.ok) << result2.error;
    auto task2 = engine_.get_task(result2.id);
    ASSERT_TRUE(task2);
    EXPECT_FALSE(task2->options().auto_file_renaming);
}

TEST_F(DownloadBackendTest, LocalAndRemoteDeferredStartFilesTrashAndFailuresMatch) {
    namespace fs = std::filesystem;
    using Status = falcon::TaskStatus;
    falcon::testscripts::ScriptedHttpServer http;
    http.start();
    engine_.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
    auto local = make_inprocess_backend();
    for (const bool remote : {false, true}) {
        SCOPED_TRACE(remote ? "daemon" : "in-process");
        auto& backend = remote ? *daemon_backend_ : *local;
        const auto dir = fs::path(::testing::TempDir()) /
            ("falcon-dual-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        ASSERT_TRUE(fs::create_directories(dir));
        falcon::TrashStore trash((dir / "trash").string());
        falcon::TrashStore unavailable((dir / "blocker" / "trash").string());
        std::ofstream(dir / "blocker") << "occupied";
        auto use_store = [&](falcon::TrashStore* store) {
            if (remote) server_->set_trash_store(store);
            else backend.set_local_trash_store(store);
        };
        use_store(&unavailable);
        const std::string path = remote ? "/remote" : "/local";
        falcon::testscripts::FakeResponse response;
        response.body = "same contract";
        http.set_response(path, response);
        falcon::DownloadOptions opts;
        opts.output_directory = dir.string();
        opts.output_filename = "output.bin";
        const auto result = backend.add_task(http.url(path), opts, false);
        ASSERT_TRUE(result.ok) << result.error;
        const auto id = result.id;
        auto status = [&]() -> std::optional<Status> {
            for (const auto& t : backend.fetch_tasks())
                if (t.id == id) return t.status;
            return std::nullopt;
        };
        ASSERT_EQ(status(), Status::Paused);
        EXPECT_EQ(http.count_requests(path, "GET"), 0u);
        EXPECT_FALSE(backend.trash_task(id));
        ASSERT_EQ(status(), Status::Paused);
        EXPECT_FALSE(fs::exists(dir / opts.output_filename));
        ASSERT_TRUE(backend.resume_task(id));
        for (int n = 0; n < 500 && status() != Status::Completed; ++n)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ASSERT_EQ(status(), Status::Completed);
        ASSERT_EQ(http.count_requests(path, "GET"), 1u);
        EXPECT_FALSE(backend.rename_task(id, "blocker").empty());
        EXPECT_FALSE(backend.rename_task(id, "../no.bin").empty());
        EXPECT_FALSE(backend.move_task(id, (dir / "blocker").string()).empty());
        EXPECT_FALSE(backend.trash_task(id));
        EXPECT_EQ(status(), Status::Completed);
        ASSERT_TRUE(fs::is_regular_file(dir / opts.output_filename));
        use_store(&trash);
        ASSERT_TRUE(backend.rename_task(id, "renamed.bin").empty());
        ASSERT_TRUE(backend.move_task(id, (dir / "moved").string()).empty());
        const auto file = dir / "moved" / "renamed.bin";
        ASSERT_TRUE(fs::is_regular_file(file));
        ASSERT_TRUE(backend.trash_task(id));
        EXPECT_FALSE(status().has_value());
        EXPECT_FALSE(fs::exists(file));
        ASSERT_EQ(backend.trash_list().size(), 1u);
        EXPECT_FALSE(backend.trash_task(id));
        const auto blocker = dir / "trash" / "trash.json.tmp";
        ASSERT_TRUE(fs::create_directory(blocker));
        EXPECT_FALSE(backend.trash_restore(id));
        EXPECT_FALSE(backend.trash_purge(id));
        EXPECT_FALSE(fs::exists(file));
        ASSERT_EQ(backend.trash_list().size(), 1u);
        ASSERT_TRUE(fs::remove(blocker));
        ASSERT_TRUE(backend.trash_restore(id).has_value());
        EXPECT_FALSE(backend.trash_restore(id).has_value());
        EXPECT_FALSE(backend.trash_purge(id));
        EXPECT_EQ(fs::file_size(file), response.body.size());
        EXPECT_TRUE(backend.trash_list().empty());
        EXPECT_FALSE(backend.remove_task(id));
        use_store(nullptr);
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
}

TEST_F(DownloadBackendTest, IncrementalSyncReplaysMovesDeletionsAndGapsWithoutPublishingPartialPages) {
    using Status = falcon::TaskStatus;
    using Error = falcon::daemon::rpc::JsonRpcError;
    TaskSnapshotCache cache;
    falcon::DownloadOptions opts;
    opts.output_directory = test_output_directory();
    const auto first = engine_.add_task("test://sync-a", opts);
    const auto second = engine_.add_task("test://sync-b", opts);
    ASSERT_TRUE(first && second);
    std::size_t calls = 0;
    bool fail_next_page = false, stop_after_page = false;
    auto call = [&](const std::string& method, json params, Error*) -> std::optional<json> {
        if (stop_after_page) return std::nullopt;
        params[0]["limit"] = 1;
        auto outcome = server_->dispatch_rpc(method, params);
        if (!std::holds_alternative<json>(outcome)) return std::nullopt;
        auto page = std::get<json>(outcome);
        if (++calls == 1) {
            // Page one already captured A. Move A and B while scanning.
            EXPECT_TRUE(engine_.pause_task(first->id()));
            EXPECT_TRUE(engine_.pause_task(second->id()));
        }
        if (fail_next_page) stop_after_page = true;
        return page;
    };
    auto rows = cache.refresh(call);
    ASSERT_EQ(rows.size(), 2u);
    EXPECT_EQ(rows[0].status, Status::Paused);
    EXPECT_EQ(rows[1].status, Status::Paused);
    const auto initial = calls;
    EXPECT_EQ(cache.refresh(call).size(), 2u);
    EXPECT_EQ(calls, initial + 1);
    ASSERT_TRUE(engine_.cancel_task(first->id()));
    ASSERT_TRUE(engine_.remove_task(first->id()));
    ASSERT_TRUE(engine_.cancel_task(second->id()));
    fail_next_page = true;
    EXPECT_THROW(cache.refresh(call), std::runtime_error);
    ASSERT_EQ(cache.current().size(), 2u);
    EXPECT_EQ(cache.current().front().status, Status::Paused);
    fail_next_page = stop_after_page = false;
    rows = cache.refresh(call);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0].id, second->id());
    EXPECT_EQ(rows[0].status, Status::Cancelled);
    // A repeated wake with no revision change is a no-op.
    EXPECT_EQ(cache.refresh(call).size(), 1u);
    server_->stop();
    ASSERT_TRUE(engine_.remove_task(second->id()));
    ASSERT_TRUE(server_->start());
    EXPECT_TRUE(cache.refresh(call).empty());
}

TEST_F(DownloadBackendTest, LegacyScanConfirmsMissingRowsAcrossGroupTransitions) {
    TaskSnapshotCache cache;
    int round = 0;
    auto call = [&](const std::string& method, json, falcon::daemon::rpc::JsonRpcError* error)
            -> std::optional<json> {
        if (method == "falcon.task.sync") {
            error->code = -32601;
            return std::nullopt;
        }
        if (method == "falcon.task.waiting" && !round)
            return json::array({json{{"gid", "0000000000000001"}, {"status", "paused"}}});
        if (method == "falcon.task.get") {
            if (round == 1) return json{{"gid", "0000000000000001"}, {"status", "active"}};
            error->code = 2;
            return std::nullopt;
        }
        return json::array();
    };
    EXPECT_EQ(cache.refresh(call).size(), 1u);
    ++round;
    EXPECT_EQ(cache.refresh(call).size(), 1u);
    ++round;
    EXPECT_TRUE(cache.refresh(call).empty());
}

TEST_F(DownloadBackendTest, LegacyPartialSnapshotAndDuplicateRowsDoNotCorruptCache) {
    TaskSnapshotCache cache;
    bool fail = false;
    auto call = [&](const std::string& method, json, falcon::daemon::rpc::JsonRpcError* error)
            -> std::optional<json> {
        if (method == "falcon.task.sync") {
            error->code = -32601;
            return std::nullopt;
        }
        if (method == "falcon.task.stopped")
            return fail ? std::nullopt : std::optional<json>{json::array()};
        if (fail) return json::array();
        return json::array({json{{"gid", "0000000000000001"}, {"status", "paused"}}});
    };
    EXPECT_EQ(cache.refresh(call).size(), 1u);
    fail = true;
    EXPECT_THROW(cache.refresh(call), std::runtime_error);
    EXPECT_EQ(cache.current().size(), 1u);
}
