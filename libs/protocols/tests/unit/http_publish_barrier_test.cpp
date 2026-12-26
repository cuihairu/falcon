#include "http_handler_edges_test_common.hpp"
#include <falcon/event_dispatcher.hpp>
#include <falcon/task_manager.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/logger.hpp>
#include <falcon/pull/segmented_puller.hpp>

#if FALCON_FAILURE_INJECTION
TEST_F(HttpHandlerEdgesTest, StreamFinalPublishUsesAttemptWriteBarrier) {
    TempDir dir;
    FakeResponse response;
    response.body = "validated-stream-output";
    server().set_response("/stream-publish-barrier", response);
    for (bool cancel : {false, true}) {
        for (bool inside : {false, true}) {
            SCOPED_TRACE(cancel);
            SCOPED_TRACE(inside);
            TransferSessionParameters parameters;
            parameters.task = {"stream-publish", 1};
            parameters.generation = 1;
            parameters.url = server().url("/stream-publish-barrier");
            parameters.output_path = dir.file(std::to_string(cancel) + "-" +
                                              std::to_string(inside) + ".bin");
            parameters.options.resume_enabled = false;
            parameters.options.max_connections = 1;
            parameters.file_info.expected_sha256 = FileHasher::calculate(
                response.body.data(), response.body.size(), HashAlgorithm::SHA256);
            auto session = handler()->create_session(parameters);
            ASSERT_NE(session, nullptr);
            TransferWriteBarrier writes;
            std::atomic<bool> stopped{false}, returned{false};
            std::mutex mutex;
            std::condition_variable changed;
            bool reached = false, release = false;
            const auto target = inside ? falcon::detail::PublishTestPoint::InsideBarrier
                                       : falcon::detail::PublishTestPoint::BeforeBarrier;
            falcon::detail::set_publish_test_callback([&](auto point) {
                if (point != target) return;
                std::unique_lock<std::mutex> lock(mutex);
                reached = true;
                changed.notify_all();
                changed.wait(lock, [&] { return release; });
            });
            struct Reset {
                ~Reset() { falcon::detail::set_publish_test_callback({}); }
            } reset;
            TransferEventGate gate(parameters.task, parameters.generation, [](const auto&) {});
            TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
            std::exception_ptr failure;
            std::thread worker([&] {
                try { session->run(emitter, writes, [&] { return stopped.load(); }); }
                catch (...) { failure = std::current_exception(); }
            });
            {
                std::unique_lock<std::mutex> lock(mutex);
                EXPECT_TRUE(changed.wait_for(lock, std::chrono::seconds(10),
                                             [&] { return reached; }));
            }
            std::thread stopper([&] {
                stopped.store(true);
                if (cancel) writes.cancel_and_wait();
                else writes.pause_and_wait();
                returned.store(true);
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!writes.closed() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            EXPECT_TRUE(writes.closed());
            EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
            if (inside) EXPECT_FALSE(returned.load());
            {
                std::lock_guard<std::mutex> lock(mutex);
                release = true;
                changed.notify_all();
            }
            stopper.join();
            worker.join();
            EXPECT_TRUE(returned.load());
            EXPECT_EQ(failure, nullptr);
            EXPECT_EQ(std::filesystem::exists(parameters.output_path), inside);
        }
    }
}

TEST_F(HttpHandlerEdgesTest, CancelAfterCommitWaitsForTerminalEvents) {
    TempDir dir;
    FakeResponse response;
    response.body = "committed-output-wins-cancel-race";
    server().set_response("/commit-event-race", response);
    DownloadOptions options;
    options.output_directory = dir.file("");
    options.output_filename = "commit-race.bin";
    options.resume_enabled = false;
    options.max_connections = 1;

    DownloadEngine engine;
    engine.register_handler(std::make_unique<protocols::HttpHandler>());
    auto task = engine.add_task(server().url("/commit-event-race"), options);
    ASSERT_NE(task, nullptr);

    std::mutex mutex;
    std::condition_variable changed;
    bool committed = false;
    bool release = false;
    falcon::detail::set_publish_test_callback([&](auto point) {
        if (point != falcon::detail::PublishTestPoint::AfterCommitBeforeTerminalEvent)
            return;
        std::unique_lock<std::mutex> lock(mutex);
        committed = true;
        changed.notify_all();
        changed.wait(lock, [&] { return release; });
    });
    struct Reset {
        ~Reset() { falcon::detail::set_publish_test_callback({}); }
    } reset;

    ASSERT_TRUE(engine.start_task(task->id()));
    {
        std::unique_lock<std::mutex> lock(mutex);
        ASSERT_TRUE(changed.wait_for(lock, std::chrono::seconds(10),
                                     [&] { return committed; }));
    }
    std::atomic<bool> cancel_returned{false};
    std::atomic<bool> cancel_result{true};
    std::thread canceler([&] {
        cancel_result.store(engine.cancel_task(task->id()));
        cancel_returned.store(true);
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        EXPECT_FALSE(changed.wait_for(lock, std::chrono::milliseconds(100),
                                      [&] { return cancel_returned.load(); }));
        release = true;
        changed.notify_all();
    }
    canceler.join();
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    EXPECT_FALSE(cancel_result.load());
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(readFile(task->output_path()), response.body);
}

TEST_F(HttpHandlerEdgesTest, RangePublishTestPointsCanBeHeldIndependently) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(2 * 1024 * 1024, 'p');
    response.support_range = true;
    server().set_response("/publish-test-points", response);
    TransferSessionParameters parameters;
    parameters.task = {"publish-points", 1};
    parameters.generation = 1;
    parameters.url = server().url("/publish-test-points");
    parameters.output_path = dir.file("publish.bin");
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.supports_resume = true;
    parameters.options.max_connections = 2;
    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);

    std::mutex mutex;
    std::condition_variable changed;
    int arrived = 0, released = 0;
    falcon::detail::set_publish_test_callback([&](falcon::detail::PublishTestPoint point) {
        std::unique_lock<std::mutex> lock(mutex);
        const auto stage = point == falcon::detail::PublishTestPoint::BeforeBarrier ? 1 : 2;
        arrived = stage;
        changed.notify_all();
        changed.wait(lock, [&] { return released >= stage; });
    });
    struct Reset {
        ~Reset() { falcon::detail::set_publish_test_callback({}); }
    } reset;
    TransferWriteBarrier writes;
    TransferEventGate gate(parameters.task, parameters.generation, [](const auto&) {});
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    std::exception_ptr failure;
    std::thread worker([&] {
        try { session->run(emitter, writes, [] { return false; }); }
        catch (...) { failure = std::current_exception(); }
    });
    for (int stage : {1, 2}) {
        std::unique_lock<std::mutex> lock(mutex);
        const bool reached = changed.wait_for(lock, std::chrono::seconds(15),
                                              [&] { return arrived >= stage; });
        EXPECT_TRUE(reached) << stage;
        EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
        released = stage;
        changed.notify_all();
    }
    worker.join();
    EXPECT_EQ(failure, nullptr);
    EXPECT_EQ(readFile(parameters.output_path), response.body);
}

TEST_F(HttpHandlerEdgesTest, RangeFinalPublishIsMutuallyExclusiveWithPauseCancel) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(2 * 1024 * 1024, 'q');
    response.support_range = true;
    server().set_response("/range-final-barrier", response);
    const auto expected_sha = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);

    for (bool cancel : {false, true}) {
        for (bool inside : {false, true}) {
            SCOPED_TRACE(cancel);
            SCOPED_TRACE(inside);
            const std::string tag = std::string(cancel ? "c" : "p") +
                                    (inside ? "-inside" : "-before");
            TransferSessionParameters parameters;
            parameters.task = {"range-final-publish", 1};
            parameters.generation = 1;
            parameters.url = server().url("/range-final-barrier");
            parameters.output_path = dir.file(tag + ".bin");
            parameters.options.resume_enabled = true;
            parameters.options.max_connections = 4;
            parameters.options.min_segment_size = 1024 * 1024;
            parameters.file_info.url = parameters.url;
            parameters.file_info.total_size = response.body.size();
            parameters.file_info.supports_resume = true;
            parameters.file_info.expected_sha256 = expected_sha;

            auto session = handler()->create_session(parameters);
            ASSERT_NE(session, nullptr);

            std::mutex mutex;
            std::condition_variable changed;
            bool reached = false, release = false;
            const auto target = inside ? falcon::detail::PublishTestPoint::InsideBarrier
                                       : falcon::detail::PublishTestPoint::BeforeBarrier;
            falcon::detail::set_publish_test_callback([&](auto point) {
                if (point != target) return;
                std::unique_lock<std::mutex> lock(mutex);
                reached = true;
                changed.notify_all();
                changed.wait(lock, [&] { return release; });
            });
            struct Reset {
                ~Reset() { falcon::detail::set_publish_test_callback({}); }
            } reset;

            TransferEventGate gate(parameters.task, parameters.generation,
                                   [](const TransferEvent&) {});
            TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
            TransferWriteBarrier writes;
            std::atomic<bool> stopped{false}, returned{false};
            std::exception_ptr failure;
            std::thread worker([&] {
                try { session->run(emitter, writes, [&] { return stopped.load(); }); }
                catch (...) { failure = std::current_exception(); }
            });
            {
                std::unique_lock<std::mutex> lock(mutex);
                EXPECT_TRUE(changed.wait_for(lock, std::chrono::seconds(30),
                                             [&] { return reached; }));
            }
            std::thread stopper([&] {
                stopped.store(true);
                if (cancel) writes.cancel_and_wait();
                else writes.pause_and_wait();
                returned.store(true);
            });
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!writes.closed() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::yield();
            EXPECT_TRUE(writes.closed());
            EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
            if (inside) EXPECT_FALSE(returned.load());

            // 屏障已关闭：旧会话的提交回调必须被整体拒绝，回调体不得执行。
            bool late_commit = false;
            EXPECT_FALSE(writes.write([&] { late_commit = true; }));
            EXPECT_FALSE(late_commit);

            {
                std::lock_guard<std::mutex> lock(mutex);
                release = true;
                changed.notify_all();
            }
            stopper.join();
            worker.join();
            EXPECT_TRUE(returned.load());
            EXPECT_EQ(failure, nullptr);
            // before：提交在入口被拒，成品从未出现；inside：提交先入屏障，正常落地。
            EXPECT_EQ(std::filesystem::exists(parameters.output_path), inside);
            if (inside) EXPECT_EQ(readFile(parameters.output_path), response.body);

            // 恢复走新代次：新鲜屏障 + 新事件门，端到端只发布一次。
            TransferSessionParameters resumed = parameters;
            resumed.generation = parameters.generation + 1;
            resumed.output_path = dir.file(tag + "-resumed.bin");
            auto resumed_session = handler()->create_session(resumed);
            ASSERT_NE(resumed_session, nullptr);
            std::vector<TransferEvent> resumed_events;
            TransferEventGate resumed_gate(resumed.task, resumed.generation,
                [&](const TransferEvent& event) { resumed_events.push_back(event); });
            // 旧代次的事件进不了新代次的门。
            TransferEvent stale;
            stale.task = parameters.task;
            stale.generation = parameters.generation;
            stale.sequence = 1;
            stale.kind = TransferEventKind::Progress;
            stale.downloaded = 1;
            stale.total = response.body.size();
            EXPECT_FALSE(resumed_gate.publish(stale));

            TransferEventEmitter resumed_emitter(resumed.task, resumed.generation,
                                                resumed_gate);
            TransferWriteBarrier fresh_writes;
            resumed_session->run(resumed_emitter, fresh_writes, [] { return false; });

            EXPECT_EQ(readFile(resumed.output_path), response.body);
            ASSERT_FALSE(resumed_events.empty());
            EXPECT_EQ(resumed_events.back().kind, TransferEventKind::Completed);
            EXPECT_EQ(resumed_events.back().generation, resumed.generation);
            EXPECT_EQ(std::count_if(resumed_events.begin(), resumed_events.end(),
                                    [](const TransferEvent& event) {
                                        return event.kind == TransferEventKind::Completed;
                                    }),
                      1);

            // 旧回调此时既不能改写新代次成品，也不能覆盖新状态。
            bool zombie_commit = false;
            EXPECT_FALSE(writes.write([&] { zombie_commit = true; }));
            EXPECT_FALSE(zombie_commit);
            EXPECT_EQ(readFile(resumed.output_path), response.body);
            if (inside) EXPECT_EQ(readFile(parameters.output_path), response.body);
            else EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
        }
    }
}

TEST_F(HttpHandlerEdgesTest, PickOneFinalPublishExcludesCancelAndPublishesOnceOnFailover) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(2 * 1024 * 1024, 'u');
    response.support_range = true;
    server().set_response("/pick-one-task", response);
    server().set_response("/pick-one-mirror", response);

    TransferSessionParameters parameters;
    parameters.task = {"pick-one-final", 1};
    parameters.generation = 1;
    parameters.url = server().url("/pick-one-task");
    parameters.output_path = dir.file("pick.bin");
    parameters.options.resume_enabled = true;
    parameters.options.pull_multi_source = true;
    parameters.options.max_connections = 2;
    parameters.options.min_segment_size = 1024 * 1024;
    parameters.options.retry_delay_seconds = 0;
    parameters.file_info.url = parameters.url;
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.supports_resume = true;
    parameters.file_info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);

    protocols::set_pull_source_provider([this](const std::string&) {
        return std::vector<std::string>{server().url("/pick-one-mirror")};
    });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    // 首选源（任务 URL）失败：脚本首个 GET 返回 500，之后恢复 200；
    // HEAD 探测恒取剧本末位，故探测期首选源仍是健康应答、排在池首。
    FakeResponse failed = response;
    failed.status = 500;
    failed.status_text = "Injected Failure";
    server().set_script("/pick-one-task", {failed, response});

    // 校验完成、发布开始前的唯一确定窗口：首个 PrePublish 钉住测试线程，
    // 之后的 PrePublish（第二阶段）直接放行。
    std::mutex mutex;
    std::condition_variable changed;
    bool reached = false, release = false;
    std::atomic<bool> armed{true}, cancel{false};
    falcon::detail::set_publish_test_callback([&](falcon::detail::PublishTestPoint point) {
        if (point != falcon::detail::PublishTestPoint::PrePublish) return;
        if (!armed.exchange(false)) return;  // second phase: pass through
        {
            std::lock_guard<std::mutex> lock(mutex);
            reached = true;
            changed.notify_all();
        }
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return release; });
        cancel.store(true);
    });
    struct Reset {
        ~Reset() { falcon::detail::set_publish_test_callback({}); }
    } reset;

    // ---- 阶段 A：首选源失败、备用源校验后取消 → 禁止发布与完成通知 ----
    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);
    TransferEventGate gate(parameters.task, parameters.generation,
                           [](const TransferEvent&) {});
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    std::exception_ptr failure;
    std::thread worker([&] {
        try {
            session->run(emitter, writes, [&] { return cancel.load(); });
        } catch (...) {
            failure = std::current_exception();
        }
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        EXPECT_TRUE(changed.wait_for(lock, std::chrono::seconds(30),
                                     [&] { return reached; }));
    }
    writes.cancel_and_wait();
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
        changed.notify_all();
    }
    worker.join();
    EXPECT_EQ(failure, nullptr);
    // 屏障关闭后提交被拒绝：备用源只被探测过一次，从未真正拉取。
    EXPECT_EQ(server().count_requests("/pick-one-mirror", "GET"), 1u);
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));

    // ---- 阶段 B：正常切源（无取消）→ 备用源校验后仅发布一次 ----
    cancel.store(false);
    auto normal = handler()->create_session(parameters);
    ASSERT_NE(normal, nullptr);
    std::vector<TransferEvent> events;
    TransferEventGate normal_gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) { events.push_back(event); });
    TransferEventEmitter normal_emitter(parameters.task, parameters.generation,
                                       normal_gate);
    TransferWriteBarrier fresh;
    normal->run(normal_emitter, fresh, [] { return false; });

    EXPECT_EQ(readFile(parameters.output_path), response.body);
    EXPECT_GE(server().count_requests("/pick-one-mirror", "GET"), 2u);
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().kind, TransferEventKind::Completed);
    EXPECT_EQ(std::count_if(events.begin(), events.end(),
                            [](const TransferEvent& event) {
                                return event.kind == TransferEventKind::Completed;
                            }),
              1);
}

// DLC-103e：多源分片的最终提交边界。最后一片落盘后暂停 → 不发布成品；
// 恢复走新代次，bitmap 复用已落盘分片（未完成分片重新拉取），旧屏障的
// 迟到提交被拒绝，端到端只发布一次。
TEST_F(HttpHandlerEdgesTest, ShardedFinalPublishPauseNoPublishResumePublishesOnce) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(16 * 1024 * 1024, 'k');
    response.support_range = true;
    server().set_response("/shard-final-task", response);
    server().set_response("/shard-final-mirror", response);
    // 所有分片 GET 慢速分块：阶段 A 里测试线程能在「最后一片落盘、校验
    // 还没跑完」的窗口内从容关屏障（否则秒级完成的回环传输会让缝跑掉）。
    server().set_slow_body("/shard-final-task", 30000, 64 * 1024);
    server().set_slow_body("/shard-final-mirror", 30000, 64 * 1024);
    const auto expected_sha = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);

    protocols::set_pull_source_provider([this](const std::string&) {
        return std::vector<std::string>{server().url("/shard-final-mirror")};
    });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    // bitmap 台账：阶段 A 结束时必须留下暂停时已落盘的那一片；阶段 B
    // 恢复只补拉未完成的分片。
    std::mutex bitmap_mutex;
    std::vector<protocols::PullSegmentRecord> bitmap;
    const std::string checkpoint_key =
        "810:sha256:" + expected_sha;
    protocols::set_pull_segment_store({
        [&](const std::string& key) {
            std::lock_guard<std::mutex> lock(bitmap_mutex);
            return key == checkpoint_key ? bitmap
                                         : std::vector<protocols::PullSegmentRecord>{};
        },
        [&](const std::string&, const protocols::PullSegmentRecord& row) {
            std::lock_guard<std::mutex> lock(bitmap_mutex);
            bitmap.erase(std::remove_if(bitmap.begin(), bitmap.end(),
                                        [&](const auto& item) {
                                            return item.offset == row.offset;
                                        }),
                         bitmap.end());
            bitmap.push_back(row);
            return true;
        },
        [&](const std::string&) {
            std::lock_guard<std::mutex> lock(bitmap_mutex);
            bitmap.clear();
            return true;
        }});
    struct SegmentStoreReset {
        ~SegmentStoreReset() { protocols::set_pull_segment_store({}); }
    } reset_store;

    TransferSessionParameters parameters;
    parameters.task = {"shard-final-publish", 810};
    parameters.generation = 1;
    parameters.url = server().url("/shard-final-task");
    parameters.output_path = dir.file("shard-final.bin");
    parameters.options.resume_enabled = true;
    parameters.options.pull_multi_source = true;
    parameters.options.max_connections = 2;
    parameters.options.retry_delay_seconds = 0;
    parameters.file_info.url = parameters.url;
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.supports_resume = true;
    parameters.file_info.expected_sha256 = expected_sha;

    // ---- 阶段 A：最后一片落盘后暂停 → 不发布、不发完成通知 ----
    std::mutex mutex;
    std::condition_variable changed;
    bool reached = false, release = false;
    std::atomic<bool> armed{true};
    falcon::detail::set_publish_test_callback([&](falcon::detail::PublishTestPoint point) {
        if (point != falcon::detail::PublishTestPoint::PrePublish) return;
        if (!armed.exchange(false)) return;  // 恢复/重试：直接放行
        {
            std::lock_guard<std::mutex> lock(mutex);
            reached = true;
            changed.notify_all();
        }
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return release; });
    });
    struct Reset {
        ~Reset() { falcon::detail::set_publish_test_callback({}); }
    } reset;

    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);
    std::mutex events_mutex;
    std::vector<TransferEvent> events;
    TransferEventGate gate(parameters.task, parameters.generation,
                           [&](const TransferEvent& event) {
                               std::lock_guard<std::mutex> lock(events_mutex);
                               events.push_back(event);
                           });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    std::exception_ptr failure;
    std::thread worker([&] {
        try {
            session->run(emitter, writes, [] { return false; });
        } catch (...) {
            failure = std::current_exception();
        }
    });
    {
        std::unique_lock<std::mutex> lock(mutex);
        EXPECT_TRUE(changed.wait_for(lock, std::chrono::seconds(60),
                                     [&] { return reached; }));
    }
    // 暂停要被会话观察到：闭屏障 + 暂停标志（生产顺序同 DownloadTask::pause）。
    writes.pause_and_wait();
    parameters.pause_requested_provider = [] { return true; };
    {
        std::lock_guard<std::mutex> lock(mutex);
        release = true;
        changed.notify_all();
    }
    worker.join();
    EXPECT_EQ(failure, nullptr);
    // 暂停生效后：成品未落地、没有完成通知、分片台账保留了已落盘的分片。
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
    {
        std::lock_guard<std::mutex> lock(events_mutex);
        EXPECT_EQ(std::count_if(events.begin(), events.end(),
                                [](const TransferEvent& event) {
                                    return event.kind == TransferEventKind::Completed;
                                }),
                  0);
    }
    std::size_t rows_before_resume = 0;
    {
        std::lock_guard<std::mutex> lock(bitmap_mutex);
        rows_before_resume = bitmap.size();
    }
    // 16 MiB ÷ 8 MiB 分片 = 2 片，2 个 worker 并行拉完最后一片后才进入
    // 校验与发布窗口 —— 暂停落在这里，两片都已落盘并留在 bitmap 里。
    EXPECT_EQ(rows_before_resume, 2u);
    // 屏障已关闭：旧会话的迟到提交必须被整体拒绝，回调体不得执行。
    bool zombie_commit = false;
    EXPECT_FALSE(writes.write([&] { zombie_commit = true; }));
    EXPECT_FALSE(zombie_commit);

    // 暂停前的分片请求数（2 片 + 各源探测窗之外的纯分片 GET）。
    const auto shard_gets = [&](const std::string& path) {
        std::size_t n = 0;
        for (const auto& request : server().requests()) {
            if (request.method == "GET" && request.path == path &&
                request.range.rfind("bytes=", 0) == 0 &&
                request.range != "bytes=0-262143") {
                ++n;
            }
        }
        return n;
    };
    const auto shard_gets_total = [&] {
        return shard_gets("/shard-final-task") + shard_gets("/shard-final-mirror");
    };
    const std::size_t shard_gets_at_pause = shard_gets_total();

    // ---- 阶段 B：同代次恢复（新屏障 + 暂停标志已清除）→ 正常发布一次 ----
    parameters.pause_requested_provider = [] { return false; };
    auto resumed_session = handler()->create_session(parameters);
    ASSERT_NE(resumed_session, nullptr);
    TransferEventGate resume_gate(parameters.task, parameters.generation,
                                  [&](const TransferEvent& event) {
                                      std::lock_guard<std::mutex> lock(events_mutex);
                                      events.push_back(event);
                                  });
    TransferEventEmitter resume_emitter(parameters.task, parameters.generation,
                                        resume_gate);
    TransferWriteBarrier fresh_writes;
    resumed_session->run(resume_emitter, fresh_writes, [] { return false; });

    EXPECT_EQ(readFile(parameters.output_path), response.body);
    {
        std::lock_guard<std::mutex> lock(events_mutex);
        EXPECT_EQ(std::count_if(events.begin(), events.end(),
                                [](const TransferEvent& event) {
                                    return event.kind == TransferEventKind::Completed;
                                }),
                  1);
    }
    // 迟到的旧分片回调既不能改写新成品，也不能触发第二次发布。
    bool zombie_commit_after_resume = false;
    EXPECT_FALSE(writes.write([&] { zombie_commit_after_resume = true; }));
    EXPECT_FALSE(zombie_commit_after_resume);
    EXPECT_EQ(readFile(parameters.output_path), response.body);
    {
        std::lock_guard<std::mutex> lock(bitmap_mutex);
        EXPECT_TRUE(bitmap.empty());
    }
    // 复用有效分片：恢复阶段只补拉暂停时未落盘的分片，不会重拉已入库的。
    EXPECT_EQ(shard_gets_total(), shard_gets_at_pause);

    // ---- 阶段 C：新代次重新全量拉取（旧屏障仍闭着）→ 端到端只发布一次 ----
    TransferSessionParameters next = parameters;
    next.generation = parameters.generation + 1;
    auto next_session = handler()->create_session(next);
    ASSERT_NE(next_session, nullptr);
    std::vector<TransferEvent> next_events;
    TransferEventGate next_gate(next.task, next.generation,
                                [&](const TransferEvent& event) {
                                    next_events.push_back(event);
                                });
    TransferEventEmitter next_emitter(next.task, next.generation, next_gate);
    TransferWriteBarrier next_writes;
    next_session->run(next_emitter, next_writes, [] { return false; });

    EXPECT_EQ(readFile(parameters.output_path), response.body);
    ASSERT_FALSE(next_events.empty());
    EXPECT_EQ(next_events.back().kind, TransferEventKind::Completed);
    EXPECT_EQ(std::count_if(next_events.begin(), next_events.end(),
                            [](const TransferEvent& event) {
                                return event.kind == TransferEventKind::Completed;
                            }),
              1);
    // 新代次成品落地后，旧屏障的迟到提交仍然被拒。
    EXPECT_FALSE(writes.write([&] { zombie_commit_after_resume = true; }));
    EXPECT_FALSE(zombie_commit_after_resume);
    EXPECT_EQ(readFile(parameters.output_path), response.body);
}
#endif
