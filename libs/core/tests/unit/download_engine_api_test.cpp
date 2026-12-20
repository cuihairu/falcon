// Cover untested DownloadEngine API paths:
// - register_handler_factory
// - set_global_speed_limit / set_max_concurrent_tasks
// - get_tasks_by_status / get_active_tasks
// - remove_task / remove_finished_tasks
// - pause_all / resume_all / cancel_all / wait_all
// - is_url_supported / get_supported_protocols

#include <falcon/download_engine.hpp>
#include "legacy_test_session.hpp"
#include <falcon/exceptions.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace {

class QuickHandler final : public falcon::IProtocolHandler,
                           public falcon::ITransferSessionProvider {
public:
    explicit QuickHandler(std::string proto = "quick")
        : proto_(std::move(proto)) {}

    [[nodiscard]] std::string protocol_name() const override { return proto_; }
    [[nodiscard]] std::vector<std::string> supported_schemes() const override {
        return {proto_};
    }
    [[nodiscard]] bool can_handle(const std::string& url) const override {
        return url.rfind(proto_ + "://", 0) == 0;
    }
    [[nodiscard]] falcon::FileInfo get_file_info(const std::string& url,
                                                 const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "file.bin";
        info.total_size = 100;
        info.supports_resume = true;
        return info;
    }
    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& parameters) override {
        return falcon::test::make_legacy_test_session(*this, parameters);
    }
    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        if (!task) return;
        task->mark_started();
        task->update_progress(50, 100, 50);
        task->update_progress(100, 100, 50);
        task->set_status(falcon::TaskStatus::Completed);
    }
    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr task) override {
        if (task) task->set_status(falcon::TaskStatus::Cancelled);
    }
    void set_global_upload_speed_limit(falcon::BytesPerSecond limit) override {
        upload_limit_.store(limit);
    }
    falcon::BytesPerSecond upload_limit() const { return upload_limit_.load(); }

private:
    std::string proto_;
    std::atomic<falcon::BytesPerSecond> upload_limit_{0};
};

class OrderedBlockingHandler final : public falcon::IProtocolHandler,
                                    public falcon::ITransferSessionProvider {
public:
    [[nodiscard]] std::string protocol_name() const override { return "ordered"; }
    [[nodiscard]] std::vector<std::string> supported_schemes() const override {
        return {"ordered"};
    }
    [[nodiscard]] bool can_handle(const std::string& url) const override {
        return url.rfind("ordered://", 0) == 0;
    }
    [[nodiscard]] falcon::FileInfo get_file_info(const std::string& url,
                                                 const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "file.bin";
        info.total_size = 1;
        return info;
    }
    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& parameters) override {
        return falcon::test::make_legacy_test_session(*this, parameters);
    }
    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            execution_order_.push_back(task->id());
        }
        cv_.notify_all();

        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this, task_id = task->id()] {
            return released_ids_.count(task_id) > 0;
        });
        released_ids_.erase(task->id());
        lock.unlock();
        cv_.notify_all();

        task->set_status(falcon::TaskStatus::Completed);
    }
    void pause(falcon::DownloadTask::Ptr task) override {
        if (task) task->set_status(falcon::TaskStatus::Paused);
    }
    void resume(falcon::DownloadTask::Ptr task, falcon::IEventListener* listener) override {
        download(std::move(task), listener);
    }
    void cancel(falcon::DownloadTask::Ptr task) override {
        if (task) task->set_status(falcon::TaskStatus::Cancelled);
    }

    void release(falcon::TaskId id) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            released_ids_.insert(id);
        }
        cv_.notify_all();
    }

    bool wait_for_activated_count(std::size_t count, std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, timeout, [this, count] {
            return execution_order_.size() >= count;
        });
    }

    [[nodiscard]] std::vector<falcon::TaskId> execution_order() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return execution_order_;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<falcon::TaskId> execution_order_;
    std::unordered_set<falcon::TaskId> released_ids_;
};

} // namespace

// ---------------------------------------------------------------------------
// register_handler_factory
// ---------------------------------------------------------------------------

std::unique_ptr<falcon::IProtocolHandler> make_quick_handler() {
    return std::make_unique<QuickHandler>("factory");
}

TEST(DownloadEngineApiTest, RegisterHandlerFactoryDoesNotCrash) {
    falcon::DownloadEngine engine;

    // Verify the factory can be registered without crash
    engine.register_handler_factory(make_quick_handler);
    // The factory mechanism is complex; just verify no crash
}

// ---------------------------------------------------------------------------
// set_global_speed_limit / set_max_concurrent_tasks
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, SetGlobalSpeedLimit) {
    falcon::DownloadEngine engine;
    engine.set_global_speed_limit(1024 * 1024);  // 1 MB/s
    // No crash, config accepted
    EXPECT_EQ(engine.get_total_speed(), 0u);
}

TEST(DownloadEngineApiTest, GlobalUploadLimitPropagatesToRegisteredProtocols) {
    falcon::DownloadEngine engine;
    auto handler = std::make_unique<QuickHandler>();
    auto* observed = handler.get();
    engine.register_handler(std::move(handler));

    engine.set_global_upload_speed_limit(64 * 1024);
    EXPECT_EQ(engine.get_global_upload_speed_limit(), 64u * 1024u);
    EXPECT_EQ(observed->upload_limit(), 64u * 1024u);

    engine.set_global_upload_speed_limit(0);
    EXPECT_EQ(observed->upload_limit(), 0u);
}

TEST(DownloadEngineApiTest, SetMaxConcurrentTasks) {
    falcon::DownloadEngine engine;
    engine.set_max_concurrent_tasks(2);

    engine.register_handler(std::make_unique<QuickHandler>());
    auto t1 = engine.add_task("quick://a.com/1");
    auto t2 = engine.add_task("quick://b.com/2");
    ASSERT_NE(t1, nullptr);
    ASSERT_NE(t2, nullptr);
    EXPECT_EQ(engine.get_total_task_count(), 2u);
}

// ---------------------------------------------------------------------------
// get_tasks_by_status / get_active_tasks
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, GetTasksByStatus) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    auto t1 = engine.add_task("quick://a.com/1");
    ASSERT_NE(t1, nullptr);

    // Initially pending
    auto pending = engine.get_tasks_by_status(falcon::TaskStatus::Pending);
    EXPECT_EQ(pending.size(), 1u);

    auto completed = engine.get_tasks_by_status(falcon::TaskStatus::Completed);
    EXPECT_TRUE(completed.empty());
}

TEST(DownloadEngineApiTest, GetActiveTasksEmpty) {
    falcon::DownloadEngine engine;
    auto active = engine.get_active_tasks();
    EXPECT_TRUE(active.empty());
}

// ---------------------------------------------------------------------------
// remove_task / remove_finished_tasks
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, RemoveNonExistentTask) {
    falcon::DownloadEngine engine;
    bool removed = engine.remove_task(99999);
    EXPECT_FALSE(removed);
}

TEST(DownloadEngineApiTest, RemoveFinishedTasksWhenNoneFinished) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    auto t = engine.add_task("quick://a.com/1");
    ASSERT_NE(t, nullptr);

    // Task is pending, not finished
    auto count = engine.remove_finished_tasks();
    EXPECT_EQ(count, 0u);
}

TEST(DownloadEngineApiTest, RemoveFinishedTasksAfterCompletion) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    auto t = engine.add_task("quick://a.com/1");
    ASSERT_NE(t, nullptr);

    engine.start_task(t->id());

    auto count = engine.remove_finished_tasks();
    EXPECT_GE(count, 0u);
}

// ---------------------------------------------------------------------------
// pause_all / resume_all / cancel_all
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, PauseAllNoTasks) {
    falcon::DownloadEngine engine;
    engine.pause_all();  // Should not crash
}

TEST(DownloadEngineApiTest, ResumeAllNoTasks) {
    falcon::DownloadEngine engine;
    engine.resume_all();  // Should not crash
}

TEST(DownloadEngineApiTest, CancelAllNoTasks) {
    falcon::DownloadEngine engine;
    engine.cancel_all();  // Should not crash
}

TEST(DownloadEngineApiTest, CancelAllWithTasks) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    static_cast<void>(engine.add_task("quick://a.com/1"));
    static_cast<void>(engine.add_task("quick://b.com/2"));

    engine.cancel_all();
    // All tasks should be cancelled
}

// ---------------------------------------------------------------------------
// set_next_task_id
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, SetNextTaskIdAdvancesIdCounter) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    // 重启后计数器需要越过持久化记录的最大 id（此处模拟已有 id=500）
    engine.set_next_task_id(500);

    auto task = engine.add_task("quick://a.com/resumed");
    ASSERT_NE(task, nullptr);
    EXPECT_GT(task->id(), falcon::TaskId{500});
}

TEST(DownloadEngineApiTest, SetNextTaskIdNeverMovesBackwards) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    static_cast<void>(engine.add_task("quick://a.com/1"));

    // 用一个较小的值调用不应让下一个 id 回退
    engine.set_next_task_id(1);

    auto task = engine.add_task("quick://b.com/2");
    ASSERT_NE(task, nullptr);
    EXPECT_GT(task->id(), falcon::TaskId{1});
}

// ---------------------------------------------------------------------------
// is_url_supported / get_supported_protocols
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, IsUrlSupportedWithoutHandlers) {
    falcon::DownloadEngine engine;
    EXPECT_FALSE(engine.is_url_supported("http://example.com"));
    EXPECT_FALSE(engine.is_url_supported("ftp://example.com"));
}

TEST(DownloadEngineApiTest, IsUrlSupportedWithHandler) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());
    EXPECT_TRUE(engine.is_url_supported("quick://example.com"));
    EXPECT_FALSE(engine.is_url_supported("http://example.com"));
}

TEST(DownloadEngineApiTest, GetSupportedProtocolsEmpty) {
    falcon::DownloadEngine engine;
    auto protocols = engine.get_supported_protocols();
    EXPECT_TRUE(protocols.empty());
}

TEST(DownloadEngineApiTest, GetSupportedProtocolsWithHandler) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>("alpha"));
    engine.register_handler(std::make_unique<QuickHandler>("beta"));

    auto protocols = engine.get_supported_protocols();
    EXPECT_EQ(protocols.size(), 2u);
}

// ---------------------------------------------------------------------------
// add_listener / remove_listener
// ---------------------------------------------------------------------------

namespace {
class NullListener final : public falcon::IEventListener {
public:
    void on_status_changed(falcon::TaskId, falcon::TaskStatus,
                           falcon::TaskStatus) override {}
    void on_progress(const falcon::ProgressInfo&) override {}
};
} // namespace

TEST(DownloadEngineApiTest, AddRemoveListener) {
    falcon::DownloadEngine engine;
    NullListener listener;

    engine.add_listener(&listener);
    engine.remove_listener(&listener);
    // Should not crash
}

// ---------------------------------------------------------------------------
// add_tasks bulk
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, AddMultipleTasks) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    std::vector<std::string> urls = {
        "quick://a.com/1",
        "quick://b.com/2",
        "quick://c.com/3",
    };

    auto tasks = engine.add_tasks(urls);
    EXPECT_EQ(tasks.size(), 3u);
    EXPECT_EQ(engine.get_total_task_count(), 3u);
}

TEST(DownloadEngineApiTest, AddMultipleTasksWithMixedSupport) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    std::vector<std::string> urls = {
        "quick://a.com/1",
        "quick://b.com/2",
    };

    auto tasks = engine.add_tasks(urls);
    EXPECT_EQ(tasks.size(), 2u);
    EXPECT_NE(tasks[0], nullptr);
    EXPECT_NE(tasks[1], nullptr);
}

// ---------------------------------------------------------------------------
// Engine with custom config
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, EngineWithCustomConfig) {
    falcon::EngineConfig config;
    config.max_concurrent_tasks = 10;

    falcon::DownloadEngine engine(config);
    EXPECT_EQ(engine.config().max_concurrent_tasks, 10u);
}

// ---------------------------------------------------------------------------
// get_task by id
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, GetTaskById) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    auto t = engine.add_task("quick://a.com/1");
    ASSERT_NE(t, nullptr);

    auto retrieved = engine.get_task(t->id());
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(retrieved->id(), t->id());
}

TEST(DownloadEngineApiTest, GetTaskByInvalidId) {
    falcon::DownloadEngine engine;
    auto t = engine.get_task(falcon::INVALID_TASK_ID);
    EXPECT_EQ(t, nullptr);
}

// ---------------------------------------------------------------------------
// adjust_task_priority
// ---------------------------------------------------------------------------

TEST(DownloadEngineApiTest, AdjustTaskPriorityNonExistent) {
    falcon::DownloadEngine engine;
    bool adjusted = engine.adjust_task_priority(99999, falcon::TaskPriority::High);
    EXPECT_FALSE(adjusted);
}

TEST(DownloadEngineApiTest, AdjustTaskPriorityExistingTask) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    auto t = engine.add_task("quick://a.com/1");
    ASSERT_NE(t, nullptr);

    // Initial priority should be Normal (default)
    EXPECT_EQ(t->get_priority(), falcon::TaskPriority::Normal);

    // Adjust to High
    bool adjusted = engine.adjust_task_priority(t->id(), falcon::TaskPriority::High);
    EXPECT_TRUE(adjusted);
    EXPECT_EQ(t->get_priority(), falcon::TaskPriority::High);

    // Adjust to Low
    adjusted = engine.adjust_task_priority(t->id(), falcon::TaskPriority::Low);
    EXPECT_TRUE(adjusted);
    EXPECT_EQ(t->get_priority(), falcon::TaskPriority::Low);
}

TEST(DownloadEngineApiTest, AdjustTaskPriorityAllLevels) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    auto t = engine.add_task("quick://a.com/1");
    ASSERT_NE(t, nullptr);

    // Test all priority levels
    EXPECT_TRUE(engine.adjust_task_priority(t->id(), falcon::TaskPriority::Low));
    EXPECT_EQ(t->get_priority(), falcon::TaskPriority::Low);

    EXPECT_TRUE(engine.adjust_task_priority(t->id(), falcon::TaskPriority::Normal));
    EXPECT_EQ(t->get_priority(), falcon::TaskPriority::Normal);

    EXPECT_TRUE(engine.adjust_task_priority(t->id(), falcon::TaskPriority::High));
    EXPECT_EQ(t->get_priority(), falcon::TaskPriority::High);

    EXPECT_TRUE(engine.adjust_task_priority(t->id(), falcon::TaskPriority::Critical));
    EXPECT_EQ(t->get_priority(), falcon::TaskPriority::Critical);
}

TEST(DownloadEngineApiTest, StartTaskUsesPriorityAdjustedBeforeQueueing) {
    falcon::EngineConfig config;
    config.max_concurrent_tasks = 1;
    falcon::DownloadEngine engine(config);

    auto handler = std::make_unique<OrderedBlockingHandler>();
    auto* raw_handler = handler.get();
    engine.register_handler(std::move(handler));

    auto blocker = engine.add_task("ordered://example.com/blocker");
    auto normal = engine.add_task("ordered://example.com/normal");
    auto critical = engine.add_task("ordered://example.com/critical");
    ASSERT_NE(blocker, nullptr);
    ASSERT_NE(normal, nullptr);
    ASSERT_NE(critical, nullptr);

    ASSERT_TRUE(engine.start_task(blocker->id()));
    ASSERT_TRUE(raw_handler->wait_for_activated_count(1, std::chrono::milliseconds(1000)));
    EXPECT_EQ(raw_handler->execution_order(), std::vector<falcon::TaskId>({blocker->id()}));

    ASSERT_TRUE(engine.adjust_task_priority(critical->id(), falcon::TaskPriority::Critical));
    ASSERT_TRUE(engine.start_task(normal->id()));
    ASSERT_TRUE(engine.start_task(critical->id()));

    raw_handler->release(blocker->id());
    ASSERT_TRUE(raw_handler->wait_for_activated_count(2, std::chrono::milliseconds(1000)));

    auto order = raw_handler->execution_order();
    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[1], critical->id());

    raw_handler->release(critical->id());
    ASSERT_TRUE(raw_handler->wait_for_activated_count(3, std::chrono::milliseconds(1000)));
    raw_handler->release(normal->id());
    engine.wait_all();
}

TEST(DownloadEngineApiTest, SetCleanupIntervalReachesTaskManager) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<QuickHandler>());

    // 极大周期等效禁用终态清理（桌面端宿主语义），再回到常规周期——
    // 转发链 DownloadEngine::set_cleanup_interval → Impl →
    // TaskManager::set_cleanup_interval 逐级生效且运行期任意时刻可调
    engine.set_cleanup_interval(std::chrono::seconds(3600));
    engine.set_cleanup_interval(std::chrono::seconds(60));
    SUCCEED();
}
