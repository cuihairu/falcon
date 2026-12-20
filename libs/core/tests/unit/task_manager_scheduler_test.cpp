#include <falcon/task_manager.hpp>
#include <falcon/event_dispatcher.hpp>
#include <falcon/protocol_handler.hpp>
#include "legacy_test_session.hpp"

#include <gtest/gtest.h>

#include <condition_variable>
#include <mutex>
#include <unordered_map>

namespace falcon::test {
namespace {

class OrderedHandler final : public IProtocolHandler,
                             public ITransferSessionProvider {
public:
    std::string protocol_name() const override { return "scheduler-test"; }
    std::vector<std::string> supported_schemes() const override { return {"test"}; }
    bool can_handle(const std::string& url) const override { return url.rfind("test:", 0) == 0; }
    FileInfo get_file_info(const std::string& url, const DownloadOptions&) override {
        FileInfo info;
        info.url = url;
        info.filename = "scheduler-test.bin";
        info.total_size = 1;
        return info;
    }

    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        return make_legacy_test_session(*this, parameters);
    }

    void download(DownloadTask::Ptr task, IEventListener*) override {
        {
            std::unique_lock lock(mutex_);
            ++calls_[task->id()];
            order_.push_back(task->id());
            cv_.notify_all();
            if (task->id() == first_id_) cv_.wait(lock, [this] { return release_first_; });
        }
        task->set_status(TaskStatus::Completed);
    }

    void pause(DownloadTask::Ptr task) override { task->set_status(TaskStatus::Paused); }
    void resume(DownloadTask::Ptr task, IEventListener* listener) override {
        download(std::move(task), listener);
    }
    void cancel(DownloadTask::Ptr task) override { task->set_status(TaskStatus::Cancelled); }

    bool wait_for_call_count(std::size_t count) {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, std::chrono::seconds(3), [this, count] {
            return order_.size() >= count;
        });
    }

    void release_first() {
        {
            std::lock_guard lock(mutex_);
            release_first_ = true;
        }
        cv_.notify_all();
    }

    std::vector<TaskId> order() const {
        std::lock_guard lock(mutex_);
        return order_;
    }

    std::size_t call_count(TaskId id) const {
        std::lock_guard lock(mutex_);
        auto it = calls_.find(id);
        return it == calls_.end() ? 0 : it->second;
    }

    static constexpr TaskId first_id_ = 1;

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<TaskId> order_;
    std::unordered_map<TaskId, std::size_t> calls_;
    bool release_first_ = false;
};

TEST(TaskManagerSchedulerTest, PriorityCancellationAndSingleDispatch) {
    TaskManagerConfig config;
    config.max_concurrent_tasks = 1;
    config.cleanup_interval = std::chrono::seconds(0);
    EventDispatcher dispatcher;
    TaskManager manager(config, &dispatcher);
    auto handler = std::make_shared<OrderedHandler>();
    manager.start();

    auto make_task = [&handler](TaskId id) {
        auto task = std::make_shared<DownloadTask>(id, "test://" + std::to_string(id), DownloadOptions{});
        task->set_handler(handler);
        return task;
    };

    auto first = make_task(1);
    auto low = make_task(2);
    auto high = make_task(3);
    auto normal = make_task(4);
    ASSERT_NE(manager.add_task(first), INVALID_TASK_ID);
    ASSERT_NE(manager.add_task(low, TaskPriority::Low), INVALID_TASK_ID);
    ASSERT_NE(manager.add_task(high, TaskPriority::Critical), INVALID_TASK_ID);
    ASSERT_NE(manager.add_task(normal, TaskPriority::Normal), INVALID_TASK_ID);
    ASSERT_TRUE(manager.start_task(first->id()));
    ASSERT_TRUE(handler->wait_for_call_count(1));
    ASSERT_TRUE(manager.start_task(low->id()));
    ASSERT_TRUE(manager.start_task(high->id()));
    ASSERT_TRUE(manager.start_task(normal->id()));
    ASSERT_TRUE(manager.cancel_task(low->id()));

    handler->release_first();
    ASSERT_TRUE(handler->wait_for_call_count(3));
    EXPECT_TRUE(manager.wait_all(std::chrono::seconds(3)));
    manager.stop();

    EXPECT_EQ(handler->order(), (std::vector<TaskId>{1, 3, 4}));
    EXPECT_EQ(handler->call_count(1), 1U);
    EXPECT_EQ(handler->call_count(2), 0U);
    EXPECT_EQ(handler->call_count(3), 1U);
    EXPECT_EQ(handler->call_count(4), 1U);
    EXPECT_EQ(low->status(), TaskStatus::Cancelled);
}

} // namespace
} // namespace falcon::test
