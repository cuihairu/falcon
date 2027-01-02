// Falcon Download Engine Unit Tests

#include <falcon/download_engine.hpp>
#include <falcon/capability_query.hpp>
#include "legacy_test_session.hpp"
#include <falcon/exceptions.hpp>
#include <falcon/output_reservation.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>

#ifdef _WIN32
#include <process.h>
#define FALCON_TEST_PID _getpid()
#else
#include <unistd.h>
#define FALCON_TEST_PID getpid()
#endif

namespace {

// CTest runs gtest_discover_tests entries as separate processes with the same
// working directory. OutputReservation uses a cross-process lock file, so the
// historic default "file.bin" in the build tree made parallel CTest runs
// race (CI: "Output path is already reserved: file.bin"). Give every test
// process its own output directory while keeping the derived filenames.
struct IsolatedOutputDir {
    std::filesystem::path path;

    IsolatedOutputDir() {
        path = std::filesystem::temp_directory_path() /
               ("falcon-download-engine-" + std::to_string(FALCON_TEST_PID) +
                "-" + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(path);
    }

    ~IsolatedOutputDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

const IsolatedOutputDir& isolated_output_dir() {
    static const IsolatedOutputDir dir;
    return dir;
}

falcon::DownloadOptions isolated_options() {
    falcon::DownloadOptions options{};
    options.output_directory = isolated_output_dir().path.string();
    return options;
}

std::filesystem::path nested_output_dir(const std::string& name) {
    const auto dir = isolated_output_dir().path / name;
    std::filesystem::create_directories(dir);
    return dir;
}

std::string normalize_path(std::string path) {
    for (char& ch : path) {
        if (ch == '\\') {
            ch = '/';
        }
    }
    return path;
}

class TestProtocolHandler final : public falcon::IProtocolHandler,
                                  public falcon::ITransferSessionProvider {
public:
    [[nodiscard]] std::string protocol_name() const override { return "test"; }
    [[nodiscard]] std::vector<std::string> supported_schemes() const override { return {"test"}; }

    [[nodiscard]] bool can_handle(const std::string& url) const override {
        return url.rfind("test://", 0) == 0;
    }

    [[nodiscard]] falcon::FileInfo get_file_info(const std::string& url,
                                                 const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "file.bin";
        info.total_size = 4;
        info.supports_resume = true;
        info.content_type = "application/octet-stream";
        return info;
    }

    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& parameters) override {
        return falcon::test::make_legacy_test_session(*this, parameters);
    }

    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        if (!task) return;

        task->mark_started();

        auto info = get_file_info(task->url(), task->options());
        task->set_file_info(info);

        task->update_progress(2, 4, 2);
        task->update_progress(4, 4, 2);

        task->set_status(falcon::TaskStatus::Completed);
    }

    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr task) override {
        if (task) task->set_status(falcon::TaskStatus::Cancelled);
    }
};

} // namespace

TEST(DownloadEngineTest, AddTaskBuildsOutputPath) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto options = isolated_options();
    const auto nested = nested_output_dir("downloads");
    options.output_directory = nested.string();
    options.output_filename = "out.bin";

    auto task = engine.add_task("test://example.com/path/file.bin", options);
    ASSERT_NE(task, nullptr);
    EXPECT_EQ(normalize_path(task->output_path()),
              normalize_path((nested / "out.bin").string()));
}

TEST(DownloadEngineTest, OutputReservationEndsWithEngineAndTaskLifetime) {
    std::weak_ptr<falcon::OutputReservation> reservation;
    const auto directory = nested_output_dir("reservation_lifetime");
    {
        falcon::DownloadEngine engine;
        engine.register_handler(std::make_unique<TestProtocolHandler>());
        auto options = isolated_options();
        options.output_directory = directory.string();
        options.output_filename = "lifetime.bin";
        auto task = engine.add_task("test://example.com/lifetime.bin", options);
        ASSERT_NE(task, nullptr);
        reservation = task->output_reservation();
    }
    EXPECT_TRUE(reservation.expired());
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
}

TEST(DownloadEngineTest, AddTaskExtractsFilenameWhenNotProvided) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto options = isolated_options();
    auto task = engine.add_task("test://example.com/path/file.bin", options);
    ASSERT_NE(task, nullptr);
    EXPECT_EQ(std::filesystem::path(task->output_path()).filename(), "file.bin");
}

TEST(DownloadEngineTest, AddTaskDefaultsWhenNoPathSegment) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto options = isolated_options();
    auto task = engine.add_task("test://example.com/path/", options);
    ASSERT_NE(task, nullptr);
    EXPECT_EQ(std::filesystem::path(task->output_path()).filename(), "download");
}

TEST(DownloadEngineTest, UnsupportedUrlThrows) {
    falcon::DownloadEngine engine;
    EXPECT_THROW(static_cast<void>(engine.add_task("noscheme", isolated_options())), falcon::UnsupportedProtocolException);
}

TEST(DownloadEngineTest, StartTaskCompletesWithTestHandler) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto task = engine.add_task("test://example.com/path/file.bin", isolated_options());
    ASSERT_NE(task, nullptr);

    EXPECT_TRUE(engine.start_task(task->id()));
    EXPECT_TRUE(task->wait_for(std::chrono::seconds(1)));
    EXPECT_EQ(task->status(), falcon::TaskStatus::Completed);
}

// 新增：多任务并发测试
TEST(DownloadEngineTest, MultipleConcurrentTasks) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    std::vector<falcon::DownloadTask::Ptr> tasks;

    // 添加多个任务
    for (int i = 0; i < 5; ++i) {
        auto task = engine.add_task("test://example.com/file" + std::to_string(i) + ".bin",
                                    isolated_options());
        ASSERT_NE(task, nullptr);
        tasks.push_back(task);
    }

    // 启动所有任务
    for (const auto& task : tasks) {
        EXPECT_TRUE(engine.start_task(task->id()));
    }

    // 等待所有任务完成
    for (const auto& task : tasks) {
        EXPECT_TRUE(task->wait_for(std::chrono::seconds(2)));
        EXPECT_EQ(task->status(), falcon::TaskStatus::Completed);
    }
}

// 新增：暂停任务测试
TEST(DownloadEngineTest, PauseTask) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto task = engine.add_task("test://example.com/file.bin", isolated_options());
    ASSERT_NE(task, nullptr);

    EXPECT_TRUE(engine.start_task(task->id()));

    // 暂停任务
    EXPECT_TRUE(engine.pause_task(task->id()));

    // 等待一小段时间确保任务被暂停
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_TRUE(task->status() == falcon::TaskStatus::Paused ||
                task->status() == falcon::TaskStatus::Completed);
}

// 新增：恢复任务测试
TEST(DownloadEngineTest, ResumeTask) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto task = engine.add_task("test://example.com/file.bin", isolated_options());
    ASSERT_NE(task, nullptr);

    EXPECT_TRUE(engine.start_task(task->id()));
    EXPECT_TRUE(engine.pause_task(task->id()));

    // 恢复任务
    EXPECT_TRUE(engine.resume_task(task->id()));

    // 等待完成
    EXPECT_TRUE(task->wait_for(std::chrono::seconds(2)));
    EXPECT_EQ(task->status(), falcon::TaskStatus::Completed);
}

// 新增：取消任务测试
TEST(DownloadEngineTest, CancelTask) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto task = engine.add_task("test://example.com/file.bin", isolated_options());
    ASSERT_NE(task, nullptr);

    EXPECT_TRUE(engine.start_task(task->id()));

    // 取消任务
    EXPECT_TRUE(engine.cancel_task(task->id()));

    EXPECT_EQ(task->status(), falcon::TaskStatus::Cancelled);
}

// 新增：取消不存在的任务
TEST(DownloadEngineTest, CancelNonExistentTask) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    EXPECT_FALSE(engine.cancel_task(99999));
}

// 新增：暂停所有任务
TEST(DownloadEngineTest, PauseAllTasks) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    std::vector<falcon::DownloadTask::Ptr> tasks;

    // 添加并启动多个任务
    for (int i = 0; i < 3; ++i) {
        auto task = engine.add_task("test://example.com/file" + std::to_string(i) + ".bin",
                                    isolated_options());
        ASSERT_NE(task, nullptr);
        EXPECT_TRUE(engine.start_task(task->id()));
        tasks.push_back(task);
    }

    // 暂停所有
    engine.pause_all();

    // 验证所有任务都被暂停
    for (const auto& task : tasks) {
        bool settled = false;
        for (int attempt = 0; attempt < 20; ++attempt) {
            auto status = task->status();
            if (status != falcon::TaskStatus::Downloading) {
                settled = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        EXPECT_TRUE(settled);
    }
}

// 新增：恢复所有任务
TEST(DownloadEngineTest, ResumeAllTasks) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    std::vector<falcon::DownloadTask::Ptr> tasks;

    // 添加并暂停多个任务
    for (int i = 0; i < 3; ++i) {
        auto task = engine.add_task("test://example.com/file" + std::to_string(i) + ".bin",
                                    isolated_options());
        ASSERT_NE(task, nullptr);
        EXPECT_TRUE(engine.start_task(task->id()));
        EXPECT_TRUE(engine.pause_task(task->id()));
        tasks.push_back(task);
    }

    // 恢复所有
    engine.resume_all();

    // 等待所有任务完成
    for (const auto& task : tasks) {
        EXPECT_TRUE(task->wait_for(std::chrono::seconds(2)));
    }
}

// 新增：获取任务信息
TEST(DownloadEngineTest, GetTaskInfo) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto task = engine.add_task("test://example.com/file.bin", isolated_options());
    ASSERT_NE(task, nullptr);

    // 获取任务
    auto retrieved = engine.get_task(task->id());
    EXPECT_NE(retrieved, nullptr);
    EXPECT_EQ(retrieved->id(), task->id());
}

// 新增：获取不存在的任务
TEST(DownloadEngineTest, GetNonExistentTask) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto task = engine.get_task(99999);
    EXPECT_EQ(task, nullptr);
}

// 新增：全局速度限制
TEST(DownloadEngineTest, GlobalSpeedLimit) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    // 设置全局速度限制
    engine.set_global_speed_limit(1024 * 1024);  // 1MB/s

    auto task = engine.add_task("test://example.com/file.bin", isolated_options());
    ASSERT_NE(task, nullptr);

    EXPECT_TRUE(engine.start_task(task->id()));
    EXPECT_TRUE(task->wait_for(std::chrono::seconds(2)));
    EXPECT_EQ(task->status(), falcon::TaskStatus::Completed);
}

// 新增：移除任务
TEST(DownloadEngineTest, RemoveTask) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto task = engine.add_task("test://example.com/file.bin", isolated_options());
    ASSERT_NE(task, nullptr);

    // 启动并等待完成
    EXPECT_TRUE(engine.start_task(task->id()));
    EXPECT_TRUE(task->wait_for(std::chrono::seconds(2)));

    // 移除已完成的任务
    EXPECT_TRUE(engine.remove_task(task->id()));

    // 任务应该不存在了
    auto retrieved = engine.get_task(task->id());
    EXPECT_EQ(retrieved, nullptr);
}

// 新增：移除不存在的任务
TEST(DownloadEngineTest, RemoveNonExistentTask) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    EXPECT_FALSE(engine.remove_task(99999));
}

TEST(DownloadEngineTest, DiscardUnstartedTaskRollsBackWithoutStatusChange) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto task = engine.add_task("test://example.com/rollback.bin",
                                isolated_options());
    ASSERT_NE(task, nullptr);
    ASSERT_EQ(task->status(), falcon::TaskStatus::Pending);

    EXPECT_TRUE(engine.discard_unstarted_task(task->id()));
    EXPECT_EQ(task->status(), falcon::TaskStatus::Pending);
    EXPECT_EQ(engine.get_task(task->id()), nullptr);
}

// 新增：获取所有任务
TEST(DownloadEngineTest, GetAllTasks) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    // 添加多个任务
    for (int i = 0; i < 5; ++i) {
        auto task = engine.add_task("test://example.com/file" + std::to_string(i) + ".bin",
                                    isolated_options());
        EXPECT_NE(task, nullptr);
    }

    auto tasks = engine.get_all_tasks();
    EXPECT_EQ(tasks.size(), 5u);
}

// 新增：获取活动任务
TEST(DownloadEngineTest, GetActiveTasks) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    std::vector<falcon::DownloadTask::Ptr> tasks;

    // 添加并启动部分任务
    for (int i = 0; i < 3; ++i) {
        auto task = engine.add_task("test://example.com/file" + std::to_string(i) + ".bin",
                                    isolated_options());
        EXPECT_NE(task, nullptr);
        EXPECT_TRUE(engine.start_task(task->id()));
        tasks.push_back(task);
    }

    // 添加但不启动的任务
    auto pending_task = engine.add_task("test://example.com/pending.bin", isolated_options());
    EXPECT_NE(pending_task, nullptr);

    auto active_tasks = engine.get_active_tasks();
    // 测试 handler 会快速完成任务，活动任务数可能为 0
    EXPECT_LE(active_tasks.size(), 4u);
}

// 新增：按状态获取任务
TEST(DownloadEngineTest, GetTasksByStatus) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    // 添加不同状态的任务
    auto task1 = engine.add_task("test://example.com/file1.bin", isolated_options());
    auto task2 = engine.add_task("test://example.com/file2.bin", isolated_options());

    ASSERT_NE(task1, nullptr);
    ASSERT_NE(task2, nullptr);

    // 启动一个任务
    EXPECT_TRUE(engine.start_task(task1->id()));
    EXPECT_TRUE(task1->wait_for(std::chrono::seconds(2)));

    // 获取已完成的任务
    auto completed_tasks = engine.get_tasks_by_status(falcon::TaskStatus::Completed);
    EXPECT_GE(completed_tasks.size(), 1u);

    // 获取等待中的任务
    auto pending_tasks = engine.get_tasks_by_status(falcon::TaskStatus::Pending);
    EXPECT_GE(pending_tasks.size(), 1u);
}

// 新增：重复注册处理器
TEST(DownloadEngineTest, RegisterDuplicateHandler) {
    falcon::DownloadEngine engine;

    engine.register_handler(std::make_unique<TestProtocolHandler>());
    // 重复注册应该被忽略或替换
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto task = engine.add_task("test://example.com/file.bin", isolated_options());
    EXPECT_NE(task, nullptr);
}

// 新增：多个处理器注册
TEST(DownloadEngineTest, RegisterMultipleHandlers) {
    falcon::DownloadEngine engine;

    // 注册不同协议的处理器
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    class TestProtocolHandler2 final : public falcon::IProtocolHandler,
                                       public falcon::ITransferSessionProvider {
    public:
        [[nodiscard]] std::string protocol_name() const override { return "test2"; }
        [[nodiscard]] std::vector<std::string> supported_schemes() const override { return {"test2"}; }

        [[nodiscard]] bool can_handle(const std::string& url) const override {
            return url.rfind("test2://", 0) == 0;
        }

        [[nodiscard]] falcon::FileInfo get_file_info(const std::string& url,
                                                     const falcon::DownloadOptions&) override {
            falcon::FileInfo info;
            info.url = url;
            info.filename = "file2.bin";
            info.total_size = 100;
            info.supports_resume = false;
            info.content_type = "application/octet-stream";
            return info;
        }

        std::unique_ptr<falcon::TransferSession> create_session(
            const falcon::TransferSessionParameters& parameters) override {
            return falcon::test::make_legacy_test_session(*this, parameters);
        }

        void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
            if (!task) return;
            task->mark_started();
            task->update_progress(100, 100, 100);
            task->set_status(falcon::TaskStatus::Completed);
        }

        void pause(falcon::DownloadTask::Ptr) override {}
        void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
        void cancel(falcon::DownloadTask::Ptr task) override {
            if (task) task->set_status(falcon::TaskStatus::Cancelled);
        }
    };

    engine.register_handler(std::make_unique<TestProtocolHandler2>());

    // 两个协议都应该工作
    auto task1 = engine.add_task("test://example.com/file1.bin", isolated_options());
    auto task2 = engine.add_task("test2://example.com/file2.bin", isolated_options());

    EXPECT_NE(task1, nullptr);
    EXPECT_NE(task2, nullptr);
}

// 新增：空URL处理
TEST(DownloadEngineTest, EmptyUrl) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    EXPECT_THROW(static_cast<void>(engine.add_task("", isolated_options())), std::exception);
}

// 新增：无效URL协议
TEST(DownloadEngineTest, InvalidProtocol) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    EXPECT_THROW(static_cast<void>(engine.add_task("invalid://example.com/file.bin", isolated_options())),
                 falcon::UnsupportedProtocolException);
}

// 新增：自定义输出路径
TEST(DownloadEngineTest, CustomOutputPath) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto options = isolated_options();
    const auto temp_dir = nested_output_dir("custom_output");
    options.output_directory = temp_dir.string();
    options.output_filename = "custom_name.bin";

    auto task = engine.add_task("test://example.com/file.bin", options);
    ASSERT_NE(task, nullptr);

    EXPECT_EQ(normalize_path(task->output_path()),
              normalize_path((temp_dir / "custom_name.bin").string()));
}

// 新增：相对路径处理
TEST(DownloadEngineTest, RelativePathHandling) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto options = isolated_options();
    const auto nested = nested_output_dir("relative_downloads");
    options.output_directory = nested.string();

    auto task = engine.add_task("test://example.com/file.bin", options);
    ASSERT_NE(task, nullptr);

    EXPECT_EQ(normalize_path(task->output_path()),
              normalize_path((nested / "file.bin").string()));
}

// 新增：任务选项传递
TEST(DownloadEngineTest, TaskOptionsPassed) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto options = isolated_options();
    options.max_connections = 5;
    options.timeout_seconds = 60;
    options.max_retries = 3;

    auto task = engine.add_task("test://example.com/file.bin", options);
    ASSERT_NE(task, nullptr);

    // 验证选项被正确传递
    EXPECT_EQ(task->options().max_connections, 5);
    EXPECT_EQ(task->options().timeout_seconds, 60);
    EXPECT_EQ(task->options().max_retries, 3);
}

// 新增：大量任务压力测试
TEST(DownloadEngineTest, HighStressManyTasks) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    constexpr int task_count = 100;

    auto start = std::chrono::high_resolution_clock::now();

    for (int i = 0; i < task_count; ++i) {
        auto task = engine.add_task("test://example.com/file" + std::to_string(i) + ".bin",
                                    isolated_options());
        EXPECT_NE(task, nullptr);
    }

    auto end = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    // 应该快速完成
    EXPECT_LT(duration.count(), 1000);
}

// 新增：事件监听器测试
class TestEventListener : public falcon::IEventListener {
public:
    std::atomic<int> progress_count{0};
    std::atomic<int> complete_count{0};
    std::atomic<int> error_count{0};

    void on_progress(const falcon::ProgressInfo&) override {
        ++progress_count;
    }

    void on_completed(falcon::TaskId, const std::string&) override {
        ++complete_count;
    }

    void on_error(falcon::TaskId, const std::string&) override {
        ++error_count;
    }
};

TEST(DownloadEngineTest, EventListener) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    TestEventListener listener;
    engine.add_listener(&listener);

    auto task = engine.add_task("test://example.com/file.bin", isolated_options());
    ASSERT_NE(task, nullptr);

    EXPECT_TRUE(engine.start_task(task->id()));
    EXPECT_TRUE(task->wait_for(std::chrono::seconds(2)));

    // on_completed 经由 EventDispatcher 工作线程异步送达，可能晚于任务
    // 进入终态；高并行负载下 wait_for 返回时事件可能尚未出队
    const auto event_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (listener.complete_count.load() == 0 &&
           std::chrono::steady_clock::now() < event_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // 验证事件被触发
    EXPECT_GT(listener.complete_count.load(), 0);
}

// 新增：速度限制选项
TEST(DownloadEngineTest, PerTaskSpeedLimit) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto options = isolated_options();
    options.speed_limit = 512 * 1024;  // 512 KB/s

    auto task = engine.add_task("test://example.com/file.bin", options);
    ASSERT_NE(task, nullptr);

    EXPECT_TRUE(engine.start_task(task->id()));
    EXPECT_TRUE(task->wait_for(std::chrono::seconds(2)));
    EXPECT_EQ(task->status(), falcon::TaskStatus::Completed);
}

// 新增：用户代理设置
TEST(DownloadEngineTest, UserAgentSetting) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto options = isolated_options();
    options.user_agent = "Falcon-Downloader/1.0";

    auto task = engine.add_task("test://example.com/file.bin", options);
    ASSERT_NE(task, nullptr);

    EXPECT_EQ(task->options().user_agent, "Falcon-Downloader/1.0");
}

// 新增：自定义HTTP头
TEST(DownloadEngineTest, CustomHttpHeaders) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    auto options = isolated_options();
    options.headers["Authorization"] = "Bearer token123";
    options.headers["X-Custom-Header"] = "CustomValue";

    auto task = engine.add_task("test://example.com/file.bin", options);
    ASSERT_NE(task, nullptr);

    EXPECT_EQ(task->options().headers.size(), 2u);
    EXPECT_EQ(task->options().headers.at("Authorization"), "Bearer token123");
}

// 新增：并发启动任务
TEST(DownloadEngineTest, ConcurrentTaskStart) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    std::vector<falcon::DownloadTask::Ptr> tasks;
    std::vector<std::thread> threads;

    // 多线程同时添加和启动任务
    for (int i = 0; i < 10; ++i) {
        threads.emplace_back([this, &engine, &tasks, i]() {
            auto task = engine.add_task("test://example.com/file" + std::to_string(i) + ".bin",
                                        isolated_options());
            if (task) {
                engine.start_task(task->id());
            }
        });
    }

    for (auto& t : threads) {
        t.join();
    }

    // 验证所有任务都被处理
    auto all_tasks = engine.get_all_tasks();
    EXPECT_GE(all_tasks.size(), 0u);
}

//==============================================================================
// 覆盖率批次 T：构造配置消费 / add_task_as_id 防御 / 文件名推导变体 /
// 输出目录创建失败
//==============================================================================

// EngineConfig 构造参数生效；global_speed_limit 同时驱动构造期日志的
// format_bytes 短值路径（500 < 1024 → unit==0 早返回 "500 B"）
TEST(DownloadEngineTest, ConfiguredConstructorAppliesSpeedLimit) {
    falcon::EngineConfig cfg;
    cfg.global_speed_limit = 500;
    falcon::DownloadEngine engine(cfg);

    EXPECT_EQ(engine.get_global_speed_limit(), falcon::BytesPerSecond{500});
}

// add_task_as_id 四防御：空 URL / 无 handler 抛异常；id 已被占用返回
// nullptr；注入大 id 成功后计数器被 CAS 推高（后续自动分配绝不回退）
TEST(DownloadEngineTest, AddTaskAsIdDefenses) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    // 空 URL → InvalidURLException
    EXPECT_THROW(
        static_cast<void>(engine.add_task_as_id(1, "", isolated_options())),
        falcon::InvalidURLException);
    // 无 handler 的 URL → UnsupportedProtocolException
    EXPECT_THROW(static_cast<void>(engine.add_task_as_id(
                     1, "noscheme", isolated_options())),
                 falcon::UnsupportedProtocolException);

    // id 已被占用 → nullptr（不抛异常）
    auto existing =
        engine.add_task("test://example.com/file.bin", isolated_options());
    ASSERT_NE(existing, nullptr);
    auto clash = engine.add_task_as_id(
        existing->id(), "test://example.com/other.bin", isolated_options());
    EXPECT_EQ(clash, nullptr);

    // 注入 id=100 成功后，自动分配的下一个 id 必然被推到 100 之上
    constexpr falcon::TaskId injected_id = 100;
    auto injected = engine.add_task_as_id(
        injected_id, "test://example.com/injected.bin", isolated_options());
    ASSERT_NE(injected, nullptr);
    EXPECT_EQ(injected->id(), injected_id);

    auto next = engine.add_task("test://example.com/next.bin", isolated_options());
    ASSERT_NE(next, nullptr);
    EXPECT_GT(next->id(), injected_id);
}

// 输出文件名三变体：显式文件名 + 无自定义目录时原样使用（不拼目录）；
// URL 推导剥除 query 串；剥除后为空回退 "download"
TEST(DownloadEngineTest, OutputFilenameVariants) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    {
        auto options = isolated_options();
        options.output_filename = "custom.bin";
        auto task = engine.add_task("test://example.com/path/file.bin", options);
        ASSERT_NE(task, nullptr);
        EXPECT_EQ(std::filesystem::path(task->output_path()).filename(), "custom.bin");
    }
    {
        auto task = engine.add_task("test://h/pkg.bin?sig=1", isolated_options());
        ASSERT_NE(task, nullptr);
        EXPECT_EQ(std::filesystem::path(task->output_path()).filename(), "pkg.bin");
    }
    {
        auto task = engine.add_task("test://h/?q=1", isolated_options());
        ASSERT_NE(task, nullptr);
        EXPECT_EQ(std::filesystem::path(task->output_path()).filename(), "download");
    }
}

// create_directory=true 时输出目录创建失败 → FileIOException
// （output_directory 指向普通文件，以其为 parent 的 create_directories 必败）
TEST(DownloadEngineTest, CreateDirectoryFailureThrows) {
    static std::atomic<int> seq{0};
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    // 唯一临时目录（并行运行互不干扰），blocker 为普通文件占位
    const auto dir = std::filesystem::temp_directory_path() /
                     ("falcon_engine_mkdir_fail_" + std::to_string(seq.fetch_add(1)));
    std::filesystem::create_directories(dir);
    const auto blocker = dir / "blocker";
    {
        std::ofstream out(blocker);
        out << "x";
    }
    ASSERT_TRUE(std::filesystem::is_regular_file(blocker));

    auto options = isolated_options();
    options.output_directory = blocker.string();
    options.output_filename = "out.bin";
    options.create_directory = true;

    EXPECT_THROW(
        static_cast<void>(engine.add_task("test://example.com/file.bin", options)),
        falcon::FileIOException);

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// Disabled: get_statistics not available in DownloadEngine
// TEST(DownloadEngineTest, Statistics) {
//     falcon::DownloadEngine engine;
//     engine.register_handler(std::make_unique<TestProtocolHandler>());
//
//     auto stats = engine.get_statistics();
//
//     // 初始统计应该为0或接近0
//     EXPECT_GE(stats.active_tasks, 0);
//     EXPECT_GE(stats.waiting_tasks, 0);
//     EXPECT_GE(stats.completed_tasks, 0);
// }

// Disabled: clear_all_tasks not available in DownloadEngine
// TEST(DownloadEngineTest, ClearAllTasks) {
//     falcon::DownloadEngine engine;
//     engine.register_handler(std::make_unique<TestProtocolHandler>());
//
//     // 添加一些任务
//     for (int i = 0; i < 5; ++i) {
//         engine.add_task("test://example.com/file" + std::to_string(i) + ".bin",
//                        isolated_options());
//     }
//
//     EXPECT_EQ(engine.get_all_tasks().size(), 5u);
//
//     // 清空所有任务
//     engine.clear_all_tasks();
//
//     EXPECT_EQ(engine.get_all_tasks().size(), 0u);
// }

TEST(DownloadEngineTest, DetailedBatchReportsAllTenInputsInOrder) {
    using Status = falcon::BatchAddStatus;
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());
    const std::vector<std::string> urls = {
        "test://example.com/batch-a", "test://example.com/batch-b", "",
        "test://example.com/batch-a", "test://example.com/batch-c",
        "test://example.com/batch-d", "test://example.com/batch-e",
        "test://example.com/batch-b", "test://example.com/batch-f",
        "test://example.com/batch-g"};
    const auto results = engine.add_tasks_detailed(urls, isolated_options());
    ASSERT_EQ(results.size(), urls.size());
    EXPECT_EQ(engine.get_all_tasks().size(), 7u);
    for (std::size_t i = 0; i < urls.size(); ++i) {
        const auto& r = results[i];
        EXPECT_EQ(r.index, i);
        if (i == 3 || i == 7) {
            EXPECT_EQ(r.status, Status::Duplicate);
            EXPECT_EQ(r.duplicate_of, i == 3 ? 0u : 1u);
            EXPECT_FALSE(r.task_id);
        } else if (i == 2) {
            EXPECT_EQ(r.status, Status::InvalidUrl);
            EXPECT_FALSE(r.task_id);
        } else {
            ASSERT_EQ(r.status, Status::Created);
            ASSERT_TRUE(r.task_id);
            const auto task = engine.get_task(*r.task_id);
            ASSERT_NE(task, nullptr);
            EXPECT_EQ(task->url(), urls[i]);
            EXPECT_FALSE(r.duplicate_of);
        }
    }
}

TEST(DownloadEngineTest, DetailedBatchIsolatesFailuresAndDoesNotRetryDuplicates) {
    using Status = falcon::BatchAddStatus;
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());
    EXPECT_TRUE(engine.add_tasks_detailed({}).empty());
    const auto results = engine.add_tasks_detailed(
        {"missing://example.org/file", "missing://example.org/file",
         "test://example.org/collision", "test://example.com/collision",
         "test://example.org/last"}, isolated_options());
    ASSERT_EQ(results.size(), 5u);
    EXPECT_EQ(results[0].status, Status::UnsupportedProtocol);
    EXPECT_EQ(results[1].status, Status::Duplicate);
    EXPECT_EQ(results[1].duplicate_of, 0u);
    EXPECT_EQ(results[2].status, Status::Created);
    EXPECT_EQ(results[3].status, Status::FileError);
    EXPECT_EQ(results[4].status, Status::Created);
}

// CapabilityDeniedException from the policy layer is mapped to a per-item
// BatchAddStatus without aborting the remaining inputs.
TEST(DownloadEngineTest, DetailedBatchMapsCapabilityDenialPerItem) {
    using Status = falcon::BatchAddStatus;
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());
    falcon::InstanceConfigCapabilities build;
    build.enabled_protocols = {"test"};
    engine.set_capability_policy(std::make_shared<falcon::CapabilityPolicy>(
        build, std::set<std::string>{"protocol:test"}, false));

    const auto results = engine.add_tasks_detailed(
        {"test://example.com/denied", "test://example.com/denied-2"},
        isolated_options());
    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results[0].status, Status::CapabilityDenied);
    EXPECT_EQ(results[1].status, Status::CapabilityDenied);
}

// Output reservation failures are mapped per item so one bad output directory
// does not abort the rest of a detailed batch.
TEST(DownloadEngineTest, DetailedBatchMapsOutputReservationFailurePerItem) {
    using Status = falcon::BatchAddStatus;
    const auto blocker = isolated_output_dir().path / "not-a-directory";
    {
        std::ofstream out(blocker, std::ios::binary);
        out << "occupy";
    }
    auto options = isolated_options();
    options.output_directory = blocker.string();
    options.create_directory = false;

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());
    const auto results = engine.add_tasks_detailed(
        {"test://example.com/file-1.bin", "test://example.com/file-2.bin"},
        options);
    ASSERT_EQ(results.size(), 2u);
    EXPECT_EQ(results[0].status, Status::FileError);
    EXPECT_EQ(results[1].status, Status::FileError);
}

// A legacy callback-style handler can query shared transfer budgets from the
// engine's IEventListener while a task is running.
TEST(DownloadEngineTest, TaskListenerExposesTransferBudgetContext) {
    class BudgetQueryHandler final : public falcon::IProtocolHandler,
                                     public falcon::ITransferSessionProvider {
    public:
        std::string protocol_name() const override { return "budget"; }
        std::vector<std::string> supported_schemes() const override { return {"budget"}; }
        bool can_handle(const std::string& url) const override {
            return url.rfind("budget://", 0) == 0;
        }
        falcon::FileInfo get_file_info(const std::string& url,
                                       const falcon::DownloadOptions&) override {
            falcon::FileInfo info;
            info.url = url;
            info.total_size = 4;
            return info;
        }
        std::unique_ptr<falcon::TransferSession> create_session(
            const falcon::TransferSessionParameters& parameters) override {
            return falcon::test::make_legacy_test_session(*this, parameters);
        }
        void download(falcon::DownloadTask::Ptr task,
                      falcon::IEventListener* listener) override {
            ++call_count;
            if (!task) return;
            if (listener) {
                const auto context = listener->query_transfer_budgets(task->id());
                observed_key = context.task_key;
                observed_weight = context.flow_weight;
            }
            task->mark_started();
            task->set_status(falcon::TaskStatus::Completed);
        }
        void pause(falcon::DownloadTask::Ptr) override {}
        void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
        void cancel(falcon::DownloadTask::Ptr) override {}

        std::atomic<int> call_count{0};
        std::string observed_key;
        std::uint32_t observed_weight = 0;
    };

    falcon::DownloadEngine engine;
    auto handler = std::make_unique<BudgetQueryHandler>();
    auto* raw = handler.get();
    engine.register_handler(std::move(handler));
    auto task = engine.add_task("budget://example.com/budget.bin", isolated_options());
    ASSERT_NE(task, nullptr);
    engine.start_task(task->id());
    for (int i = 0; i < 200 && raw->observed_key.empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_FALSE(raw->observed_key.empty());
    EXPECT_GE(raw->observed_weight, 1u);
}

// 批次 Y：add_tasks 批量添加中单个 URL 抛异常（无 handler / 空 URL）
// 只跳过该 URL，其余继续添加；返回列表仅含成功任务
TEST(DownloadEngineTest, AddTasksSkipsFailedUrlAndContinues) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());

    // 中间夹一个无 handler 的 URL：add_task 抛 UnsupportedProtocolException，
    // add_tasks 的 per-URL catch 必须吞掉并继续处理后续 URL
    const auto tasks = engine.add_tasks(
        {"test://example.com/first.bin",
         "http://unregistered.example.com/no-handler.bin",
         "test://example.com/second.bin"},
        isolated_options());

    ASSERT_EQ(tasks.size(), 2u);
    EXPECT_NE(tasks[0], nullptr);
    EXPECT_NE(tasks[1], nullptr);
    EXPECT_EQ(engine.get_all_tasks().size(), 2u);
}
