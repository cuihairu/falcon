#include <falcon/task_manager.hpp>
#include <falcon/protocol_handler.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

namespace falcon {
namespace {

class Session final : public TransferSession {
public:
    Session(TransferSessionParameters parameters, std::atomic<int>& executions,
            bool should_throw, std::string expected_sha256)
        : parameters_(std::move(parameters)), executions_(executions),
          should_throw_(should_throw), expected_sha256_(std::move(expected_sha256)) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier&,
             const std::function<bool()>& cancelled) override {
        ++executions_;
        ASSERT_NE(parameters_.flow_budget, nullptr);
        ASSERT_NE(parameters_.write_buffer_budget, nullptr);
        ASSERT_NE(parameters_.bandwidth_budget, nullptr);
        ASSERT_TRUE(parameters_.rate_limit_provider);
        EXPECT_EQ(current_rate_limit(parameters_), parameters_.rate_limit);
        EXPECT_EQ(parameters_.file_info.expected_sha256, expected_sha256_);
        if (cancelled()) return;
        EXPECT_GT(parameters_.flow_weight, 0u);
        auto flow = parameters_.flow_budget->acquire(
            parameters_.task.node_id + ":" + std::to_string(parameters_.task.task_id),
            "memory-origin", std::chrono::milliseconds{500}, {}, 1);
        ASSERT_TRUE(flow);
        (void)flow; // The lease remains alive for the rest of this flow.
        auto buffered = parameters_.write_buffer_budget->reserve(
            8, std::chrono::milliseconds{50});
        ASSERT_TRUE(buffered);
        EXPECT_EQ(buffered->bytes(), 8u);
        events.emit(TransferEventKind::OutputReady, 0, 8, 0, "memory-output.bin");
        events.emit(TransferEventKind::Progress, 8, 8, 8);
        SeedInfo seed;
        seed.uploaded_bytes = 3;
        seed.downloaded_bytes = 8;
        seed.total_size = 8;
        seed.seeding_active = true;
        PeerCounts peers;
        peers.seeders = 2;
        peers.connections = 3;
        events.emit(TransferEventKind::Telemetry, 8, 8, 8, {}, std::nullopt,
                    seed, peers);
        VerificationInfo verification;
        verification.algorithm = "sha-256";
        verification.expected_hash = parameters_.file_info.expected_sha256;
        verification.status = VerificationStatus::InProgress;
        events.emit(TransferEventKind::Verification, 8, 8, 0, {}, std::nullopt,
                    std::nullopt, std::nullopt, verification);
        verification.calculated_hash = "known-digest";
        verification.status = VerificationStatus::Passed;
        events.emit(TransferEventKind::Verification, 8, 8, 0, {}, std::nullopt,
                    std::nullopt, std::nullopt, verification);
        if (should_throw_) throw std::runtime_error("session failure");
        events.emit(TransferEventKind::Completed, 8, 8);
    }

private:
    const TransferSessionParameters parameters_;
    std::atomic<int>& executions_;
    bool should_throw_;
    std::string expected_sha256_;
};

class SessionHandler final : public IProtocolHandler, public ITransferSessionProvider {
public:
    explicit SessionHandler(bool should_throw = false,
                            std::string expected_sha256 = {},
                            bool decline_session = false)
        : should_throw_(should_throw), expected_sha256_(std::move(expected_sha256)),
          decline_session_(decline_session) {}

    std::string protocol_name() const override { return "memory"; }
    std::vector<std::string> supported_schemes() const override { return {"memory"}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind("memory://", 0) == 0;
    }
    FileInfo get_file_info(const std::string& url, const DownloadOptions&) override {
        FileInfo info;
        info.url = url;
        info.total_size = 8;
        return info;
    }
    void download(DownloadTask::Ptr task, IEventListener*) override {
        ++legacy_executions;
        task->set_status(TaskStatus::Completed);
    }
    void pause(DownloadTask::Ptr) override {}
    void resume(DownloadTask::Ptr, IEventListener*) override {}
    void cancel(DownloadTask::Ptr) override {}
    void request_stop_seeding(TaskId task_id) override {
        ++stop_seeding_requests;
        last_stop_seeding_task = task_id;
    }

    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        if (decline_session_) return {};
        return std::make_unique<Session>(parameters, executions, should_throw_, expected_sha256_);
    }

    std::atomic<int> executions{0};
    std::atomic<int> legacy_executions{0};
    std::atomic<int> stop_seeding_requests{0};
    std::atomic<TaskId> last_stop_seeding_task{0};

private:
    bool should_throw_;
    std::string expected_sha256_;
    bool decline_session_;
};

struct BlockingWriteState {
    std::mutex mutex;
    std::condition_variable changed;
    bool write_started = false;
    bool release_write = false;
    bool publish_inside = false;
    std::atomic<int> executions{0};
    std::vector<TaskGeneration> generations;
};

class BlockingWriteSession final : public TransferSession {
public:
    BlockingWriteSession(TransferSessionParameters parameters,
                         std::shared_ptr<BlockingWriteState> state,
                         bool complete_after_write)
        : parameters_(std::move(parameters)), state_(std::move(state)),
          complete_after_write_(complete_after_write) {}

    const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        const int run_number = ++state_->executions;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            state_->generations.push_back(parameters_.generation);
        }

        if (run_number == 1) {
            writes.write([state = state_, &events] {
                std::unique_lock<std::mutex> lock(state->mutex);
                state->write_started = true;
                state->changed.notify_all();
                state->changed.wait(lock, [&] { return state->release_write; });
                if (state->publish_inside) events.emit(TransferEventKind::Completed, 1, 1);
            });
        }

        PeerCounts late_peers;
        late_peers.connections = 99;
        events.emit(TransferEventKind::Telemetry, 1, 1, 0, {}, std::nullopt,
                    std::nullopt, late_peers);

        if (complete_after_write_) {
            // Emit unconditionally: a cancel that drained this write lets
            // this publication own the outcome, so the event gate must
            // consume this Completed exactly once and keep the task
            // Completed (DLC-103f). The gate, not the session, filters
            // terminal events that arrive after the drain finished.
            events.emit(TransferEventKind::Completed, 1, 1);
        } else if (!cancelled()) {
            events.emit(TransferEventKind::Completed, 1, 1);
        }
    }

private:
    const TransferSessionParameters parameters_;
    std::shared_ptr<BlockingWriteState> state_;
    bool complete_after_write_;
};

class BlockingWriteHandler final : public IProtocolHandler,
                                   public ITransferSessionProvider {
public:
    BlockingWriteHandler(std::shared_ptr<BlockingWriteState> state,
                         bool complete_after_write)
        : state_(std::move(state)), complete_after_write_(complete_after_write) {}

    std::string protocol_name() const override { return "memory-write"; }
    std::vector<std::string> supported_schemes() const override { return {"memory"}; }
    bool can_handle(const std::string&) const override { return true; }
    FileInfo get_file_info(const std::string& url, const DownloadOptions&) override {
        FileInfo info; info.url = url; return info;
    }
    void download(DownloadTask::Ptr, IEventListener*) override {}
    void pause(DownloadTask::Ptr) override {}
    void resume(DownloadTask::Ptr, IEventListener*) override {}
    void cancel(DownloadTask::Ptr) override {}
    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        return std::make_unique<BlockingWriteSession>(parameters, state_, complete_after_write_);
    }

private:
    std::shared_ptr<BlockingWriteState> state_;
    bool complete_after_write_;
};

bool wait_for_status(const DownloadTask::Ptr& task, TaskStatus status) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (std::chrono::steady_clock::now() < deadline) {
        if (task->status() == status) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    return task->status() == status;
}

TEST(TaskManagerTransferSessionTest, OneScheduledWorkRunsOneSessionAndAppliesItsEvents) {
    TaskManagerConfig config;
    config.node_id = "session-test-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    auto handler = std::make_shared<SessionHandler>(false, "known-digest");
    DownloadOptions options;
    options.speed_limit = 123;
    auto task = std::make_shared<DownloadTask>(1, "memory://file", options);
    FileInfo known_file_info;
    known_file_info.expected_sha256 = "known-digest";
    task->set_file_info(known_file_info);
    task->set_handler(handler);
    ASSERT_EQ(manager.add_task(task), 1U);
    ASSERT_TRUE(manager.start_task(1));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));

    EXPECT_EQ(handler->executions.load(), 1);
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(task->downloaded_bytes(), 8U);
    EXPECT_EQ(task->output_path(), "memory-output.bin");
    EXPECT_EQ(task->get_seed_info().uploaded_bytes, 3U);
    EXPECT_TRUE(task->get_seed_info().seeding_active);
    EXPECT_EQ(task->get_peer_counts().seeders, 2U);
    EXPECT_EQ(task->get_peer_counts().connections, 3U);
    ASSERT_TRUE(task->get_verification().has_value());
    EXPECT_EQ(task->get_verification()->status, VerificationStatus::Passed);
    EXPECT_EQ(task->get_verification()->expected_hash, "known-digest");
}

TEST(TaskManagerTransferSessionTest, StopSeedingRequestReachesProtocolHandler) {
    auto handler = std::make_shared<SessionHandler>();
    auto task = std::make_shared<DownloadTask>(19, "memory://seeding", DownloadOptions{});
    task->set_handler(handler);

    task->request_stop_seeding();

    EXPECT_TRUE(task->stop_seeding_requested());
    EXPECT_EQ(handler->stop_seeding_requests.load(), 1);
    EXPECT_EQ(handler->last_stop_seeding_task.load(), 19U);
}

// fa63e6fc removed the session→handler fallback dispatch: a provider that
// declines the requested mode must be a programming error surfaced as a
// Failed task, never a silent re-route to the legacy handler entry point.
TEST(TaskManagerTransferSessionTest, DeclinedSessionFailsTaskWithoutLegacyDispatch) {
    TaskManagerConfig config;
    config.node_id = "session-decline-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    auto handler = std::make_shared<SessionHandler>(false, std::string{}, true);
    auto task = std::make_shared<DownloadTask>(51, "memory://legacy", DownloadOptions{});
    task->set_handler(handler);
    ASSERT_EQ(manager.add_task(task), 51U);
    ASSERT_TRUE(manager.start_task(51));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));
    EXPECT_EQ(task->status(), TaskStatus::Failed);
    EXPECT_NE(task->error_message().find("declined a TransferSession"),
              std::string::npos);
    EXPECT_EQ(handler->legacy_executions.load(), 0);
    EXPECT_EQ(handler->executions.load(), 0);
    manager.stop();
}

TEST(TaskManagerTransferSessionTest, SessionExceptionUsesTheSameFailureEventPath) {
    TaskManagerConfig config;
    config.node_id = "session-failure-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    auto handler = std::make_shared<SessionHandler>(true);
    auto task = std::make_shared<DownloadTask>(2, "memory://failure", DownloadOptions{});
    task->set_handler(handler);
    ASSERT_EQ(manager.add_task(task), 2U);
    ASSERT_TRUE(manager.start_task(2));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));

    EXPECT_EQ(handler->executions.load(), 1);
    EXPECT_EQ(task->status(), TaskStatus::Failed);
    EXPECT_EQ(task->error_message(), "session failure");
    EXPECT_EQ(task->downloaded_bytes(), 8U);
}

TEST(TaskManagerTransferSessionTest, ShutdownPreservesCompletionInsideWriteBarrier) {
    TaskManagerConfig config;
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();
    auto state = std::make_shared<BlockingWriteState>();
    state->publish_inside = true;
    auto task = std::make_shared<DownloadTask>(33, "memory://publish", DownloadOptions{});
    task->set_handler(std::make_shared<BlockingWriteHandler>(state, false));
    ASSERT_EQ(manager.add_task(task), 33U);
    ASSERT_TRUE(manager.start_task(33));
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        EXPECT_TRUE(state->changed.wait_for(lock, std::chrono::seconds{2},
                                            [&] { return state->write_started; }));
    }
    EXPECT_FALSE(manager.drain_for_shutdown(std::chrono::milliseconds{10}).empty());
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->release_write = true;
    }
    state->changed.notify_all();
    EXPECT_TRUE(manager.drain_for_shutdown(std::chrono::seconds{2}).empty());
    EXPECT_EQ(task->status(), TaskStatus::Completed);
}

TEST(TaskManagerTransferSessionTest, PauseDrainsWritesAndResumeStartsANewGeneration) {
    TaskManagerConfig config;
    config.node_id = "session-pause-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    auto state = std::make_shared<BlockingWriteState>();
    auto handler = std::make_shared<BlockingWriteHandler>(state, false);
    auto task = std::make_shared<DownloadTask>(3, "memory://pause", DownloadOptions{});
    task->set_handler(handler);
    ASSERT_EQ(manager.add_task(task), 3U);
    ASSERT_TRUE(manager.start_task(3));
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        ASSERT_TRUE(state->changed.wait_for(lock, std::chrono::seconds{2}, [&] {
            return state->write_started;
        }));
    }

    auto pause = std::async(std::launch::async, [&] { return manager.pause_task(3); });
    EXPECT_EQ(pause.wait_for(std::chrono::milliseconds{50}), std::future_status::timeout);
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->release_write = true;
    }
    state->changed.notify_all();
    ASSERT_TRUE(pause.get());
    ASSERT_TRUE(wait_for_status(task, TaskStatus::Paused));
    EXPECT_EQ(task->generation(), 1U);
    EXPECT_FALSE(task->get_peer_counts().connections.has_value());

    ASSERT_TRUE(manager.resume_task(3));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));
    EXPECT_EQ(task->generation(), 2U);
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(state->executions.load(), 2);
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        ASSERT_EQ(state->generations.size(), 2U);
        EXPECT_EQ(state->generations[0], 1U);
        EXPECT_EQ(state->generations[1], 2U);
    }
}

TEST(TaskManagerTransferSessionTest, CancelWaitsForWriteAndRejectsLateCompletion) {
    TaskManagerConfig config;
    config.node_id = "session-cancel-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    auto state = std::make_shared<BlockingWriteState>();
    auto handler = std::make_shared<BlockingWriteHandler>(state, true);
    auto task = std::make_shared<DownloadTask>(4, "memory://cancel", DownloadOptions{});
    task->set_handler(handler);
    ASSERT_EQ(manager.add_task(task), 4U);
    ASSERT_TRUE(manager.start_task(4));
    {
        std::unique_lock<std::mutex> lock(state->mutex);
        ASSERT_TRUE(state->changed.wait_for(lock, std::chrono::seconds{2}, [&] {
            return state->write_started;
        }));
    }

    auto cancel = std::async(std::launch::async, [&] { return manager.cancel_task(4); });
    EXPECT_EQ(cancel.wait_for(std::chrono::milliseconds{50}), std::future_status::timeout);
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->release_write = true;
    }
    state->changed.notify_all();
    ASSERT_TRUE(cancel.get());
    EXPECT_EQ(task->status(), TaskStatus::Cancelled);
    EXPECT_EQ(state->executions.load(), 1);
}


using SessionHook = std::function<void(const TransferSessionParameters&,
                                       TransferEventEmitter&,
                                       TransferWriteBarrier&,
                                       const std::function<bool()>&)>;

class GenControlSession final : public TransferSession {
public:
    GenControlSession(TransferSessionParameters p, SessionHook hook)
        : p_(std::move(p)), hook_(std::move(hook)) {}
    const TransferSessionParameters& parameters() const noexcept override { return p_; }
    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        hook_(p_, events, writes, cancelled);
    }
private:
    TransferSessionParameters p_;
    SessionHook hook_;
};

class CountingSessionProvider final : public IProtocolHandler,
                                      public ITransferSessionProvider {
public:
    std::string protocol_name() const override { return "mem-ctrl"; }
    std::vector<std::string> supported_schemes() const override { return {"memctrl"}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind("memctrl://", 0) == 0;
    }
    FileInfo get_file_info(const std::string& url, const DownloadOptions&) override {
        FileInfo f; f.url = url; return f;
    }
    void download(DownloadTask::Ptr, IEventListener*) override { ++legacy_download_calls; }
    void pause(DownloadTask::Ptr) override { ++legacy_pause_calls; }
    void resume(DownloadTask::Ptr, IEventListener*) override { ++legacy_resume_calls; }
    void cancel(DownloadTask::Ptr) override { ++legacy_cancel_calls; }

    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& p) override {
        ++session_creations;
        return std::make_unique<GenControlSession>(p, hook);
    }

    std::atomic<int> legacy_download_calls{0};
    std::atomic<int> legacy_pause_calls{0};
    std::atomic<int> legacy_resume_calls{0};
    std::atomic<int> legacy_cancel_calls{0};
    std::atomic<int> session_creations{0};
    SessionHook hook = [](const TransferSessionParameters&,
                          TransferEventEmitter&, TransferWriteBarrier&,
                          const std::function<bool()>& cancelled) {
        while (!cancelled()) std::this_thread::sleep_for(std::chrono::milliseconds{2});
    };
};

TEST(TaskSessionGenerationControl104iTest, RunningPauseResumeCancelNeverCallLegacyHandlerControls) {
    TaskManagerConfig config;
    config.node_id = "gen-ctrl-1";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    auto provider = std::make_shared<CountingSessionProvider>();
    std::atomic<int> runs{0};
    provider->hook = [&](const TransferSessionParameters&,
                         TransferEventEmitter&, TransferWriteBarrier&,
                         const std::function<bool()>& cancelled) {
        ++runs;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (!cancelled() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
    };

    auto task = std::make_shared<DownloadTask>(9001, "memctrl://run", DownloadOptions{});
    task->set_handler(provider);
    ASSERT_EQ(manager.add_task(task), 9001U);
    ASSERT_TRUE(manager.start_task(9001));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (runs.load() < 1 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    ASSERT_EQ(runs.load(), 1);

    ASSERT_TRUE(manager.pause_task(9001));
    ASSERT_TRUE(wait_for_status(task, TaskStatus::Paused));
    EXPECT_EQ(provider->legacy_pause_calls.load(), 0);

    ASSERT_TRUE(manager.resume_task(9001));
    const auto deadline2 = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (runs.load() < 2 && std::chrono::steady_clock::now() < deadline2) {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    ASSERT_EQ(runs.load(), 2);
    EXPECT_EQ(task->generation(), 2U);

    ASSERT_TRUE(manager.cancel_task(9001));
    EXPECT_EQ(task->status(), TaskStatus::Cancelled);
    EXPECT_EQ(provider->legacy_cancel_calls.load(), 0);
    EXPECT_EQ(provider->legacy_resume_calls.load(), 0);
    EXPECT_EQ(provider->legacy_download_calls.load(), 0);
    manager.stop();
}

TEST(TaskSessionGenerationControl104iTest, QueuedTasksPauseAndCancelBeforeSessionCreation) {
    TaskManagerConfig config;
    config.node_id = "gen-ctrl-queue";
    config.max_concurrent_tasks = 1;
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    auto provider = std::make_shared<CountingSessionProvider>();
    std::atomic<int> running{0};
    provider->hook = [&](const TransferSessionParameters&,
                         TransferEventEmitter&, TransferWriteBarrier&,
                         const std::function<bool()>& cancelled) {
        ++running;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{5};
        while (!cancelled() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds{2});
        }
    };

    auto t1 = std::make_shared<DownloadTask>(9101, "memctrl://q1", DownloadOptions{});
    auto t2 = std::make_shared<DownloadTask>(9102, "memctrl://q2", DownloadOptions{});
    auto t3 = std::make_shared<DownloadTask>(9103, "memctrl://q3", DownloadOptions{});
    t1->set_handler(provider);
    t2->set_handler(provider);
    t3->set_handler(provider);
    manager.add_task(t1);
    manager.add_task(t2);
    manager.add_task(t3);
    ASSERT_TRUE(manager.start_task(9101));
    ASSERT_TRUE(manager.start_task(9102));
    ASSERT_TRUE(manager.start_task(9103));

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (running.load() < 1 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    ASSERT_EQ(running.load(), 1);

    const int creations_before = provider->session_creations.load();
    EXPECT_EQ(t2->status(), TaskStatus::Pending);
    EXPECT_EQ(t3->status(), TaskStatus::Pending);

    ASSERT_TRUE(manager.pause_task(9102));
    EXPECT_EQ(t2->status(), TaskStatus::Paused);
    ASSERT_TRUE(manager.cancel_task(9103));
    EXPECT_EQ(t3->status(), TaskStatus::Cancelled);
    EXPECT_EQ(provider->session_creations.load(), creations_before)
        << "queued stop must not create a TransferSession";

    ASSERT_TRUE(manager.cancel_task(9101));
    EXPECT_EQ(t1->status(), TaskStatus::Cancelled);
    EXPECT_EQ(provider->legacy_pause_calls.load(), 0);
    EXPECT_EQ(provider->legacy_cancel_calls.load(), 0);
    manager.stop();
}

TEST(TaskSessionGenerationControl104iTest, LateOldGenerationCallbacksIgnoredAfterFastResume) {
    TaskManagerConfig config;
    config.node_id = "gen-ctrl-late";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    auto provider = std::make_shared<CountingSessionProvider>();
    std::atomic<bool> gen1_started{false};
    std::atomic<bool> gen2_started{false};
    std::atomic<bool> release_gen1{false};
    std::atomic<bool> old_emitted{false};
    provider->hook = [&](const TransferSessionParameters& p,
                         TransferEventEmitter& events, TransferWriteBarrier&,
                         const std::function<bool()>& cancelled) {
        if (p.generation == 1) {
            gen1_started.store(true);
            while (!release_gen1.load() && !cancelled()) {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            events.emit(TransferEventKind::Progress, 555, 1000, 555);
            events.emit(TransferEventKind::Completed, 1000, 1000, 0);
            old_emitted.store(true);
        } else {
            gen2_started.store(true);
            while (!old_emitted.load() && !cancelled()) {
                std::this_thread::sleep_for(std::chrono::milliseconds{1});
            }
            if (cancelled()) return;
            events.emit(TransferEventKind::Progress, 10, 10, 10);
            events.emit(TransferEventKind::Completed, 10, 10, 0);
        }
    };

    auto task = std::make_shared<DownloadTask>(9201, "memctrl://late", DownloadOptions{});
    task->set_handler(provider);
    manager.add_task(task);
    ASSERT_TRUE(manager.start_task(9201));

    const auto d1 = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (!gen1_started.load() && std::chrono::steady_clock::now() < d1) {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    ASSERT_TRUE(gen1_started.load());

    // pause (session 1 not yet exited) followed immediately by resume: new generation 2 starts first
    ASSERT_TRUE(manager.pause_task(9201));
    ASSERT_TRUE(manager.resume_task(9201));
    const auto d2 = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (!gen2_started.load() && std::chrono::steady_clock::now() < d2) {
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    ASSERT_TRUE(gen2_started.load())
        << "status=" << static_cast<int>(task->status())
        << " gen=" << task->generation()
        << " pause_req=" << task->pause_requested()
        << " cancel_req=" << task->cancellation_requested()
        << " creations=" << provider->session_creations.load()
        << " old_emitted=" << old_emitted.load()
        << " status_text=" << to_string(task->status());

    // let old generation emit late callback, then new generation completes
    release_gen1.store(true);
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(task->downloaded_bytes(), 10U);
    EXPECT_EQ(task->generation(), 2U);
    EXPECT_EQ(provider->legacy_pause_calls.load(), 0);
    manager.stop();
}

} // namespace
} // namespace falcon
