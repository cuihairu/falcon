/**
 * @file download_service_test.cpp
 * @brief DownloadService purge_task / remove_task_to_trash 分支单测
 *
 * todo UI-DL-001：彻底删除必须绕过回收站——删成品文件 + 删任务记录，
 * 回收站无条目；常规删除仍进回收站（回归守卫）。FakeBackend 记录后端
 * 调用并回放固定快照；TrashStore 为真实实例（临时目录）。
 *
 * 同步口径：命令经 worker 线程异步执行——start(大轮询周期) 后自旋等待
 * FakeBackend 的 remove 标记，再 stop() 收线程（无 Qt 事件依赖，
 * 信号无接收者即空投递）。
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "services/download_service.hpp"
#include "services/download_backend.hpp"

#include <gtest/gtest.h>

#include <QTemporaryDir>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace rpc = falcon::daemon::rpc;
using falcon::desktop::DownloadService;

class FakeBackend : public falcon::desktop::IDownloadBackend
{
public:
    explicit FakeBackend(std::vector<rpc::TaskSnapshot> snapshots)
        : snapshots_(std::move(snapshots)) {}

    falcon::desktop::AddTaskResult add_task(const std::string&,
                                            const falcon::DownloadOptions&,
                                            bool) override {
        return {};
    }
    bool pause_task(falcon::TaskId) override { return true; }
    bool resume_task(falcon::TaskId) override { return true; }
    bool cancel_task(falcon::TaskId id) override {
        cancel_ids_.push_back(id);
        return true;
    }
    bool remove_task(falcon::TaskId id) override {
        remove_ids_.push_back(id);
        return true;
    }
    std::size_t remove_finished_tasks() override { return 0; }
    bool set_priority(falcon::TaskId, falcon::TaskPriority) override { return true; }
    void apply_global_settings(std::size_t, std::size_t, std::size_t) override {}
    std::vector<rpc::TaskSnapshot> fetch_tasks() override { return snapshots_; }
    std::optional<rpc::GlobalStats> fetch_stats() override { return std::nullopt; }

    // UI-DL-006：rename_task 透传断言（rename_error_ 非空时回放失败）
    std::string rename_task(falcon::TaskId id,
                            const std::string& new_filename) override {
        rename_calls_.emplace_back(id, new_filename);
        return rename_error_;
    }

    // UI-DL-009：move_task 透传断言
    std::string move_task(falcon::TaskId id,
                          const std::string& target_dir) override {
        move_calls_.emplace_back(id, target_dir);
        return {};
    }

    // UI-DL-011：回收站路由断言（remote_trash_ 打开即声明 daemon 形态后端）
    bool trash_available() override { return remote_trash_; }
    std::string purge_remote_task(falcon::TaskId id) override {
        remote_purge_.set_value(id);
        return "Remote deletion failed";
    }
    std::string trash_error_;
    std::string trash_task_error(falcon::TaskId id) override {
        if (!trash_error_.empty()) return trash_error_;
        return IDownloadBackend::trash_task_error(id);
    }
    bool trash_task(falcon::TaskId id) override {
        trash_task_ids_.push_back(id);
        return true;
    }
    std::vector<falcon::TrashEntry> trash_list() override {
        return remote_entries_;
    }
    std::optional<std::string> trash_restore(falcon::TaskId id) override {
        trash_restore_ids_.push_back(id);
        return remote_restore_path_;
    }
    bool trash_purge(falcon::TaskId id) override {
        trash_purge_ids_.push_back(id);
        return true;
    }
    int trash_clear() override {
        ++trash_clear_calls_;
        return trash_clear_result_;
    }

    std::vector<rpc::TaskSnapshot> snapshots_;
    std::vector<falcon::TaskId> cancel_ids_;
    std::vector<falcon::TaskId> remove_ids_;
    std::string rename_error_;
    std::vector<std::pair<falcon::TaskId, std::string>> rename_calls_;
    std::vector<std::pair<falcon::TaskId, std::string>> move_calls_;
    bool remote_trash_ = false;
    std::promise<falcon::TaskId> remote_purge_;
    std::vector<falcon::TrashEntry> remote_entries_;
    std::optional<std::string> remote_restore_path_;
    std::vector<falcon::TaskId> trash_task_ids_;
    std::vector<falcon::TaskId> trash_restore_ids_;
    std::vector<falcon::TaskId> trash_purge_ids_;
    int trash_clear_calls_ = 0;
    int trash_clear_result_ = 0;
};

rpc::TaskSnapshot make_completed(falcon::TaskId id, const std::string& output_path)
{
    rpc::TaskSnapshot snap;
    snap.id = id;
    snap.url = "https://example.invalid/a.bin";
    snap.output_path = output_path;
    snap.status = falcon::TaskStatus::Completed;
    snap.total_bytes = 7;
    snap.downloaded_bytes = 7;
    return snap;
}

bool spin_until(const std::function<bool()>& pred, int timeout_ms = 5000)
{
    const auto deadline = std::chrono::steady_clock::now()
                          + std::chrono::milliseconds(timeout_ms);
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

class DownloadServicePurgeTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(dir_.isValid());
        file_ = (dir_.path() + "/out.bin").toStdString();
        {
            std::ofstream out(file_, std::ios::binary);
            ASSERT_TRUE(out.is_open());
            out << "payload";
        }
        trash_dir_ = (dir_.path() + "/.falcon-trash").toStdString();
    }

    QTemporaryDir dir_;
    std::string file_;
    std::string trash_dir_;
};

TEST_F(DownloadServicePurgeTest, PurgeDeletesFileAndRecordWithoutTrashEntry)
{
    auto backend_impl = std::make_unique<FakeBackend>(
        std::vector<rpc::TaskSnapshot>{make_completed(42, file_)});
    FakeBackend* backend = backend_impl.get();
    DownloadService service(std::move(backend_impl), trash_dir_);
    service.start(60000); // 大轮询周期：期间仅我们的命令触发 fetch
    service.purge_task(42);
    EXPECT_TRUE(spin_until([&] { return !backend->remove_ids_.empty(); }));
    service.stop();

    // 记录已移除、成品文件已删盘、回收站无条目（todo UI-DL-001 验收）
    EXPECT_EQ(backend->remove_ids_, std::vector<falcon::TaskId>{42});
    EXPECT_FALSE(std::filesystem::exists(file_));
    EXPECT_TRUE(service.trash_list().empty());
}

TEST_F(DownloadServicePurgeTest, PurgeActiveTaskCancelsBeforeRemove)
{
    rpc::TaskSnapshot snap = make_completed(42, file_);
    snap.status = falcon::TaskStatus::Downloading;
    auto backend_impl = std::make_unique<FakeBackend>(
        std::vector<rpc::TaskSnapshot>{snap});
    FakeBackend* backend = backend_impl.get();
    DownloadService service(std::move(backend_impl), trash_dir_);
    service.start(60000);
    service.purge_task(42);
    EXPECT_TRUE(spin_until([&] { return !backend->remove_ids_.empty(); }));
    service.stop();

    EXPECT_EQ(backend->cancel_ids_, std::vector<falcon::TaskId>{42});
    EXPECT_EQ(backend->remove_ids_, std::vector<falcon::TaskId>{42});
}

TEST_F(DownloadServicePurgeTest, TrashFailureReportsBackendReason)
{
    auto backend = std::make_unique<FakeBackend>(
        std::vector<rpc::TaskSnapshot>{make_completed(42, file_)});
    backend->remote_trash_ = true;
    backend->trash_error_ = "Manifest is not writable";
    std::promise<QString> failure;
    auto result = failure.get_future();
    DownloadService service(std::move(backend), trash_dir_);
    QObject::connect(&service, &DownloadService::trash_operation_failed, &service,
                     [&](const QString& message) { failure.set_value(message); },
                     Qt::DirectConnection);
    service.start(60000);
    service.remove_task_to_trash(42);
    const auto status = result.wait_for(std::chrono::seconds(3));
    service.stop();
    ASSERT_EQ(status, std::future_status::ready);
    EXPECT_EQ(result.get(), QStringLiteral("Manifest is not writable"));
}

TEST_F(DownloadServicePurgeTest, RemotePurgeLeavesLocalFileWithSamePathUntouched)
{
    auto backend = std::make_unique<FakeBackend>(
        std::vector<rpc::TaskSnapshot>{make_completed(42, file_)});
    auto& fake = *backend;
    fake.remote_trash_ = true;
    auto request = fake.remote_purge_.get_future();
    DownloadService service(std::move(backend), trash_dir_);
    service.start(60000);
    service.purge_task(42);
    ASSERT_EQ(request.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    service.stop();

    EXPECT_EQ(request.get(), falcon::TaskId{42});
    EXPECT_TRUE(fake.remove_ids_.empty());
    EXPECT_TRUE(std::filesystem::exists(file_));
}

TEST_F(DownloadServicePurgeTest, RemoveTaskToTrashStillMovesFileToTrash)
{
    // 回归守卫：常规删除走回收站分支（不因 purge 引入而误伤）
    auto backend_impl = std::make_unique<FakeBackend>(
        std::vector<rpc::TaskSnapshot>{make_completed(42, file_)});
    FakeBackend* backend = backend_impl.get();
    DownloadService service(std::move(backend_impl), trash_dir_);
    service.start(60000);
    service.remove_task_to_trash(42);
    EXPECT_TRUE(spin_until([&] { return !backend->remove_ids_.empty(); }));
    service.stop();

    EXPECT_EQ(backend->remove_ids_, std::vector<falcon::TaskId>{42});
    EXPECT_FALSE(std::filesystem::exists(file_));
    ASSERT_EQ(service.trash_list().size(), 1u);
    EXPECT_EQ(service.trash_list()[0].id, 42u);
    EXPECT_EQ(service.trash_list()[0].status, "completed");
}

// UI-DL-006：rename_task 命令透传——文件名原样到达后端（worker 线程），
// 结果映射（ok/reason）由后端返回值决定，信号投递走 Qt 排队连接（本套件
// 无事件循环，不 asserts 信号本身）。
TEST_F(DownloadServicePurgeTest, RenameTaskForwardsNameToBackend)
{
    auto backend_impl = std::make_unique<FakeBackend>(
        std::vector<rpc::TaskSnapshot>{make_completed(42, file_)});
    FakeBackend* backend = backend_impl.get();
    DownloadService service(std::move(backend_impl), trash_dir_);
    service.start(60000);
    service.rename_task(42, "renamed.bin");
    EXPECT_TRUE(spin_until([&] { return !backend->rename_calls_.empty(); }));
    service.stop();

    ASSERT_EQ(backend->rename_calls_.size(), size_t{1});
    EXPECT_EQ(backend->rename_calls_[0].first, falcon::TaskId{42});
    EXPECT_EQ(backend->rename_calls_[0].second, "renamed.bin");
}

// UI-DL-009：move_task 命令透传——目标目录原样到达后端（worker 线程），
// 结果映射与信号投递同 rename（由后端返回值决定，Qt 排队连接投递）。
TEST_F(DownloadServicePurgeTest, MoveTaskForwardsTargetDirToBackend)
{
    auto backend_impl = std::make_unique<FakeBackend>(
        std::vector<rpc::TaskSnapshot>{make_completed(42, file_)});
    FakeBackend* backend = backend_impl.get();
    DownloadService service(std::move(backend_impl), trash_dir_);
    service.start(60000);
    service.move_task(42, dir_.path() + "/elsewhere");
    EXPECT_TRUE(spin_until([&] { return !backend->move_calls_.empty(); }));
    service.stop();

    ASSERT_EQ(backend->move_calls_.size(), size_t{1});
    EXPECT_EQ(backend->move_calls_[0].first, falcon::TaskId{42});
    EXPECT_EQ(backend->move_calls_[0].second, (dir_.path() + "/elsewhere").toStdString());
}

// UI-DL-011：daemon 形态后端（trash_available）——软删除/列表/还原/彻底
// 删除/清空全部路由到后端（远端条目，暂存区在 daemon 所在机器）；本地
// trash_store_ 路径不再参与：本地成品文件不动、本地回收站无条目。
TEST_F(DownloadServicePurgeTest, BackendTrashRoutesRemoteOperations)
{
    auto backend_impl = std::make_unique<FakeBackend>(
        std::vector<rpc::TaskSnapshot>{make_completed(42, file_)});
    FakeBackend* backend = backend_impl.get();
    backend->remote_trash_ = true;
    backend->remote_restore_path_ = file_;
    falcon::TrashEntry entry;
    entry.id = 42;
    entry.url = "https://example.invalid/a.bin";
    entry.output_path = file_;
    entry.file_name = "out.bin";
    entry.status = "completed";
    entry.file_in_trash = true;
    backend->remote_entries_.push_back(entry);

    DownloadService service(std::move(backend_impl), trash_dir_);
    service.start(60000);

    // 可用性与列表来自远端（trash_list 为 GUI 线程直读）
    EXPECT_TRUE(service.trash_available());
    ASSERT_EQ(service.trash_list().size(), 1u);
    EXPECT_EQ(service.trash_list()[0].id, 42u);

    // 软删除走远端：引擎 remove 不被调用、本地文件保持原位
    service.remove_task_to_trash(42);
    EXPECT_TRUE(spin_until([&] { return !backend->trash_task_ids_.empty(); }));
    service.stop();

    EXPECT_EQ(backend->trash_task_ids_, std::vector<falcon::TaskId>{42});
    EXPECT_TRUE(backend->remove_ids_.empty());
    EXPECT_TRUE(std::filesystem::exists(file_));

    // 还原/彻底删除/清空透传（worker 线程逐个消化）
    auto backend2 = std::make_unique<FakeBackend>(
        std::vector<rpc::TaskSnapshot>{});
    FakeBackend* remote = backend2.get();
    remote->remote_trash_ = true;
    DownloadService service2(std::move(backend2), trash_dir_);
    service2.start(60000);
    service2.trash_restore(42);
    EXPECT_TRUE(spin_until([&] { return !remote->trash_restore_ids_.empty(); }));
    service2.trash_purge(42);
    EXPECT_TRUE(spin_until([&] { return !remote->trash_purge_ids_.empty(); }));
    service2.trash_clear();
    EXPECT_TRUE(spin_until([&] { return remote->trash_clear_calls_ > 0; }));
    service2.stop();

    EXPECT_EQ(remote->trash_restore_ids_, std::vector<falcon::TaskId>{42});
    EXPECT_EQ(remote->trash_purge_ids_, std::vector<falcon::TaskId>{42});
    EXPECT_EQ(remote->trash_clear_calls_, 1);
}

class ScriptedBackend final : public FakeBackend {
public:
    explicit ScriptedBackend(std::function<std::vector<rpc::TaskSnapshot>(int)> provider)
        : FakeBackend({}), provider_(std::move(provider)) {}

    std::vector<rpc::TaskSnapshot> fetch_tasks() override {
        return provider_(++calls_);
    }

    int calls_ = 0;
private:
    std::function<std::vector<rpc::TaskSnapshot>(int)> provider_;
};

// Brief empty sampling windows from a protocol handler must not flash 0 B/s
// in the UI while the task is still actively downloading.
TEST(DownloadServiceSpeedTest, BriefZeroSamplesDoNotFlashZeroSpeed)
{
    auto backend = std::make_unique<ScriptedBackend>([](int call) {
        rpc::TaskSnapshot snap;
        snap.id = 7;
        snap.status = falcon::TaskStatus::Downloading;
        snap.speed = (call % 2 == 0) ? 0 : 1000000;
        return std::vector<rpc::TaskSnapshot>{snap};
    });
    DownloadService service(std::move(backend), {});
    std::mutex mutex;
    std::vector<std::uint64_t> speeds;
    QObject::connect(&service, &DownloadService::tasks_refreshed,
                     &service, [&](const std::vector<rpc::TaskSnapshot>& tasks) {
                         std::lock_guard<std::mutex> lock(mutex);
                         for (const auto& snap : tasks) speeds.push_back(snap.speed);
                     }, Qt::DirectConnection);
    service.start(250);
    ASSERT_TRUE(spin_until([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return speeds.size() >= 6;
    }));
    service.stop();
    std::vector<std::uint64_t> samples;
    {
        std::lock_guard<std::mutex> lock(mutex);
        samples = speeds;
    }
    ASSERT_GE(samples.size(), 6u);
    for (const auto speed : samples) {
        EXPECT_GT(speed, 0u) << "raw zero sample must not be published as 0 B/s";
    }
}

// A sustained stall still reaches 0 B/s after the hold window expires.
TEST(DownloadServiceSpeedTest, SustainedZeroSamplesDecayToZero)
{
    auto backend = std::make_unique<ScriptedBackend>([](int call) {
        rpc::TaskSnapshot snap;
        snap.id = 8;
        snap.status = falcon::TaskStatus::Downloading;
        snap.speed = call <= 2 ? 1000000 : 0;
        return std::vector<rpc::TaskSnapshot>{snap};
    });
    DownloadService service(std::move(backend), {});
    std::mutex mutex;
    std::vector<std::uint64_t> speeds;
    QObject::connect(&service, &DownloadService::tasks_refreshed,
                     &service, [&](const std::vector<rpc::TaskSnapshot>& tasks) {
                         std::lock_guard<std::mutex> lock(mutex);
                         for (const auto& snap : tasks) speeds.push_back(snap.speed);
                     }, Qt::DirectConnection);
    service.start(250);
    ASSERT_TRUE(spin_until([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return !speeds.empty() && speeds.back() == 0;
    }, 5000));
    service.stop();
    std::vector<std::uint64_t> samples;
    {
        std::lock_guard<std::mutex> lock(mutex);
        samples = speeds;
    }
    ASSERT_GE(samples.size(), 2u);
    EXPECT_GT(samples.front(), 0u);
    EXPECT_EQ(samples.back(), 0u);
}

// Paused or finished tasks must immediately show the backend's zero speed.
TEST(DownloadServiceSpeedTest, PausedTaskClearsSmoothedSpeed)
{
    auto backend = std::make_unique<ScriptedBackend>([](int call) {
        rpc::TaskSnapshot snap;
        snap.id = 9;
        snap.status = call <= 2 ? falcon::TaskStatus::Downloading
                                : falcon::TaskStatus::Paused;
        snap.speed = call <= 2 ? 1000000 : 0;
        return std::vector<rpc::TaskSnapshot>{snap};
    });
    DownloadService service(std::move(backend), {});
    std::mutex mutex;
    std::vector<std::uint64_t> speeds;
    QObject::connect(&service, &DownloadService::tasks_refreshed,
                     &service, [&](const std::vector<rpc::TaskSnapshot>& tasks) {
                         std::lock_guard<std::mutex> lock(mutex);
                         for (const auto& snap : tasks) speeds.push_back(snap.speed);
                     }, Qt::DirectConnection);
    service.start(250);
    ASSERT_TRUE(spin_until([&] {
        std::lock_guard<std::mutex> lock(mutex);
        return speeds.size() >= 4;
    }));
    service.stop();
    std::vector<std::uint64_t> samples;
    {
        std::lock_guard<std::mutex> lock(mutex);
        samples = speeds;
    }
    ASSERT_GE(samples.size(), 4u);
    EXPECT_EQ(samples.back(), 0u);
}

} // namespace
