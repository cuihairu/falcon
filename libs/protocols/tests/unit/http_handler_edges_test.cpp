
// HTTP Handler 边缘路径测试（V1 curl 数据面）
//
// 覆盖率批次 G：http_handler.cpp gcov 80 miss 的真实缺口收敛。
// 自包含可编程 HTTP 测试服务器（记录请求 + 响应剧本 + 自动 Range
// 206 + 分块慢发），对 V1 handler 做回环测试：响应头解析
// （Content-Disposition 引号/无引号）、URL filename 推导、curl 选项
// 传播（自定义头/UA/Referer/Cookie/HTTP 认证挑战/代理）、断点续传
// （Range 断言）、Range 被无视 200 的临时文件重置防护、HTTP 错误重
// 试语义（4xx 立即抛 / 5xx 退避重试）、rename 失败、暂停中止、运
// 行时限速热应用与多段下载端到端。
//
// 本文件全部走 V1 curl 数据面。

#include "http_handler_edges_test_common.hpp"
#include <falcon/event_dispatcher.hpp>
#include <falcon/task_manager.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/logger.hpp>
#include <falcon/pull/segmented_puller.hpp>

TEST_F(HttpHandlerEdgesTest, EngineReportsActualHttpExecutionPaths) {
    TempDir dir;
    const auto previous_level = get_log_level();
    set_log_level(LogLevel::Info);
    struct Reset {
        LogLevel level;
        ~Reset() {
            set_log_level(level);
            protocols::set_pull_source_provider(nullptr);
        }
    } reset{previous_level};

    struct Case {
        const char* planned;
        const char* actual;
        std::size_t size;
        bool resume;
        bool metadata;
        bool multi_source;
    };
    const Case cases[] = {
        {"stream", "stream", 4096, false, false, false},
        {"stream", "stream", 4096, true, false, false},
        {"stream", "stream", 1024 * 1024, true, true, false},
        {"ranges", "ranges", 1024 * 1024 + 1, true, true, false},
        {"ranges", "ranges", 2 * 1024 * 1024, true, true, false},
        {"pick-one", "pick-one", 4096, true, true, true},
        {"shards", "shards", 9 * 1024 * 1024, true, true, true},
    };
    for (const auto& entry : cases) {
        SCOPED_TRACE(entry.actual);
        FakeResponse response;
        response.body = std::string(entry.size, 'd');
        response.support_range = true;
        response.headers.emplace_back("Accept-Ranges", "bytes");
        server().set_response("/execution-origin", response);
        server().set_response("/execution-mirror", response);
        protocols::set_pull_source_provider([this](const std::string&) {
            return std::vector<std::string>{server().url("/execution-mirror")};
        });

        DownloadOptions options;
        options.output_directory = dir.file("");
        options.output_filename = std::string(entry.actual) + "-" +
            std::to_string(entry.size) + (entry.resume ? "-resume.bin" : "-fresh.bin");
        options.resume_enabled = entry.resume;
        options.max_connections = entry.resume ? 4 : 1;
        options.pull_multi_source = entry.multi_source;
        const auto digest = FileHasher::calculate(
            response.body.data(), response.body.size(), HashAlgorithm::SHA256);
        if (entry.multi_source) options.expected_sha256 = digest;

        testing::internal::CaptureStdout();
        {
            DownloadEngine engine;
            engine.register_handler(std::make_unique<protocols::HttpHandler>());
            auto task = engine.add_task(server().url("/execution-origin"), options);
            EXPECT_NE(task, nullptr);
            if (task) {
                if (entry.metadata) {
                    FileInfo info;
                    info.url = task->url();
                    info.total_size = response.body.size();
                    info.supports_resume = true;
                    if (entry.multi_source) info.expected_sha256 = digest;
                    task->set_file_info(info);
                }
                EXPECT_TRUE(engine.start_task(task->id()));
                EXPECT_TRUE(task->wait_for(std::chrono::seconds(30)));
                EXPECT_EQ(task->status(), TaskStatus::Completed);
                EXPECT_EQ(readFile(task->output_path()), response.body);
                if (entry.multi_source)
                    EXPECT_EQ(FileHasher::calculate(task->output_path(),
                                                    HashAlgorithm::SHA256), digest);
            }
        }
        const auto log = testing::internal::GetCapturedStdout();
        EXPECT_NE(log.find(std::string("HTTP plan task=1 mode=") + entry.planned),
                  std::string::npos) << log;
        EXPECT_NE(log.find(std::string("HTTP execution task=1 mode=") + entry.actual),
                  std::string::npos) << log;
    }
}

TEST_F(HttpHandlerEdgesTest, DefaultEngineProbesMetadataBeforeRangePlanning) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(3 * 1024 * 1024, 'r');
    response.support_range = true;
    response.headers.emplace_back("Accept-Ranges", "bytes");
    server().set_response("/range-probe", response);
    server().set_response("/range-known", response);

    DownloadEngine engine;
    engine.register_handler(std::make_unique<protocols::HttpHandler>());
    for (const bool known : {false, true}) {
        const auto path = known ? "/range-known" : "/range-probe";
        DownloadOptions options;
        options.output_directory = dir.file("");
        options.output_filename = known ? "known.bin" : "probe.bin";
        auto task = engine.add_task(server().url(path), options);
        ASSERT_NE(task, nullptr);
        if (known) {
            FileInfo info;
            info.url = task->url();
            info.total_size = response.body.size();
            info.supports_resume = true;
            task->set_file_info(info);
        }
        testing::internal::CaptureStdout();
        const bool started = engine.start_task(task->id());
        const bool finished = started && task->wait_for(std::chrono::seconds(20));
        const auto log = testing::internal::GetCapturedStdout();
        ASSERT_TRUE(finished);
        EXPECT_EQ(task->status(), TaskStatus::Completed) << task->error_message();
        EXPECT_EQ(readFile(task->output_path()), response.body);
        EXPECT_NE(log.find(" mode=ranges"), std::string::npos) << log;
        EXPECT_EQ(log.find(" mode=legacy"), std::string::npos) << log;
        EXPECT_EQ(server().count_requests(path, "HEAD"), known ? 0U : 1U);
    }
}

TEST_F(HttpHandlerEdgesTest, MetadataProbeFallsBackToStreamUnlessAuthenticationFails) {
    TempDir dir;
    DownloadEngine engine;
    engine.register_handler(std::make_unique<protocols::HttpHandler>());
    struct Case { int head_status; bool unknown_length; bool ranges; };
    const Case cases[] = {{405, false, false}, {501, false, false},
                          {200, true, true}, {200, false, false},
                          {401, false, false}, {403, false, false}};
    int index = 0;
    for (const auto& entry : cases) {
        const auto path = "/probe-fallback-" + std::to_string(index++);
        SCOPED_TRACE(path);
        FakeResponse response;
        response.body = "stream-without-usable-head-metadata";
        response.support_range = entry.ranges;
        response.no_length = entry.unknown_length;
        if (entry.ranges) response.headers.emplace_back("Accept-Ranges", "bytes");
        server().set_response(path, response);
        auto head = response;
        head.status = entry.head_status;
        server().set_head_response(path, head);

        DownloadOptions options;
        options.output_directory = dir.file("");
        options.output_filename = path.substr(1) + ".bin";
        auto task = engine.add_task(server().url(path), options);
        ASSERT_NE(task, nullptr);
        ASSERT_TRUE(engine.start_task(task->id()));
        ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
        if (entry.head_status == 401 || entry.head_status == 403) {
            EXPECT_EQ(task->status(), TaskStatus::Failed);
            EXPECT_NE(task->error_message().find(std::to_string(entry.head_status)),
                      std::string::npos);
            EXPECT_EQ(server().count_requests(path, "GET"), 0U);
            EXPECT_FALSE(std::filesystem::exists(task->output_path()));
        } else {
            EXPECT_EQ(task->status(), TaskStatus::Completed) << task->error_message();
            EXPECT_EQ(readFile(task->output_path()), response.body);
            EXPECT_EQ(server().count_requests(path, "GET"), 1U);
        }
        EXPECT_EQ(server().count_requests(path, "HEAD"), 1U);
    }
}

TEST_F(HttpHandlerEdgesTest, NativeStreamCheckpointRecordsOnlyDurablePrefix) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(4 * 1024 * 1024, 'v');
    response.headers.emplace_back("ETag", "\"prefix-v1\"");
    response.headers.emplace_back("Accept-Ranges", "bytes");
    response.support_range = true;
    server().set_response("/checkpoint", response);

    TransferSessionParameters parameters;
    parameters.task = {"checkpoint-node", 1};
    parameters.generation = 1;
    parameters.url = server().url("/checkpoint");
    parameters.output_path = dir.file("checkpoint.bin");
    parameters.options.pull_multi_source = true;
    parameters.options.resume_enabled = true;
    parameters.options.max_connections = 1;
    parameters.file_info.url = parameters.url;
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.supports_resume = true;
    TransferWriteBarrier writes;
    bool paused = false;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) {
            if (event.kind == TransferEventKind::Progress &&
                event.downloaded >= 2 * 1024 * 1024) {
                paused = true;
                writes.pause_and_wait();
            }
        });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);
    session->run(emitter, writes, [&] { return paused; });
    ASSERT_TRUE(paused);
    session.reset();

    const auto temp = parameters.output_path + ".falcon.tmp";
    const auto sidecar = temp + ".stream-checkpoint";
    Bytes prefix = 0, total = 0;
    std::string scope, etag;
    std::ifstream record(sidecar);
    ASSERT_TRUE(record >> prefix >> total >> std::quoted(scope) >> std::quoted(etag));
    EXPECT_GT(prefix, 0U);
    EXPECT_LT(prefix, total);
    EXPECT_EQ(total, response.body.size());
    EXPECT_EQ(etag, "\"prefix-v1\"");
    EXPECT_EQ(scope, FileHasher::calculate(parameters.url.data(), parameters.url.size(),
                                           HashAlgorithm::SHA256));
    const auto saved = readFile(temp);
    ASSERT_GE(saved.size(), prefix);
    EXPECT_EQ(saved.substr(0, prefix), response.body.substr(0, prefix));
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
    const auto checkpoint = readFile(sidecar);
    ++parameters.generation;
    ASSERT_NE(handler()->create_session(parameters), nullptr);
    EXPECT_EQ(readFile(sidecar), checkpoint);
}

TEST_F(HttpHandlerEdgesTest, NativeStreamResumesOnlyMissingSuffix) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(2 * 1024 * 1024, 'a') + std::string(1024 * 1024, 'b');
    response.support_range = true;
    response.headers.emplace_back("ETag", "\"resume-v1\"");
    response.headers.emplace_back("Accept-Ranges", "bytes");
    response.if_range_guard = "\"resume-v1\"";
    server().set_response("/resume-native", response);
    const Bytes prefix = 1024 * 1024;
    TransferSessionParameters parameters;
    parameters.task = {"resume-node", 2};
    parameters.generation = 2;
    parameters.url = server().url("/resume-native");
    parameters.output_path = dir.file("resume-native.bin");
    parameters.options.resume_enabled = true;
    parameters.options.pull_multi_source = true;
    parameters.options.max_connections = 1;
    parameters.file_info.url = parameters.url;
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.supports_resume = true;
    const auto temp = parameters.output_path + ".falcon.tmp";
    writeFile(temp, response.body.substr(0, prefix) + "uncommitted-tail");
    {
        std::ofstream record(temp + ".stream-checkpoint");
        record << prefix << ' ' << response.body.size() << ' '
               << std::quoted(FileHasher::calculate(parameters.url.data(), parameters.url.size(),
                                                    HashAlgorithm::SHA256))
               << ' ' << std::quoted(response.if_range_guard) << '\n';
    }
    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);
    TransferWriteBarrier writes;
    int completed = 0;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) {
            if (event.kind == TransferEventKind::Completed) ++completed;
        });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    session->run(emitter, writes, [] { return false; });
    EXPECT_EQ(completed, 1);
    EXPECT_EQ(readFile(parameters.output_path), response.body);
    const auto requests = server().requests();
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_EQ(requests[0].headers.at("range"),
              "bytes=" + std::to_string(prefix) + "-" + std::to_string(response.body.size() - 1));
    EXPECT_EQ(requests[0].headers.at("if-range"), response.if_range_guard);
    EXPECT_FALSE(std::filesystem::exists(temp + ".stream-checkpoint"));
}

TEST_F(HttpHandlerEdgesTest, NativeStreamRejectsIncompatibleResumeBeforePublishing) {
    TempDir dir;
    const std::string body = std::string(4096, 'n');
    for (int mode = 0; mode < 3; ++mode) {
        SCOPED_TRACE(mode);
        const auto path = "/invalid-resume-" + std::to_string(mode);
        FakeResponse response;
        response.body = body;
        response.headers.emplace_back("ETag", mode == 0 ? "\"new\"" : "\"old\"");
        response.support_range = mode == 0;
        if (mode == 2) {
            response.status = 206;
            response.body = body.substr(1024);
            response.headers.emplace_back("Content-Range", "bytes 0-3071/4096");
        }
        server().set_response(path, response);
        TransferSessionParameters parameters;
        parameters.task = {"invalid-resume", static_cast<TaskId>(mode + 1)};
        parameters.generation = 1;
        parameters.url = server().url(path);
        parameters.output_path = dir.file("invalid-" + std::to_string(mode) + ".bin");
        parameters.options.resume_enabled = true;
        parameters.options.max_retries = 0;
        parameters.options.pull_multi_source = true;
        parameters.options.max_connections = 1;
        parameters.file_info.total_size = body.size();
        parameters.file_info.supports_resume = true;
        const auto temp = parameters.output_path + ".falcon.tmp";
        writeFile(temp, std::string(1024, 'o'));
        {
            std::ofstream record(temp + ".stream-checkpoint");
            record << 1024 << ' ' << body.size() << ' '
                   << std::quoted(FileHasher::calculate(parameters.url.data(), parameters.url.size(),
                                                        HashAlgorithm::SHA256))
                   << ' ' << std::quoted(std::string("\"old\"")) << '\n';
        }
        auto session = handler()->create_session(parameters);
        ASSERT_NE(session, nullptr);
        TransferWriteBarrier writes;
        TransferEventGate gate(parameters.task, parameters.generation, [](const auto&) {});
        TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
        EXPECT_THROW(session->run(emitter, writes, [] { return false; }), NetworkException);
        EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
        EXPECT_FALSE(std::filesystem::exists(temp + ".stream-checkpoint"));
        EXPECT_EQ(std::filesystem::file_size(temp), 0U);

        response.status = 200;
        response.body = body;
        response.headers = {{"ETag", "\"new\""}};
        server().set_response(path, response);
        ++parameters.generation;
        session = handler()->create_session(parameters);
        TransferWriteBarrier retry_writes;
        TransferEventGate retry_gate(parameters.task, parameters.generation, [](const auto&) {});
        TransferEventEmitter retry_events(parameters.task, parameters.generation, retry_gate);
        ASSERT_NO_THROW(session->run(retry_events, retry_writes, [] { return false; }));
        EXPECT_EQ(readFile(parameters.output_path), body);
        auto requests = server().requests();
        ASSERT_FALSE(requests.empty());
        EXPECT_EQ(requests.back().headers.count("range"), 0U);
    }
}

TEST_F(HttpHandlerEdgesTest, NativeStreamRetriesAndCancelsBackoff) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(3 * 1024 * 1024, 'z');
    response.support_range = true;
    response.headers.emplace_back("ETag", "\"retry-v1\"");
    response.headers.emplace_back("Accept-Ranges", "bytes");
    response.if_range_guard = "\"retry-v1\"";
    server().set_response("/native-retry", response);
    server().set_abort_after("/native-retry", 2 * 1024 * 1024);
    TransferSessionParameters parameters;
    parameters.task = {"retry-node", 1};
    parameters.generation = 1;
    parameters.url = server().url("/native-retry");
    parameters.output_path = dir.file("retry.bin");
    parameters.options.resume_enabled = true;
    parameters.options.pull_multi_source = true;
    parameters.options.max_connections = 1;
    parameters.options.max_retries = 1;
    parameters.options.retry_delay_seconds = 0;
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.supports_resume = true;
    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);
    int completed = 0;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) {
            if (event.kind == TransferEventKind::Completed) ++completed;
        });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    ASSERT_NO_THROW(session->run(emitter, writes, [] { return false; }));
    EXPECT_EQ(readFile(parameters.output_path), response.body);
    EXPECT_EQ(completed, 1);
    EXPECT_EQ(server().count_requests("/native-retry", "GET"), 2U);

    FakeResponse failure;
    failure.status = 503;
    server().set_response("/native-unavailable", failure);
    parameters.url = server().url("/native-unavailable");
    parameters.output_path = dir.file("unavailable.bin");
    parameters.options.retry_delay_seconds = 0;
    session = handler()->create_session(parameters);
    TransferEventGate fail_gate(parameters.task, parameters.generation, [](const auto&) {});
    TransferEventEmitter fail_events(parameters.task, parameters.generation, fail_gate);
    TransferWriteBarrier fail_writes;
    EXPECT_THROW(session->run(fail_events, fail_writes, [] { return false; }), NetworkException);
    EXPECT_EQ(server().count_requests("/native-unavailable", "GET"), 2U);
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));

    server().set_response("/native-engine-failure", failure);
    struct FailedCounter final : IEventListener {
        std::atomic<int> failed{0};
        void on_status_changed(TaskId, TaskStatus, TaskStatus next) override {
            if (next == TaskStatus::Failed) ++failed;
        }
    } counter;
    {
        DownloadEngine engine;
        engine.add_listener(&counter);
        engine.register_handler(std::make_unique<protocols::HttpHandler>());
        DownloadOptions options;
        options.resume_enabled = false;
        options.max_connections = 1;
        options.max_retries = 1;
        options.retry_delay_seconds = 0;
        options.output_directory = dir.file("");
        options.output_filename = "engine-failure.bin";
        auto task = engine.add_task(server().url("/native-engine-failure"), options);
        ASSERT_NE(task, nullptr);
        ASSERT_TRUE(engine.start_task(task->id()));
        ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
        EXPECT_EQ(task->status(), TaskStatus::Failed);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (counter.failed.load() == 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(counter.failed.load(), 1);
    EXPECT_EQ(server().count_requests("/native-engine-failure", "GET"), 2U);

    server().set_response("/native-cancel-backoff", failure);
    parameters.url = server().url("/native-cancel-backoff");
    parameters.output_path = dir.file("cancel-backoff.bin");
    parameters.options.retry_delay_seconds = 10;
    session = handler()->create_session(parameters);
    TransferEventGate cancel_gate(parameters.task, parameters.generation, [](const auto&) {});
    TransferEventEmitter cancel_events(parameters.task, parameters.generation, cancel_gate);
    TransferWriteBarrier cancel_writes;
    std::atomic<bool> cancelled{false};
    std::thread canceller([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (server().count_requests("/native-cancel-backoff", "GET") == 0 &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        cancelled.store(true);
    });
    EXPECT_NO_THROW(session->run(cancel_events, cancel_writes, [&] { return cancelled.load(); }));
    canceller.join();
    EXPECT_EQ(server().count_requests("/native-cancel-backoff", "GET"), 1U);
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
}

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

TEST_F(HttpHandlerEdgesTest, NativeStreamSessionPublishesVerifiedOutput) {
    TempDir dir;
    FakeResponse response;
    response.body = "native-session-body";
    server().set_response("/native-session", response);

    TransferSessionParameters parameters;
    parameters.task = {"http-session-test", 1};
    parameters.generation = 1;
    parameters.url = server().url("/native-session");
    parameters.output_path = dir.file("native.bin");
    parameters.options.resume_enabled = false;
    parameters.options.max_connections = 1;
    parameters.file_info.url = parameters.url;
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);

    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);
    std::vector<TransferEvent> events;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) { events.push_back(event); });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    session->run(emitter, writes, [] { return false; });

    EXPECT_EQ(readFile(parameters.output_path), response.body);
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().kind, TransferEventKind::Completed);
    ASSERT_TRUE(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Verification &&
               event.verification_info &&
               event.verification_info->status == VerificationStatus::Passed;
    }));
}

TEST_F(HttpHandlerEdgesTest, ResumeModeUsesNativeSessionProvider) {
    TransferSessionParameters parameters;
    parameters.task = {"http-legacy-session-test", 1};
    parameters.generation = 1;
    parameters.url = "http://127.0.0.1:1/metadata-required";
    parameters.output_path = "http-legacy-session-test.bin";
    parameters.options.resume_enabled = true;
    parameters.options.max_connections = 4;

    EXPECT_NE(handler()->create_session(parameters), nullptr);
}

TEST_F(HttpHandlerEdgesTest, TaskManagerRunsNativeHttpStreamSession) {
    TempDir dir;
    FakeResponse response;
    response.body = "http-session-task-manager";
    server().set_response("/task-manager-session", response);

    TaskManagerConfig config;
    config.node_id = "http-session-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    DownloadOptions options;
    options.resume_enabled = false;
    options.max_connections = 1;
    auto task = std::make_shared<DownloadTask>(801,
        server().url("/task-manager-session"), options);
    task->set_output_path(dir.file("task-manager.bin"));
    FileInfo info;
    info.url = task->url();
    info.total_size = response.body.size();
    info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);
    task->set_file_info(info);
    task->set_handler(std::make_shared<protocols::HttpHandler>());
    ASSERT_EQ(manager.add_task(task), 801U);
    ASSERT_TRUE(manager.start_task(801));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{3}));

    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(readFile(task->output_path()), response.body);
    ASSERT_TRUE(task->get_verification().has_value());
    EXPECT_EQ(task->get_verification()->status, VerificationStatus::Passed);
    manager.stop();
}

TEST_F(HttpHandlerEdgesTest, NativeStreamSessionRejectsWrongDigestBeforePublish) {
    TempDir dir;
    FakeResponse response;
    response.body = "must-not-be-published";
    server().set_response("/bad-session-digest", response);

    TransferSessionParameters parameters;
    parameters.task = {"http-session-test", 2};
    parameters.generation = 1;
    parameters.url = server().url("/bad-session-digest");
    parameters.output_path = dir.file("bad-digest.bin");
    parameters.options.resume_enabled = false;
    parameters.options.max_connections = 1;
    parameters.file_info.expected_sha256 = std::string(64, '0');
    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);

    std::vector<TransferEvent> events;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) { events.push_back(event); });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    EXPECT_THROW(session->run(emitter, writes, [] { return false; }),
                 DownloadFailedException);
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
    EXPECT_TRUE(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Verification &&
               event.verification_info &&
               event.verification_info->status == VerificationStatus::Failed;
    }));
}

TEST_F(HttpHandlerEdgesTest, NativeRangeSessionPublishesVerifiedOutput) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(16 * 1024 * 1024, 'r');
    response.support_range = true;
    server().set_response("/native-range-session", response);

    TransferSessionParameters parameters;
    parameters.task = {"http-range-session-test", 1};
    parameters.generation = 1;
    parameters.url = server().url("/native-range-session");
    parameters.output_path = dir.file("range.bin");
    parameters.options.resume_enabled = true;
    parameters.options.max_connections = 4;
    parameters.options.min_segment_size = 1024 * 1024;
    parameters.file_info.url = parameters.url;
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.supports_resume = true;
    parameters.file_info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);

    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);
    std::vector<TransferEvent> events;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) { events.push_back(event); });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    session->run(emitter, writes, [] { return false; });

    EXPECT_EQ(readFile(parameters.output_path), response.body);
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().kind, TransferEventKind::Completed);
    EXPECT_TRUE(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Verification &&
               event.verification_info &&
               event.verification_info->status == VerificationStatus::Passed;
    }));
}

TEST_F(HttpHandlerEdgesTest, NativeRangeSessionRejectsWrongDigestBeforePublish) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(2 * 1024 * 1024, 'x');
    response.support_range = true;
    server().set_response("/native-range-bad-digest", response);

    TransferSessionParameters parameters;
    parameters.task = {"http-range-session-test", 2};
    parameters.generation = 1;
    parameters.url = server().url("/native-range-bad-digest");
    parameters.output_path = dir.file("range-bad-digest.bin");
    parameters.options.resume_enabled = true;
    parameters.options.max_connections = 4;
    parameters.options.min_segment_size = 1024 * 1024;
    parameters.file_info.url = parameters.url;
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.supports_resume = true;
    parameters.file_info.expected_sha256 = std::string(64, '0');

    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);
    std::vector<TransferEvent> events;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) { events.push_back(event); });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    EXPECT_THROW(session->run(emitter, writes, [] { return false; }),
                 DownloadFailedException);
    EXPECT_FALSE(std::filesystem::exists(parameters.output_path));
    EXPECT_TRUE(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Verification &&
               event.verification_info &&
               event.verification_info->status == VerificationStatus::Failed;
    }));
}

TEST_F(HttpHandlerEdgesTest, TaskManagerRunsNativeHttpP2spSession) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(1024 * 1024, 'p');
    response.support_range = true;
    server().set_response("/p2sp-task", response);
    server().set_response("/p2sp-mirror", response);

    protocols::set_pull_source_provider([this](const std::string&) {
        return std::vector<std::string>{server().url("/p2sp-mirror")};
    });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    TaskManagerConfig config;
    config.node_id = "http-p2sp-session-node";
    config.cleanup_interval = std::chrono::seconds{0};
    struct TerminalCounter final : IEventListener {
        std::atomic<int> completed_callbacks{0};
        std::atomic<int> completed_status_changes{0};
        void on_completed(TaskId, const std::string&) override {
            completed_callbacks.fetch_add(1);
        }
        void on_status_changed(TaskId, TaskStatus, TaskStatus next) override {
            if (next == TaskStatus::Completed)
                completed_status_changes.fetch_add(1);
        }
    } terminal_counter;
    EventDispatcher dispatcher;
    dispatcher.add_listener(&terminal_counter);
    dispatcher.start();
    TaskManager manager(config, &dispatcher);
    manager.start();

    DownloadOptions options;
    options.pull_multi_source = true;
    options.resume_enabled = true;
    options.max_connections = 2;
    auto task = std::make_shared<DownloadTask>(803,
        server().url("/p2sp-task"), options);
    task->set_output_path(dir.file("p2sp.bin"));
    FileInfo info;
    info.url = task->url();
    info.total_size = response.body.size();
    info.supports_resume = true;
    info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);
    task->set_file_info(info);
    task->set_handler(std::make_shared<protocols::HttpHandler>());
    ASSERT_EQ(manager.add_task(task), 803U);
    ASSERT_TRUE(manager.start_task(803));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{10}));

    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(readFile(task->output_path()), response.body);
    ASSERT_TRUE(task->get_verification().has_value());
    EXPECT_EQ(task->get_verification()->status, VerificationStatus::Passed);
    manager.stop();
    dispatcher.stop(true);
    EXPECT_EQ(terminal_counter.completed_callbacks.load(), 1);
    EXPECT_EQ(terminal_counter.completed_status_changes.load(), 1);
}

TEST_F(HttpHandlerEdgesTest, TaskManagerProbesMetadataBeforeP2spDiscovery) {
    TempDir dir;
    FakeResponse response;
    response.body = "metadata-probe-download-body";
    response.support_range = true;
    response.headers.emplace_back("Accept-Ranges", "bytes");
    server().set_response("/p2sp-metadata-origin", response);
    server().set_response("/p2sp-metadata-mirror", response);
    server().set_response("/p2sp-metadata-default", response);
    const auto digest = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);
    std::string requested_digest;
    int provider_calls = 0;
    protocols::set_pull_source_provider(
        [this, &requested_digest, &provider_calls](const std::string& value) {
            ++provider_calls;
            requested_digest = value;
            return std::vector<std::string>{
                server().url("/p2sp-metadata-mirror")};
        });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    TaskManagerConfig config;
    config.node_id = "http-p2sp-metadata-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    DownloadOptions options;
    options.pull_multi_source = true;
    options.expected_sha256 = digest;
    options.max_connections = 2;
    auto task = std::make_shared<DownloadTask>(806,
        server().url("/p2sp-metadata-origin"), options);
    task->set_output_path(dir.file("p2sp-metadata.bin"));
    task->set_handler(std::make_shared<protocols::HttpHandler>());
    ASSERT_EQ(manager.add_task(task), 806U);
    ASSERT_TRUE(manager.start_task(806));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{10}));

    EXPECT_EQ(task->status(), TaskStatus::Completed) << task->error_message();
    EXPECT_GT(task->file_info().total_size, 0U);
    EXPECT_TRUE(task->file_info().supports_resume);
    EXPECT_TRUE(task->options().pull_multi_source);
    EXPECT_EQ(task->options().expected_sha256, digest);
    EXPECT_EQ(task->file_info().expected_sha256, digest);
    EXPECT_EQ(requested_digest, digest);
    // The metadata-planning session may issue a HEAD before discovery, so
    // the exact per-path probe count is an implementation detail. What the
    // contract requires is that both candidate paths were exercised and the
    // provider saw the caller digest.
    const auto mirror_requests_after_p2sp =
        server().count_requests("/p2sp-metadata-mirror");
    EXPECT_GE(mirror_requests_after_p2sp, 1U);
    EXPECT_GE(server().count_requests("/p2sp-metadata-origin"), 1U);
    EXPECT_EQ(readFile(task->output_path()), response.body);
    ASSERT_TRUE(task->get_verification().has_value());
    EXPECT_EQ(task->get_verification()->status, VerificationStatus::Passed);

    DownloadOptions default_options;
    default_options.max_connections = 1;
    default_options.resume_enabled = false;
    auto default_task = std::make_shared<DownloadTask>(807,
        server().url("/p2sp-metadata-default"), default_options);
    default_task->set_output_path(dir.file("p2sp-metadata-default.bin"));
    default_task->set_handler(std::make_shared<protocols::HttpHandler>());
    ASSERT_EQ(manager.add_task(default_task), 807U);
    ASSERT_TRUE(manager.start_task(807));
    ASSERT_TRUE(default_task->wait_for(std::chrono::seconds{10}));
    EXPECT_EQ(default_task->status(), TaskStatus::Completed)
        << default_task->error_message();
    EXPECT_EQ(provider_calls, 1);
    EXPECT_EQ(server().count_requests("/p2sp-metadata-mirror"),
              mirror_requests_after_p2sp);
    EXPECT_EQ(readFile(default_task->output_path()), response.body);
    manager.stop();
}

TEST_F(HttpHandlerEdgesTest, TaskManagerRunsNativeHttpP2spShards) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(9 * 1024 * 1024, 's');
    response.support_range = true;
    server().set_response("/p2sp-shard-task", response);
    server().set_response("/p2sp-shard-mirror", response);

    protocols::set_pull_source_provider([this](const std::string&) {
        return std::vector<std::string>{server().url("/p2sp-shard-mirror")};
    });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    TaskManagerConfig config;
    config.node_id = "http-p2sp-shard-session-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    DownloadOptions options;
    options.pull_multi_source = true;
    options.resume_enabled = true;
    options.max_connections = 2;
    auto task = std::make_shared<DownloadTask>(804,
        server().url("/p2sp-shard-task"), options);
    task->set_output_path(dir.file("p2sp-shards.bin"));
    FileInfo info;
    info.url = task->url();
    info.total_size = response.body.size();
    info.supports_resume = true;
    info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);
    task->set_file_info(info);
    task->set_handler(std::make_shared<protocols::HttpHandler>());
    ASSERT_EQ(manager.add_task(task), 804U);
    ASSERT_TRUE(manager.start_task(804));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{30}));

    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(readFile(task->output_path()), response.body);
    ASSERT_TRUE(task->get_verification().has_value());
    EXPECT_EQ(task->get_verification()->status, VerificationStatus::Passed);
    manager.stop();
}

TEST_F(HttpHandlerEdgesTest, TaskManagerPausesAndResumesNativeP2spBitmap) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(17 * 1024 * 1024, 'b');
    response.support_range = true;
    server().set_response("/p2sp-bitmap-task", response);
    server().set_response("/p2sp-bitmap-mirror", response);
    server().set_slow_body("/p2sp-bitmap-task", 5000, 64 * 1024);
    server().set_slow_body("/p2sp-bitmap-mirror", 5000, 64 * 1024);

    protocols::set_pull_source_provider([this](const std::string&) {
        return std::vector<std::string>{server().url("/p2sp-bitmap-mirror")};
    });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    std::mutex bitmap_mutex;
    std::vector<protocols::PullSegmentRecord> bitmap;
    protocols::set_pull_segment_store({
        [&](const std::string& key) {
            std::lock_guard<std::mutex> lock(bitmap_mutex);
            return key == "805:sha256:" + FileHasher::calculate(
                       response.body.data(), response.body.size(),
                       HashAlgorithm::SHA256)
                ? bitmap : std::vector<protocols::PullSegmentRecord>{};
        },
        [&](const std::string&, const protocols::PullSegmentRecord& row) {
            std::lock_guard<std::mutex> lock(bitmap_mutex);
            bitmap.erase(std::remove_if(bitmap.begin(), bitmap.end(),
                [&](const auto& item) { return item.offset == row.offset; }),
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

    TaskManagerConfig config;
    config.node_id = "http-p2sp-bitmap-session-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    DownloadOptions options;
    options.pull_multi_source = true;
    options.resume_enabled = true;
    options.max_connections = 2;
    auto task = std::make_shared<DownloadTask>(805,
        server().url("/p2sp-bitmap-task"), options);
    task->set_output_path(dir.file("p2sp-bitmap.bin"));
    FileInfo info;
    info.url = task->url();
    info.total_size = response.body.size();
    info.supports_resume = true;
    info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);
    task->set_file_info(info);
    task->set_handler(std::make_shared<protocols::HttpHandler>());
    ASSERT_EQ(manager.add_task(task), 805U);
    ASSERT_TRUE(manager.start_task(805));

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(20);
    for (;;) {
        bool has_checkpoint = false;
        {
            std::lock_guard<std::mutex> lock(bitmap_mutex);
            has_checkpoint = !bitmap.empty();
        }
        if (has_checkpoint &&
            task->downloaded_bytes() >= 8 * 1024 * 1024 + 128 * 1024) break;
        if (std::chrono::steady_clock::now() >= deadline ||
            (task->status() != TaskStatus::Pending &&
             task->status() != TaskStatus::Preparing &&
             task->status() != TaskStatus::Downloading)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_EQ(task->status(), TaskStatus::Downloading);
    ASSERT_GE(task->downloaded_bytes(), 8 * 1024 * 1024 + 128 * 1024);
    ASSERT_TRUE(manager.pause_task(805));
    EXPECT_EQ(task->status(), TaskStatus::Paused);
    {
        std::lock_guard<std::mutex> lock(bitmap_mutex);
        ASSERT_GE(bitmap.size(), 1u);
    }

    ASSERT_TRUE(manager.resume_task(805));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(readFile(task->output_path()), response.body);
    {
        std::lock_guard<std::mutex> lock(bitmap_mutex);
        EXPECT_TRUE(bitmap.empty());
    }
    manager.stop();
}

TEST_F(HttpHandlerEdgesTest, TaskManagerCancelsNativeHttpP2spSession) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(3 * 1024 * 1024, 'c');
    response.support_range = true;
    server().set_response("/p2sp-cancel-task", response);
    server().set_response("/p2sp-cancel-mirror", response);
    server().set_slow_body("/p2sp-cancel-task", 10000, 16 * 1024);
    server().set_slow_body("/p2sp-cancel-mirror", 10000, 16 * 1024);

    protocols::set_pull_source_provider([this](const std::string&) {
        return std::vector<std::string>{server().url("/p2sp-cancel-mirror")};
    });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    TaskManagerConfig config;
    config.node_id = "http-p2sp-cancel-session-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    DownloadOptions options;
    options.pull_multi_source = true;
    options.resume_enabled = true;
    options.max_connections = 2;
    auto task = std::make_shared<DownloadTask>(806,
        server().url("/p2sp-cancel-task"), options);
    task->set_output_path(dir.file("p2sp-cancel.bin"));
    FileInfo info;
    info.url = task->url();
    info.total_size = response.body.size();
    info.supports_resume = true;
    info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);
    task->set_file_info(info);
    task->set_handler(std::make_shared<protocols::HttpHandler>());
    ASSERT_EQ(manager.add_task(task), 806U);
    ASSERT_TRUE(manager.start_task(806));

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(10);
    while (task->downloaded_bytes() == 0 &&
           std::chrono::steady_clock::now() < deadline &&
           (task->status() == TaskStatus::Pending ||
            task->status() == TaskStatus::Preparing ||
            task->status() == TaskStatus::Downloading)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_GT(task->downloaded_bytes(), 0u);
    ASSERT_TRUE(manager.cancel_task(806));
    EXPECT_EQ(task->status(), TaskStatus::Cancelled);
    EXPECT_FALSE(std::filesystem::exists(task->output_path()));
    manager.stop();
}

TEST_F(HttpHandlerEdgesTest, TaskManagerFailsOverP2spSourceInSession) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(2 * 1024 * 1024, 'f');
    response.support_range = true;
    FakeResponse failed = response;
    failed.status = 500;
    failed.status_text = "Injected Failure";
    server().set_script("/p2sp-failover-task", {response, failed, failed});
    server().set_response("/p2sp-failover-mirror", response);
    server().set_slow_body("/p2sp-failover-mirror", 5000, 16 * 1024);

    protocols::set_pull_source_provider([this](const std::string&) {
        return std::vector<std::string>{server().url("/p2sp-failover-mirror")};
    });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    TaskManagerConfig config;
    config.node_id = "http-p2sp-failover-session-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();

    DownloadOptions options;
    options.pull_multi_source = true;
    options.resume_enabled = true;
    options.max_connections = 2;
    auto task = std::make_shared<DownloadTask>(807,
        server().url("/p2sp-failover-task"), options);
    task->set_output_path(dir.file("p2sp-failover.bin"));
    FileInfo info;
    info.url = task->url();
    info.total_size = response.body.size();
    info.supports_resume = true;
    info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);
    task->set_file_info(info);
    task->set_handler(std::make_shared<protocols::HttpHandler>());
    ASSERT_EQ(manager.add_task(task), 807U);
    ASSERT_TRUE(manager.start_task(807));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(20)));

    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(readFile(task->output_path()), response.body);
    const auto requests = server().requests();
    const auto failed_source_requests = std::count_if(
        requests.begin(), requests.end(), [](const auto& request) {
            return request.path == "/p2sp-failover-task";
        });
    const auto mirror_requests = std::count_if(
        requests.begin(), requests.end(), [](const auto& request) {
            return request.path == "/p2sp-failover-mirror";
        });
    EXPECT_GE(failed_source_requests, 2);
    EXPECT_GE(mirror_requests, 2);
    manager.stop();
}

TEST_F(HttpHandlerEdgesTest, NativeP2spSessionAccountsSharedBudgets) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(9 * 1024 * 1024, 'q');
    response.support_range = true;
    server().set_response("/p2sp-budget-task", response);
    server().set_response("/p2sp-budget-mirror", response);
    protocols::set_pull_source_provider([this](const std::string&) {
        return std::vector<std::string>{server().url("/p2sp-budget-mirror")};
    });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    TransferSessionParameters parameters;
    parameters.task = {"p2sp-budget-node", 808};
    parameters.generation = 1;
    parameters.url = server().url("/p2sp-budget-task");
    parameters.output_path = dir.file("p2sp-budget.bin");
    parameters.options.pull_multi_source = true;
    parameters.options.resume_enabled = true;
    parameters.options.max_connections = 2;
    parameters.file_info.url = parameters.url;
    parameters.file_info.total_size = response.body.size();
    parameters.file_info.supports_resume = true;
    parameters.file_info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);
    parameters.flow_budget = std::make_shared<DataFlowBudget>(2, 2, 2);
    parameters.write_buffer_budget =
        std::make_shared<PendingWriteBudget>(256 * 1024, 128 * 1024);
    parameters.bandwidth_budget =
        std::make_shared<BandwidthBudget>(0, 256 * 1024);

    auto session = handler()->create_session(parameters);
    ASSERT_NE(session, nullptr);
    const auto capabilities = session->capabilities();
    EXPECT_TRUE(capabilities.per_flow_budget);
    EXPECT_TRUE(capabilities.session_rate_limit);
    EXPECT_TRUE(capabilities.pending_write_backpressure);

    std::vector<TransferEvent> events;
    TransferEventGate gate(parameters.task, parameters.generation,
        [&](const TransferEvent& event) { events.push_back(event); });
    TransferEventEmitter emitter(parameters.task, parameters.generation, gate);
    TransferWriteBarrier writes;
    session->run(emitter, writes, [] { return false; });

    EXPECT_EQ(readFile(parameters.output_path), response.body);
    EXPECT_EQ(parameters.flow_budget->active(), 0u);
    EXPECT_EQ(parameters.write_buffer_budget->used_bytes(), 0u);
    EXPECT_EQ(parameters.bandwidth_budget->consumed_bytes(), response.body.size());
    EXPECT_EQ(std::count_if(events.begin(), events.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Completed ||
               event.kind == TransferEventKind::Failed ||
               event.kind == TransferEventKind::Cancelled;
    }), 1);
    EXPECT_EQ(std::count_if(events.begin(), events.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Completed;
    }), 1);
}

TEST_F(HttpHandlerEdgesTest, TaskManagerJoinsLateSourceIntoNativeP2spSession) {
    TempDir dir;
    FakeResponse response;
    response.body = std::string(17 * 1024 * 1024, 'j');
    response.support_range = true;
    server().set_response("/p2sp-join-task", response);
    server().set_response("/p2sp-join-mirror", response);
    server().set_response("/p2sp-join-late", response);
    server().set_slow_body("/p2sp-join-task", 5000, 64 * 1024);
    server().set_slow_body("/p2sp-join-mirror", 5000, 64 * 1024);
    server().set_slow_body("/p2sp-join-late", 5000, 64 * 1024);
    protocols::set_pull_source_provider([this](const std::string&) {
        return std::vector<std::string>{server().url("/p2sp-join-mirror")};
    });
    struct ProviderReset {
        ~ProviderReset() { protocols::set_pull_source_provider(nullptr); }
    } reset_provider;

    TaskManagerConfig config;
    config.node_id = "http-p2sp-join-session-node";
    config.cleanup_interval = std::chrono::seconds{0};
    TaskManager manager(config);
    manager.start();
    DownloadOptions options;
    options.pull_multi_source = true;
    options.resume_enabled = true;
    options.max_connections = 2;
    auto task = std::make_shared<DownloadTask>(809,
        server().url("/p2sp-join-task"), options);
    task->set_output_path(dir.file("p2sp-join.bin"));
    FileInfo info;
    info.url = task->url();
    info.total_size = response.body.size();
    info.supports_resume = true;
    info.expected_sha256 = FileHasher::calculate(
        response.body.data(), response.body.size(), HashAlgorithm::SHA256);
    const auto digest = info.expected_sha256;
    task->set_file_info(info);
    task->set_handler(std::make_shared<protocols::HttpHandler>());
    ASSERT_EQ(manager.add_task(task), 809U);
    ASSERT_TRUE(manager.start_task(809));

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(10);
    while (task->downloaded_bytes() == 0 &&
           std::chrono::steady_clock::now() < deadline &&
           (task->status() == TaskStatus::Pending ||
            task->status() == TaskStatus::Preparing ||
            task->status() == TaskStatus::Downloading)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ASSERT_GT(task->downloaded_bytes(), 0u);
    protocols::PullSource late;
    late.kind = protocols::PullSource::Kind::MirrorUrl;
    late.url = server().url("/p2sp-join-late");
    late.origin = "late-mirror";
    late.accept_ranges = true;
    ASSERT_GE(protocols::SegmentedPuller::add_source_for_resource(digest,
                                                                  std::move(late)), 1);
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(40)));
    EXPECT_EQ(task->status(), TaskStatus::Completed) << task->error_message();
    EXPECT_TRUE(readFile(task->output_path()) == response.body);
    const auto requests = server().requests();
    EXPECT_GE(std::count_if(requests.begin(), requests.end(), [](const auto& request) {
        return request.path == "/p2sp-join-late";
    }), 1);
    manager.stop();
}


//==============================================================================
// get_file_info：响应头解析与 filename 推导
//==============================================================================

TEST_F(HttpHandlerEdgesTest, GetFileInfoParsesMetadataAndQuotedFilename) {
    FakeResponse resp;
    resp.headers = {
        {"Content-Type", "application/octet-stream"},
        {"Accept-Ranges", "bytes"},
        {"Content-Disposition", "attachment; filename=\"report data.bin\"; size=9"},
    };
    resp.body = "0123456789";
    server().set_response("/file.bin", resp);

    const auto info = handler()->get_file_info(server().url("/file.bin"), {});
    EXPECT_EQ(info.url, server().url("/file.bin"));
    EXPECT_EQ(info.total_size, 10u);
    EXPECT_EQ(info.content_type, "application/octet-stream");
    EXPECT_TRUE(info.supports_resume);
    EXPECT_EQ(info.filename, "report data.bin");
}

TEST_F(HttpHandlerEdgesTest, GetFileInfoParsesUnquotedFilename) {
    FakeResponse resp;
    resp.headers = {
        {"Content-Disposition", "attachment; filename=plain.bin; foo=bar"},
    };
    server().set_response("/anything", resp);

    const auto info = handler()->get_file_info(server().url("/anything"), {});
    EXPECT_EQ(info.filename, "plain.bin");
}

// ETag / Last-Modified 响应头解析：If-Range 验证器与条件下载均消费
// 这两个字段（parse_header 的 ETag / Last-Modified 分支）。
TEST_F(HttpHandlerEdgesTest, GetFileInfoParsesEtagAndLastModified) {
    FakeResponse resp;
    resp.headers = {
        {"Accept-Ranges", "bytes"},
        {"ETag", "\"v2\""},
        {"Last-Modified", "Mon, 01 Jan 2026 00:00:00 GMT"},
    };
    resp.body = "abcdef";
    server().set_response("/meta.bin", resp);

    const auto info = handler()->get_file_info(server().url("/meta.bin"), {});
    EXPECT_EQ(info.total_size, 6u);
    EXPECT_TRUE(info.supports_resume);
}

TEST_F(HttpHandlerEdgesTest, GetFileInfoDerivesFilenameFromUrl) {
    // 无 Content-Disposition：从 URL basename 推导并剥除 query
    FakeResponse resp;
    server().set_response("/path/to/archive.tar.gz", resp);
    EXPECT_EQ(handler()->get_file_info(server().url("/path/to/archive.tar.gz?token=x"), {}).filename,
              "archive.tar.gz");

    // 无 basename（URL 以 / 结尾）：默认 "download"
    server().set_response("/", resp);
    EXPECT_EQ(handler()->get_file_info(server().url("/"), {}).filename, "download");
}

TEST_F(HttpHandlerEdgesTest, GetFileInfoConnectionRefusedThrows) {
    HttpTestServer dead;
    dead.start();
    const int dead_port = dead.port();
    dead.stop();  // 端口已释放，connect 立即被拒

    EXPECT_THROW(handler()->get_file_info("http://127.0.0.1:" + std::to_string(dead_port) + "/f", {}),
                 NetworkException);
}

//==============================================================================
// curl 选项传播（服务器侧观测）
//==============================================================================

TEST_F(HttpHandlerEdgesTest, OptionsPropagateToRequests) {
    TempDir dir;
    // 一条真实 cookie：激活的 cookie 引擎会在请求里携带它，
    // 并在 handle 清理时把会话 cookie 写回 COOKIEJAR
    writeFile(dir.file("cookies.txt"),
              "# Netscape HTTP Cookie File\n"
              "127.0.0.1\tFALSE\t/\tFALSE\t0\ttestcookie\ttestvalue\n");

    FakeResponse resp;
    resp.body = "opts";
    server().set_response("/opt", resp);

    DownloadOptions options;
    options.user_agent = "Falcon-Edge/1.0";
    options.referer = "https://referrer.example.com/page";
    options.cookie_file = dir.file("cookies.txt");
    options.cookie_jar = dir.file("jar.txt");
    options.verify_ssl = false;  // 明文回环下无操作，仅覆盖设置分支
    options.headers = {{"X-Falcon-Test", "edge-payload"}};

    // DLC-102c：curl 选项接线改由原生流会话复测（旧 download_single 同源
    // 的 apply_common_curl_options），成品与请求头断言原样保留
    auto parameters = streamParameters(
        "http-options", 201, server().url("/opt"), dir.file("out.bin"), options);
    EXPECT_FALSE(runHttpSession(*handler(), parameters));
    EXPECT_EQ(readFile(dir.file("out.bin")), "opts");

    const auto reqs = server().requests();
    ASSERT_GE(reqs.size(), 1u);
    const auto& r = reqs.front();
    EXPECT_EQ(r.headers.at("user-agent"), "Falcon-Edge/1.0");
    EXPECT_EQ(r.headers.at("referer"), "https://referrer.example.com/page");
    EXPECT_EQ(r.headers.at("x-falcon-test"), "edge-payload");
    ASSERT_TRUE(r.headers.count("cookie") > 0);  // COOKIEFILE 激活 cookie 引擎
    EXPECT_NE(r.headers.at("cookie").find("testcookie=testvalue"), std::string::npos);
    EXPECT_TRUE(fs::exists(dir.file("jar.txt")));  // COOKIEJAR 会话写出
}

TEST_F(HttpHandlerEdgesTest, HttpAuthSendsCredentialsAfterChallenge) {
    FakeResponse unauthorized;
    unauthorized.status = 401;
    unauthorized.status_text = "Unauthorized";
    unauthorized.headers = {{"WWW-Authenticate", "Basic realm=\"edge\""}};
    FakeResponse ok;
    ok.body = "secret-area";
    server().set_script("/auth", {unauthorized, ok});

    DownloadOptions options;
    options.http_username = "user";
    options.http_password = "pass";  // RFC 4648 向量：user:pass -> dXNlcjpwYXNz
    options.max_retries = 0;

    TempDir dir;
    // DLC-102c：原生流会话（旧 download_single 同源的 CURLOPT_HTTPAUTH +
    // USERPWD 接线）。401 挑战由 curl 在同一次 perform 内凭据重放收口——
    // 与旧路径请求序一致，仅少了旧 download() 顶部的 HEAD 探测（原生流
    // 会话不预探测元数据）
    auto parameters = streamParameters(
        "http-auth", 202, server().url("/auth"), dir.file("out.bin"), options);
    EXPECT_FALSE(runHttpSession(*handler(), parameters));
    EXPECT_EQ(readFile(dir.file("out.bin")), "secret-area");

    const auto reqs = server().requests();
    ASSERT_EQ(reqs.size(), 2u);  // 挑战前的 GET + 带凭据重放的 GET
    EXPECT_EQ(reqs[0].method, "GET");
    EXPECT_EQ(reqs[0].headers.count("authorization"), 0u);   // 首次挑战前不带
    EXPECT_EQ(reqs[1].headers.at("authorization"), "Basic dXNlcjpwYXNz");
}

TEST_F(HttpHandlerEdgesTest, UnreachableProxyFailsFast) {
    HttpTestServer proxy_gone;
    proxy_gone.start();
    const int dead_port = proxy_gone.port();
    proxy_gone.stop();

    FakeResponse resp;
    resp.body = "direct-hit";
    server().set_response("/opt", resp);

    DownloadOptions options;
    options.proxy = "http://127.0.0.1:" + std::to_string(dead_port);
    options.proxy_username = "u";
    options.proxy_password = "p";  // 代理凭据设置分支
    options.max_retries = 0;

    TempDir dir;
    // DLC-102c：代理设置生效则原生会话必败；若设置未生效 curl 直连
    // 成功使本用例变红
    auto parameters = streamParameters(
        "http-proxy-dead", 203, server().url("/opt"), dir.file("out.bin"),
        options);
    EXPECT_THROW(runHttpSession(*handler(), parameters), NetworkException);
    EXPECT_EQ(server().count_requests("/opt"), 0u);  // 流量从未直连到达
}

//==============================================================================
// 下载主路径：进度、续传、Range 防护、重试语义
//==============================================================================

TEST_F(HttpHandlerEdgesTest, DownloadReportsProgressDuringSlowTransfer) {
    FakeResponse resp;
    resp.body = std::string(2048, 'p');
    server().set_response("/slow", resp);
    server().set_slow_body("/slow", 8'000, 32);  // ≈512ms，越过 200ms 节流窗

    // DLC-102c：进度记账改由引擎（TaskManager 原生会话编排）复测
    TempDir dir;
    DownloadOptions options;
    options.output_directory = dir.file("");
    options.output_filename = "out.bin";

    DownloadEngine engine;
    engine.register_handler(std::make_unique<protocols::HttpHandler>());
    const auto task = runEngineTask(engine, server().url("/slow"), options,
                                    dir.file("out.bin"));

    ASSERT_NE(task, nullptr);
    ASSERT_EQ(task->status(), TaskStatus::Completed) << task->error_message();
    EXPECT_EQ(readFile(dir.file("out.bin")), std::string(2048, 'p'));
    EXPECT_GT(task->downloaded_bytes(), 0u);  // 进度记账真实发生
    EXPECT_EQ(task->total_bytes(), 2048u);
}

TEST_F(HttpHandlerEdgesTest, FastDownloadPublishesFinalProgressAfterThrottleWindow) {
    // 快速小文件下载：curl progress_callback 的 200ms 窗口从未到期，
    // update_progress 全程零调用——完成路径按成品尺寸补记（终态更新
    // 穿透 task 层节流），监听者必须看到一次 100%（无补记时本用例
    // 的 updates 为空 = "已完成 0%" 假进度）
    FakeResponse resp;
    resp.body = std::string(2048, 'f');
    server().set_response("/fast", resp);  // 无 slow_body：亚毫秒完成

    TempDir dir;
    ProgressRecorder listener;
    DownloadOptions options;
    options.output_directory = dir.file("");
    options.output_filename = "out.bin";

    // DLC-102c：引擎路径复测 task 层终态进度穿透（原生会话在屏障内补记
    // Progress(成品,成品) → update_progress 终态分支绕过节流直达监听者）
    DownloadEngine engine;
    engine.register_handler(std::make_unique<protocols::HttpHandler>());
    const auto task = runEngineTask(engine, server().url("/fast"), options,
                                    dir.file("out.bin"), &listener);

    ASSERT_NE(task, nullptr);
    ASSERT_EQ(task->status(), TaskStatus::Completed) << task->error_message();
    EXPECT_EQ(readFile(dir.file("out.bin")), std::string(2048, 'f'));

    const auto updates = listener.updates();
    ASSERT_FALSE(updates.empty()) << "终态进度必须穿透节流到达监听者";
    EXPECT_EQ(updates.back().downloaded_bytes, 2048u);
    EXPECT_EQ(updates.back().total_bytes, 2048u);
    EXPECT_EQ(task->downloaded_bytes(), 2048u);
}

TEST_F(HttpHandlerEdgesTest, DynamicSpeedLimitHotAppliedMidTransfer) {
    FakeResponse resp;
    resp.body = std::string(4096, 's');
    server().set_response("/dyn", resp);
    server().set_slow_body("/dyn", 5'000, 32);  // ≈640ms，多次进度窗口

    // DLC-102c：原生流会话的限速热应用改经 rate_limit_provider（每次
    // curl 进度回调重读）——首窗无限制，次窗起限速，触发热应用分支
    // （want != applied）。查询次序与旧 ScriptedSpeedListener 等价：
    // 首次（会话初始化 applied_rate）为 0，其后恒 32 KiB/s。
    TempDir dir;
    auto parameters = streamParameters(
        "http-dyn", 205, server().url("/dyn"), dir.file("out.bin"), {});
    std::atomic<int> queries{0};
    parameters.rate_limit_provider = [&queries] {
        return queries++ == 0 ? BytesPerSecond{0} : BytesPerSecond{32 * 1024};
    };

    std::vector<TransferEvent> events;
    EXPECT_FALSE(runHttpSession(*handler(), parameters, &events));
    ASSERT_EQ(readFile(dir.file("out.bin")), std::string(4096, 's'));
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().kind, TransferEventKind::Completed);
    EXPECT_GT(queries.load(), 1);  // 热应用分支确被触达
}

TEST_F(HttpHandlerEdgesTest, DownloadResumeSendsRangeAndAppends) {
    FakeResponse resp;
    resp.support_range = true;
    resp.headers = {{"Accept-Ranges", "bytes"}, {"ETag", "\"stable\""}};
    resp.body = "AABBCCDD";
    server().set_response("/resume.bin", resp);

    TempDir dir;
    const std::string out = dir.file("resume.bin");
    writeFile(out + ".falcon.tmp", "AA");  // 已落盘 2 字节
    // DLC-102c：原生流会话认 .stream-checkpoint（旧 .version 是
    // download_single 的断点形态，原生 read_http_stream_checkpoint 不识别）
    writeStreamCheckpoint(out + ".falcon.tmp", server().url("/resume.bin"),
                          2, 8, "\"stable\"");

    auto parameters = streamParameters(
        "http-resume", 206, server().url("/resume.bin"), out, {});
    std::vector<TransferEvent> events;
    EXPECT_FALSE(runHttpSession(*handler(), parameters, &events));
    ASSERT_EQ(readFile(out), "AABBCCDD");
    EXPECT_FALSE(fs::exists(out + ".falcon.tmp"));

    const auto reqs = server().requests();
    ASSERT_GE(reqs.size(), 1u);
    // 断点续传偏移到达服务器（原生 curl_spec 用闭区间上界 bytes=2-7，
    // 旧路径是开区间 bytes=2-——偏移语义一致）
    EXPECT_EQ(reqs.back().range.rfind("bytes=2-", 0), 0u) << reqs.back().range;
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().kind, TransferEventKind::Completed);
}

TEST_F(HttpHandlerEdgesTest, DownloadRangeLyingServerNeverProducesCorruptOutput) {
    // 终局不变式（与 range_integrity_test 同源）：撒谎服务器把 200 全量
    // 回给续传请求时，绝不把全量 body 追加进断点产出损坏成品。原生流
    // 会话：200 + 请求了 Range = RangeReader 状态门禁拒绝 → 清空临时
    // 文件干净重启（aria2 restart-from-scratch 同语义）
    FakeResponse resp;
    resp.headers = {{"ETag", "\"stable\""}};
    resp.body = "AABBCCDD";  // 无 Accept-Ranges：Range 被无视回 200 全量
    server().set_response("/liar.bin", resp);

    DownloadOptions options;
    options.max_retries = 1;
    options.retry_delay_seconds = 0;

    TempDir dir;
    const std::string out = dir.file("liar.bin");
    writeFile(out + ".falcon.tmp", "AA");  // 断点 2 字节
    writeStreamCheckpoint(out + ".falcon.tmp", server().url("/liar.bin"),
                          2, 8, "\"stable\"");

    auto parameters = streamParameters(
        "http-liar", 207, server().url("/liar.bin"), out, options);
    EXPECT_FALSE(runHttpSession(*handler(), parameters));

    // 损坏形态是 "AA" + "AABBCCDD" = 10 字节；正确成品恰为完整 8 字节
    ASSERT_EQ(readFile(out), "AABBCCDD");
    EXPECT_FALSE(fs::exists(out + ".falcon.tmp"));

    // 请求序铁证：首个 GET 带断点 Range + 强 ETag If-Range（被 200
    // 拒）→ 干净重启的 GET 无 Range 无 If-Range
    const auto reqs = server().requests();
    std::vector<const RecordedRequest*> gets;
    for (const auto& r : reqs) {
        if (r.method == "GET") gets.push_back(&r);
    }
    ASSERT_EQ(gets.size(), 2u);
    EXPECT_EQ(gets[0]->range.rfind("bytes=2-", 0), 0u) << gets[0]->range;
    ASSERT_TRUE(gets[0]->headers.count("if-range"));
    EXPECT_EQ(gets[0]->headers.at("if-range"), "\"stable\"");
    EXPECT_EQ(gets[1]->range, "");
    EXPECT_FALSE(gets[1]->headers.count("if-range"));
}

TEST_F(HttpHandlerEdgesTest, DownloadResumeAttachesIfRangeValidator) {
    // 断点 sidecar 已钉住强 ETag 版本，续传 GET 使用 If-Range 强 ETag，
    // 且服务器照常返回 206（原生流会话不再做 HEAD 探测，验证器直接
    // 来自 .stream-checkpoint——与旧路径「HEAD ETag 与 sidecar 一致才
    // 续传」的守卫语义等价）
    FakeResponse resp;
    resp.support_range = true;
    resp.require_if_range = true;
    resp.headers = {{"Accept-Ranges", "bytes"}, {"ETag", "\"v1\""}};
    resp.body = "AABBCCDD";
    server().set_response("/ifrange.bin", resp);

    TempDir dir;
    const std::string out = dir.file("ifrange.bin");
    writeFile(out + ".falcon.tmp", "AA");  // 已落盘 2 字节
    writeStreamCheckpoint(out + ".falcon.tmp", server().url("/ifrange.bin"),
                          2, 8, "\"v1\"");

    auto parameters = streamParameters(
        "http-ifrange", 223, server().url("/ifrange.bin"), out, {});
    EXPECT_FALSE(runHttpSession(*handler(), parameters));

    ASSERT_EQ(readFile(out), "AABBCCDD");
    const auto reqs = server().requests();
    ASSERT_GE(reqs.size(), 1u);
    EXPECT_EQ(reqs.back().range.rfind("bytes=2-", 0), 0u) << reqs.back().range;
    // 跨会话断点已证明属于该强 ETag 版本
    ASSERT_TRUE(reqs.back().headers.count("if-range"));
    EXPECT_EQ(reqs.back().headers.at("if-range"), "\"v1\"");
}

TEST_F(HttpHandlerEdgesTest, DownloadIfRangeMismatchRestartsCleanWithNewContent) {
    // 资源在传输间隙被同尺寸替换（尺寸校验不可辨的污染形态）：
    // 临时文件属于旧会话 → 续传 GET 带旧强 ETag If-Range →
    // 服务器守卫的当前 ETag 是 "new"（强 ETag 不匹配）→ 200 全量 +
    // 请求了 Range = RangeReader 门禁拒绝 → 断点属于旧内容绝不接续：
    // 清空临时文件干净重启，成品 = 新资源
    FakeResponse resp;  // 当前资源已变更为新内容
    resp.support_range = true;
    resp.if_range_guard = "\"new\"";
    resp.body = "NEW-CONTENT";
    server().set_response("/changed.bin", resp);

    DownloadOptions options;
    options.max_retries = 1;
    options.retry_delay_seconds = 0;

    TempDir dir;
    const std::string out = dir.file("changed.bin");
    writeFile(out + ".falcon.tmp", "OL");  // 旧内容断点
    writeStreamCheckpoint(out + ".falcon.tmp", server().url("/changed.bin"),
                          2, 8, "\"old\"");

    auto parameters = streamParameters(
        "http-changed", 224, server().url("/changed.bin"), out, options);
    EXPECT_FALSE(runHttpSession(*handler(), parameters));

    ASSERT_EQ(readFile(out), "NEW-CONTENT");  // 干净重启后成品 = 新内容
    EXPECT_FALSE(fs::exists(out + ".falcon.tmp"));

    // 请求序铁证：首个 GET 带断点 Range + 旧强 ETag If-Range（被 200
    // 拒），重启后的 GET 无 Range 无 If-Range（全新下载）
    const auto reqs = server().requests();
    std::vector<const RecordedRequest*> gets;
    for (const auto& r : reqs) {
        if (r.method == "GET") gets.push_back(&r);
    }
    ASSERT_EQ(gets.size(), 2u);
    EXPECT_EQ(gets[0]->range.rfind("bytes=2-", 0), 0u) << gets[0]->range;
    ASSERT_TRUE(gets[0]->headers.count("if-range"));
    EXPECT_EQ(gets[0]->headers.at("if-range"), "\"old\"");
    EXPECT_NE(gets[0]->headers.at("if-range"), "\"new\"");
    EXPECT_EQ(gets[1]->range, "");
    EXPECT_FALSE(gets[1]->headers.count("if-range"));
}

TEST_F(HttpHandlerEdgesTest, SameLengthChangedStrongEtagStartsWithoutOldRange) {
    FakeResponse response;
    response.support_range = true;
    response.headers = {{"Accept-Ranges", "bytes"}, {"ETag", "\"new\""}};
    response.body = "NEW-DATA";  // same length as the abandoned old version
    server().set_response("/version.bin", response);

    TempDir dir;
    const std::string out = dir.file("version.bin");
    writeFile(out + ".falcon.tmp", "OLD");
    // 断点属于旧 ETag 版本：原生流会话在首个 body 块校验响应 ETag 与
    // sidecar 不符 → 拒绝接续（resume_version_changed）→ 清空重启
    writeStreamCheckpoint(out + ".falcon.tmp", server().url("/version.bin"),
                          3, 8, "\"old\"");
    auto parameters = streamParameters(
        "http-version", 225, server().url("/version.bin"), out, {});
    EXPECT_FALSE(runHttpSession(*handler(), parameters));

    ASSERT_EQ(readFile(out), "NEW-DATA");
    const auto requests = server().requests();
    std::vector<const RecordedRequest*> gets;
    for (const auto& r : requests) {
        if (r.method == "GET") gets.push_back(&r);
    }
    ASSERT_FALSE(gets.empty());
    // 干净重启后的最终 GET 不再携带旧断点的 Range/If-Range（原生流会话
    // 的首个续传 GET 仍会带旧验证器，但在响应 ETag 门禁处被拒并清空
    // 断点——最终成品绝不接续旧内容）
    const auto& final_get = gets.back();
    EXPECT_TRUE(final_get->range.empty()) << final_get->range;
    EXPECT_FALSE(final_get->headers.count("if-range"));
}

TEST_F(HttpHandlerEdgesTest, DownloadInSessionRetryUsesHeadEtag) {
    // If-Range 会话内形态：attempt 0 全新 GET 中途断连 → 断点 sidecar
    // 记下 HEAD 探测时代的强验证器 ETag → attempt 1 续传窗口恰是该
    // 验证器保护的对象：守卫匹配 → 206 照常切片续传，第二个 GET 带
    // Range + If-Range "v1" 精确到达（原生流会话无 HEAD 探测，ETag
    // 直接来自资源 GET 响应头——会话内 ETag 语义一致）
    const std::string content = "0123456789ABCDEF";
    FakeResponse resp;
    resp.support_range = true;
    resp.headers = {{"Accept-Ranges", "bytes"}, {"ETag", "\"v1\""}};
    resp.if_range_guard = "\"v1\"";  // 会话内 ETag 匹配 → 206 续传
    resp.body = content;
    server().set_response("/retry.bin", resp);
    server().set_abort_after("/retry.bin", 8, /*range_start=*/-1);  // 一次性：拦 attempt 0

    DownloadOptions options;
    options.max_retries = 2;
    options.retry_delay_seconds = 0;

    TempDir dir;
    const std::string out = dir.file("retry.bin");
    auto parameters = streamParameters(
        "http-retry", 227, server().url("/retry.bin"), out, options);
    EXPECT_FALSE(runHttpSession(*handler(), parameters));

    ASSERT_EQ(readFile(out), content);  // 8 字节断点 + 续传 8 字节

    const auto reqs = server().requests();
    std::vector<const RecordedRequest*> gets;
    for (const auto& r : reqs) {
        if (r.method == "GET") gets.push_back(&r);
    }
    ASSERT_EQ(gets.size(), 2u);
    EXPECT_EQ(gets[0]->range, "");  // attempt 0 全新 GET（被一次性中断）
    EXPECT_EQ(gets[1]->range.rfind("bytes=8-", 0), 0u) << gets[1]->range;
    ASSERT_TRUE(gets[1]->headers.count("if-range"));
    EXPECT_EQ(gets[1]->headers.at("if-range"), "\"v1\"");  // 会话内 ETag
}

TEST_F(HttpHandlerEdgesTest, SegmentedDownloadSlicesWithMatchingIfRange) {
    // 段请求同样绑定内容代际：If-Range 匹配时照常 206 切片（回归钉子
    // ——If-Range 附带绝不破坏正常分段下载）
    const std::string content(64 * 1024, 'b');
    FakeResponse resp;
    resp.headers = {{"Accept-Ranges", "bytes"}, {"ETag", "\"gen1\""}};
    resp.body = content;
    resp.support_range = true;
    resp.if_range_guard = "\"gen1\"";  // 匹配 → 照常切片
    server().set_response("/segmatch.bin", resp);

    DownloadOptions options;
    options.max_connections = 4;
    options.min_segment_size = 16 * 1024;
    options.retry_delay_seconds = 0;

    TempDir dir;
    const std::string out = dir.file("segmatch.bin");
    // DLC-102c：原生 Range 会话（已知长度 + resume + 多连接 → ranges 计划）
    auto parameters = streamParameters(
        "http-segmatch", 225, server().url("/segmatch.bin"), out, options);
    parameters.options.max_connections = 4;
    parameters.file_info.total_size = content.size();
    parameters.file_info.supports_resume = true;
    // 无 HEAD 预探测 → If-Range 取自参数元数据（旧路径取 HEAD 响应头）
    parameters.file_info.etag = "\"gen1\"";
    std::vector<TransferEvent> events;
    EXPECT_FALSE(runHttpSession(*handler(), parameters, &events));
    ASSERT_EQ(readFile(out), content);
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().kind, TransferEventKind::Completed);
    bool seen_range_with_if_range = false;
    for (const auto& r : server().requests()) {
        if (r.method == "GET" && !r.range.empty()) {
            ASSERT_TRUE(r.headers.count("if-range"));
            EXPECT_EQ(r.headers.at("if-range"), "\"gen1\"");
            seen_range_with_if_range = true;
        }
    }
    EXPECT_TRUE(seen_range_with_if_range);
}

TEST_F(HttpHandlerEdgesTest, SegmentedDownloadFailsCleanOnIfRangeMismatch) {
    // 段请求的 If-Range 不匹配（资源已变更）→ 服务器 200 全量 →
    // start>0 段的 206-required 门禁拒绝 + 段 0 精确尺寸校验拒绝 →
    // 重试耗尽按失败收口：绝不把新代际内容拼接进旧代际段文件，成品
    // 不发布（修复前：段请求零 If-Range，同尺寸变更的 206 拼接静默
    // 污染成品）。原生 Range 会话的段失败收口是 DownloadFailedException
    // （旧 download_segmented 是 FileIOException——失败类型随执行体迁移，
    // 「绝不发布污染成品」的行为断言原样保留）
    const std::string content(64 * 1024, 'n');
    FakeResponse resp;  // 当前资源已变更为新内容
    resp.support_range = true;
    resp.if_range_guard = "\"new\"";
    resp.body = content;
    server().set_response("/segchg.bin", resp);

    DownloadOptions options;
    options.max_connections = 4;
    options.min_segment_size = 16 * 1024;
    options.max_retries = 1;
    options.retry_delay_seconds = 0;

    TempDir dir;
    const std::string out = dir.file("segchg.bin");
    auto parameters = streamParameters(
        "http-segchg", 226, server().url("/segchg.bin"), out, options);
    parameters.options.max_connections = 4;
    parameters.file_info.total_size = content.size();
    parameters.file_info.supports_resume = true;
    parameters.file_info.etag = "\"old\"";  // 旧代际 → If-Range 与守卫 "new" 不匹配
    EXPECT_THROW(runHttpSession(*handler(), parameters), DownloadFailedException);
    EXPECT_FALSE(fs::exists(out));  // 污染成品从未发布

    // 门禁命中的前提：至少一个段请求真的携带了 If-Range "old"
    bool seen = false;
    for (const auto& r : server().requests()) {
        if (r.method == "GET" && !r.range.empty() &&
            r.headers.count("if-range") &&
            r.headers.at("if-range") == "\"old\"") {
            seen = true;
        }
    }
    EXPECT_TRUE(seen);
}

TEST_F(HttpHandlerEdgesTest, DownloadHttpErrorRetrySemantics) {
    // 5xx：退避重试后成功（原生流会话 run_with_retries 同语义）
    FakeResponse boom;
    boom.status = 500;
    boom.status_text = "Internal Server Error";
    FakeResponse ok;
    ok.body = "finally";
    server().set_script("/flaky", {boom, boom, ok});

    DownloadOptions options;
    options.retry_delay_seconds = 0;
    TempDir dir;
    auto parameters = streamParameters(
        "http-flaky", 208, server().url("/flaky"), dir.file("flaky.bin"), options);
    EXPECT_FALSE(runHttpSession(*handler(), parameters));
    EXPECT_EQ(readFile(dir.file("flaky.bin")), "finally");
    EXPECT_EQ(server().count_requests("/flaky", "GET"), 3u);  // 恰好两次 5xx 重试

    // 4xx：立即抛出，不重试（原生流会话把 4xx 归为非可重试 NetworkException）
    FakeResponse ok_gone;
    ok_gone.body = "gone-later";
    FakeResponse not_found;
    not_found.status = 404;
    not_found.status_text = "Not Found";
    server().set_script("/gone", {not_found, ok_gone});
    auto parameters2 = streamParameters(
        "http-gone", 209, server().url("/gone"), dir.file("gone.bin"), options);
    EXPECT_THROW(runHttpSession(*handler(), parameters2), NetworkException);
    EXPECT_EQ(server().count_requests("/gone", "GET"), 1u);
}

TEST_F(HttpHandlerEdgesTest, DownloadThrowsWhenRenameFails) {
    FakeResponse resp;
    resp.body = "data";
    server().set_response("/occupied", resp);

    TempDir dir;
    const std::string out = dir.file("occupied");
    fs::create_directories(out);  // 成品路径被目录占用

    // DLC-102c：原生流会话发布阶段 rename 失败 → FileIOException；
    // 会话不触碰任务状态，任务绝不假报完成
    auto task = makeTask(210, server().url("/occupied"), out);
    auto parameters = streamParameters(
        "http-occupied", 210, server().url("/occupied"), out, {});
    EXPECT_THROW(runHttpSession(*handler(), parameters), FileIOException);
    EXPECT_EQ(task->status(), TaskStatus::Pending);  // 绝不假报完成
    EXPECT_TRUE(fs::exists(out + ".falcon.tmp"));
}

TEST_F(HttpHandlerEdgesTest, DownloadFailsFastOnUnopenableOutput) {
    FakeResponse resp;
    resp.body = "data";
    server().set_response("/file", resp);

    TempDir dir;
    const std::string out = (dir.path() / "missing_sub" / "out.bin").string();
    auto parameters = streamParameters(
        "http-unopenable", 211, server().url("/file"), out, {});
    EXPECT_THROW(runHttpSession(*handler(), parameters), FileIOException);
}

//==============================================================================
// 暂停 / 取消 / 恢复生命周期
//==============================================================================

TEST_F(HttpHandlerEdgesTest, DownloadPauseAbortsMidFlight) {
    FakeResponse resp;
    resp.body = std::string(8192, 'x');
    server().set_response("/pausable", resp);
    server().set_slow_body("/pausable", 10'000, 32);  // ≈2.6s 窗口

    TempDir dir;
    const std::string out = dir.file("paused.bin");
    auto task = makeTask(212, server().url("/pausable"), out);

    // DLC-102c：原生会话的 cancelled 谓词观察任务 Paused（TaskManager
    // 编排下即 pause_requested），中止语义与旧 progress_callback 见
    // Paused 返回 1 等价：静默返回、不发布、临时文件保留为断点
    auto parameters = streamParameters(
        "http-pause", 212, server().url("/pausable"), out, {});
    std::thread pauser([&task] {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        task->set_status(TaskStatus::Paused);
    });
    const bool aborted = runHttpSession(*handler(), parameters, nullptr,
        [&task] { return task->status() == TaskStatus::Paused; });
    pauser.join();

    EXPECT_TRUE(aborted);
    EXPECT_EQ(task->status(), TaskStatus::Paused);
    EXPECT_FALSE(fs::exists(out));
    EXPECT_TRUE(fs::exists(out + ".falcon.tmp"));
}

TEST_F(HttpHandlerEdgesTest, ResumeReentersDownloadAfterPause) {
    FakeResponse resp;
    resp.body = "resumable";
    server().set_response("/resume-again", resp);

    TempDir dir;
    const std::string out = dir.file("r.bin");
    auto task = makeTask(213, server().url("/resume-again"), out);

    // 暂停态的会话直接静默返回（谓词在 run 入口即命中）
    task->set_status(TaskStatus::Paused);
    auto paused_parameters = streamParameters(
        "http-resume-paused", 213, server().url("/resume-again"), out, {});
    EXPECT_TRUE(runHttpSession(*handler(), paused_parameters, nullptr,
        [&task] { return task->status() == TaskStatus::Paused; }));
    EXPECT_EQ(task->status(), TaskStatus::Paused);
    EXPECT_FALSE(fs::exists(out));

    // 恢复前置位是调用方（TaskManager::resume_task → start_task）职责：
    // 原生会话不复位状态，重新创建会话执行即恢复
    task->set_status(TaskStatus::Downloading);
    auto resumed = streamParameters(
        "http-resume-run", 213, server().url("/resume-again"), out, {});
    EXPECT_FALSE(runHttpSession(*handler(), resumed));
    EXPECT_EQ(task->status(), TaskStatus::Downloading);
    EXPECT_EQ(readFile(out), "resumable");
}

TEST_F(HttpHandlerEdgesTest, CancelledTaskSkipsSessionEntry) {
    FakeResponse resp;
    resp.body = "never";
    server().set_response("/cancelled", resp);

    TempDir dir;
    const auto task = makeTask(214, server().url("/cancelled"), dir.file("c.bin"));
    // DLC-102c：HTTP 旧控制入口（pause/resume/cancel 覆盖）已随旧执行体
    // 移除（接口层清理由 DLC-104k 承接）；取消态由调用方（TaskManager）置位
    task->set_status(TaskStatus::Cancelled);
    // 取消态的会话在 run 入口谓词即命中：立即返回，不发请求
    auto parameters = streamParameters(
        "http-cancelled", 214, server().url("/cancelled"), dir.file("c.bin"), {});
    EXPECT_TRUE(runHttpSession(*handler(), parameters, nullptr,
        [&task] { return task->status() == TaskStatus::Cancelled; }));
    EXPECT_EQ(task->status(), TaskStatus::Cancelled);
    EXPECT_FALSE(fs::exists(dir.file("c.bin")));
    EXPECT_EQ(server().count_requests("/cancelled", "GET"), 0u);
}

//==============================================================================
// 多段下载
//==============================================================================

TEST_F(HttpHandlerEdgesTest, SegmentedDownloadEndToEndWithSpeedLimit) {
    const std::string content(64 * 1024, 'g');
    FakeResponse head;
    head.status = 200;
    head.headers = {{"Accept-Ranges", "bytes"}};
    head.body = content;
    head.support_range = true;
    server().set_response("/big.bin", head);

    DownloadOptions options;
    options.max_connections = 4;
    options.min_segment_size = 16 * 1024;  // 64KB 文件触发分段
    options.retry_delay_seconds = 0;

    TempDir dir;
    const std::string out = dir.file("big.bin");
    // DLC-102c：listener 侧任务限速（旧 ScriptedSpeedListener 非零值 →
    // 分段路径的按连接均摊分支）改经 rate_limit_provider 热读
    auto parameters = streamParameters(
        "http-big", 215, server().url("/big.bin"), out, options);
    parameters.options.max_connections = 4;
    parameters.file_info.total_size = content.size();
    parameters.file_info.supports_resume = true;
    parameters.rate_limit_provider = [] { return BytesPerSecond{64 * 1024}; };
    std::vector<TransferEvent> events;
    EXPECT_FALSE(runHttpSession(*handler(), parameters, &events));

    ASSERT_EQ(readFile(out), content);  // 分段拼接逐字节一致
    EXPECT_GE(server().count_requests("/big.bin"), 2u);  // 多段 GET
    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().kind, TransferEventKind::Completed);
}

TEST_F(HttpHandlerEdgesTest, SegmentedDownloadFailsCleanlyOnSegmentHttpError) {
    const std::string content(64 * 1024, 'e');
    FakeResponse head;
    head.headers = {{"Accept-Ranges", "bytes"}};
    head.body = content;
    head.support_range = true;
    head.fail_nonzero_range = true;  // 段 0 之外的 Range 一律 500

    DownloadOptions options;
    options.max_connections = 4;
    options.min_segment_size = 16 * 1024;
    options.max_retries = 1;
    options.retry_delay_seconds = 0;

    TempDir dir;
    const std::string out = dir.file("segfail.bin");
    server().set_response("/segfail.bin", head);

    // 段重试耗尽 → 原生 Range 会话失败收口：DownloadFailedException
    // （旧 download_segmented 是 FileIOException——失败类型随执行体迁移，
    // 成品绝不发布的行为断言原样保留）
    auto parameters = streamParameters(
        "http-segfail", 216, server().url("/segfail.bin"), out, options);
    parameters.options.max_connections = 4;
    parameters.file_info.total_size = content.size();
    parameters.file_info.supports_resume = true;
    EXPECT_THROW(runHttpSession(*handler(), parameters), DownloadFailedException);
    EXPECT_FALSE(fs::exists(out));
}

TEST_F(HttpHandlerEdgesTest, SegmentedPauseCancelsActiveSegments) {
    const std::string content(64 * 1024, 'z');
    FakeResponse head;
    head.headers = {{"Accept-Ranges", "bytes"}};
    head.body = content;
    head.support_range = true;
    server().set_response("/segpause.bin", head);
    server().set_slow_body("/segpause.bin", 10'000, 32);  // ≈20s 窗口

    DownloadOptions options;
    options.max_connections = 4;
    options.min_segment_size = 16 * 1024;

    TempDir dir;
    const std::string out = dir.file("segpause.bin");
    // DLC-102c：原生 Range 会话的 cancelled 谓词观察任务 Paused（旧
    // handler->pause → downloader 取消活跃段等价）：静默返回、不发布
    auto parameters = streamParameters(
        "http-segpause", 217, server().url("/segpause.bin"), out, options);
    parameters.options.max_connections = 4;
    parameters.file_info.total_size = content.size();
    parameters.file_info.supports_resume = true;

    auto task = makeTask(217, server().url("/segpause.bin"), out, options);
    std::thread pauser([this, &task] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        server();  // 保持服务器存活至暂停完成
        task->set_status(TaskStatus::Paused);
    });
    const bool aborted = runHttpSession(*handler(), parameters, nullptr,
        [&task] { return task->status() == TaskStatus::Paused; });
    pauser.join();

    // 段被取消 → 会话静默返回：不发布成品、状态保持 Paused
    EXPECT_TRUE(aborted);
    EXPECT_EQ(task->status(), TaskStatus::Paused);
    EXPECT_FALSE(fs::exists(out));
}

TEST_F(HttpHandlerEdgesTest, PauseDuringRetryBackoffAbortsQuietly) {
    FakeResponse boom;
    boom.status = 500;
    boom.status_text = "Internal Server Error";
    FakeResponse ok;
    ok.body = "never-reached";
    server().set_script("/backoff-pause", {boom, ok});

    DownloadOptions options;
    options.retry_delay_seconds = 2;  // 退避睡眠窗口留给暂停线程

    TempDir dir;
    const std::string out = dir.file("bp.bin");
    auto task = makeTask(218, server().url("/backoff-pause"), out, options);

    // DLC-102c：原生流会话 run_with_retries 退避循环每 10ms 检查
    // cancelled() → 谓词命中即静默中止（旧 progress_callback 见 Paused
    // 返回 1 等价）：不进入下一轮、不发布成品
    std::thread pauser([&task] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        task->set_status(TaskStatus::Paused);
    });
    auto parameters = streamParameters(
        "http-bp", 218, server().url("/backoff-pause"), out, options);
    const bool aborted = runHttpSession(*handler(), parameters, nullptr,
        [&task] { return task->status() == TaskStatus::Paused; });
    pauser.join();

    EXPECT_TRUE(aborted);
    EXPECT_EQ(task->status(), TaskStatus::Paused);
    EXPECT_FALSE(fs::exists(out));
    EXPECT_EQ(server().count_requests("/backoff-pause", "GET"), 1u);  // 未进下一轮
}

TEST_F(HttpHandlerEdgesTest, SegmentedCancelCancelsActiveSegments) {
    const std::string content(64 * 1024, 'q');
    FakeResponse head;
    head.headers = {{"Accept-Ranges", "bytes"}};
    head.body = content;
    head.support_range = true;
    server().set_response("/segcancel.bin", head);
    server().set_slow_body("/segcancel.bin", 10'000, 32);  // ≈20s 窗口

    DownloadOptions options;
    options.max_connections = 4;
    options.min_segment_size = 16 * 1024;

    TempDir dir;
    const std::string out = dir.file("segcancel.bin");
    // DLC-102c：原生 Range 会话的 cancelled 谓词观察任务 Cancelled（旧
    // handler->cancel → downloader->cancel() 等价）：静默返回、不发布
    auto parameters = streamParameters(
        "http-segcancel", 219, server().url("/segcancel.bin"), out, options);
    parameters.options.max_connections = 4;
    parameters.file_info.total_size = content.size();
    parameters.file_info.supports_resume = true;

    auto task = makeTask(219, server().url("/segcancel.bin"), out, options);
    // DLC-102c：取消入口改由调用方（TaskManager）置位状态；旧
    // handler->cancel 下载前置位会使谓词在 run 入口即命中（测不到
    // 段中途取消），迁移后状态仅在传输中途由 canceller 线程置位
    std::thread canceller([this, &task] {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        server();  // 保持服务器存活至取消完成
        task->set_status(TaskStatus::Cancelled);
    });
    const bool aborted = runHttpSession(*handler(), parameters, nullptr,
        [&task] { return task->status() == TaskStatus::Cancelled; });
    canceller.join();

    EXPECT_TRUE(aborted);
    EXPECT_EQ(task->status(), TaskStatus::Cancelled);
    EXPECT_FALSE(fs::exists(out));
}

TEST_F(HttpHandlerEdgesTest, SegmentedResumeAfterPauseCompletesFromSegmentFiles) {
    const std::string content(64 * 1024, 'r');
    FakeResponse head;
    head.headers = {{"Accept-Ranges", "bytes"}};
    head.body = content;
    head.support_range = true;
    server().set_response("/segresume.bin", head);
    // 全部 GET 慢发(32B/10ms ≈ 3.2KB/s):64KB/2 连接/min 16KB 的自适应
    // 分段是 [0,16K)+[16K,64K),600ms 暂停时每段仅 ~1.9KB——任何调度次序
    // 下两段都未完成,暂停必然落在传输中。旧剧本按 range_start=32768
    // 挑段慢发,但自适应分段下 32768 不是任何段起点(两段起点是 0 和
    // 16384),慢发从未生效:全速传输在 600ms 前即可完成,通过与失败
    // 取决于监控线程先睡 1s 还是 main 先完成收尾的线程调度竞速(~4%
    // 偶发红)。HEAD 不受慢发影响(服务器对 HEAD 恒全速),探测先通过
    server().set_slow_body("/segresume.bin", 10'000, 32);

    DownloadOptions options;
    options.max_connections = 2;
    options.min_segment_size = 16 * 1024;

    TempDir dir;
    const std::string out = dir.file("segresume.bin");
    // DLC-102c：暂停语义改由 cancelled 谓词观察（旧 handler->pause →
    // downloader 取消活跃段等价）
    auto paused_parameters = streamParameters(
        "http-segresume", 220, server().url("/segresume.bin"), out, options);
    paused_parameters.options.max_connections = 2;
    paused_parameters.file_info.total_size = content.size();
    paused_parameters.file_info.supports_resume = true;
    auto task = makeTask(220, server().url("/segresume.bin"), out, options);

    std::thread pauser([this, &task] {
        std::this_thread::sleep_for(std::chrono::milliseconds(600));
        task->set_status(TaskStatus::Paused);
    });
    const bool aborted = runHttpSession(*handler(), paused_parameters, nullptr,
        [&task] { return task->status() == TaskStatus::Paused; });
    pauser.join();
    ASSERT_TRUE(aborted);
    ASSERT_EQ(task->status(), TaskStatus::Paused);
    EXPECT_FALSE(fs::exists(out));

    // 恢复前置位（TaskManager 语义）→ 原生 Range 会话重新执行：
    // downloader 析构即清理段文件（设计如此：暂停不保留段断点），
    // 重新全量分段下载，成品仍必须逐字节一致
    task->set_status(TaskStatus::Downloading);
    server().clear_slow_body("/segresume.bin");
    auto resumed = streamParameters(
        "http-segresume-run", 220, server().url("/segresume.bin"), out, options);
    resumed.options.max_connections = 2;
    resumed.file_info.total_size = content.size();
    resumed.file_info.supports_resume = true;
    EXPECT_FALSE(runHttpSession(*handler(), resumed));
    EXPECT_EQ(task->status(), TaskStatus::Downloading);
    EXPECT_EQ(readFile(out), content);
    EXPECT_FALSE(fs::exists(out + ".falcon.tmp.seg0"));
}

TEST_F(HttpHandlerEdgesTest, SegmentRetryResumesFromPartialSegmentData) {
    const std::string content(64 * 1024, 'b');
    FakeResponse head;
    head.headers = {{"Accept-Ranges", "bytes"}};
    head.body = content;
    head.support_range = true;
    server().set_response("/segabort.bin", head);
    // 段 0 的首次 Range 请求发出 4KB 后硬断连：短传 → 精确尺寸校验
    // 失败 → worker 以段文件已有尺寸计算续传起点重试 → 重试连接的
    // 范围数据以 app 模式补齐（绝不从头截断重来）
    server().set_abort_after("/segabort.bin", 4096, 0);

    DownloadOptions options;
    options.max_connections = 4;
    options.min_segment_size = 16 * 1024;
    options.retry_delay_seconds = 0;

    TempDir dir;
    const std::string out = dir.file("segabort.bin");
    // DLC-102c：原生 Range 会话（原生路径同样有段尺寸校验 + 续传补齐全套）
    auto parameters = streamParameters(
        "http-segabort", 222, server().url("/segabort.bin"), out, options);
    parameters.options.max_connections = 4;
    parameters.file_info.total_size = content.size();
    parameters.file_info.supports_resume = true;
    EXPECT_FALSE(runHttpSession(*handler(), parameters));

    EXPECT_EQ(readFile(out), content);  // 拼接逐字节一致，无洞无重叠
    EXPECT_GE(server().count_requests("/segabort.bin", "GET"), 2u);  // 短传后重试
}

TEST_F(HttpHandlerEdgesTest, RecoversCommittedOutputWithoutStartingAnotherGet) {
    FakeResponse head;
    head.headers = {{"Accept-Ranges", "bytes"}};
    head.body = "committed-before-crash";
    server().set_head_response("/recovered.bin", head);

    TempDir dir;
    const std::string out = dir.file("recovered.bin");
    writeFile(out, head.body);
    const auto size = fs::file_size(out);
    const auto modified = fs::last_write_time(out).time_since_epoch().count();
    const std::string missing_stage = out + ".falcon.tmp";
    writeFile(out + ".falcon.commit",
              missing_stage + "\n" + out + "\n" + std::to_string(size) + "\n" +
                  std::to_string(static_cast<std::int64_t>(modified)) + "\n0\n0\n0\n");

    const auto task = makeTask(1301, server().url("/recovered.bin"), out);
    (void)task;
    // DLC-102c：原生会话 run 入口的 recover_http_output —— 带 .falcon.commit
    // intent → OutputCommitter::recover 收口 → 发 Completed 事件即删除
    // intent，全程零 GET（旧 recover_pending_output 的等价断言）
    std::vector<TransferEvent> events;
    auto parameters = streamParameters(
        "http-recovered", 1301, server().url("/recovered.bin"), out, {});
    EXPECT_FALSE(runHttpSession(*handler(), parameters, &events));

    ASSERT_FALSE(events.empty());
    EXPECT_EQ(events.back().kind, TransferEventKind::Completed);
    EXPECT_EQ(readFile(out), head.body);
    EXPECT_FALSE(fs::exists(out + ".falcon.commit"));
    const auto requests = server().requests();
    EXPECT_EQ(std::count_if(requests.begin(), requests.end(), [](const auto& request) {
        return request.method == "GET";
    }), 0);
}

TEST_F(HttpHandlerEdgesTest, DiskFullBeforeSingleStreamCommitDoesNotPublish) {
    FakeResponse response;
    response.body = "single-stream payload";
    server().set_response("/disk-full-single.bin", response);
    TempDir dir;
    const std::string out = dir.file("disk-full-single.bin");
    auto task = makeTask(1302, server().url("/disk-full-single.bin"), out);
    (void)task;
    // DLC-102c：原生流会话的 publish barrier 内 commit 失败同抛
    // FileIOException；状态由调用方管理（原生会话不改任务状态）
    auto parameters = streamParameters(
        "http-disk-single", 1302, server().url("/disk-full-single.bin"), out, {});

    {
        falcon::detail::ScopedInjection inject(
            falcon::detail::InjectPoint::OutputCommitFlush);
        EXPECT_THROW(runHttpSession(*handler(), parameters), FileIOException);
    }
    EXPECT_NE(task->status(), TaskStatus::Completed);
    EXPECT_FALSE(fs::exists(out));
    EXPECT_TRUE(fs::exists(out + ".falcon.tmp"));
}

TEST_F(HttpHandlerEdgesTest, DiskFullBeforeSegmentedCommitDoesNotPublish) {
    FakeResponse response;
    response.support_range = true;
    response.body = std::string(128, 's');
    server().set_response("/disk-full-segmented.bin", response);
    TempDir dir;
    const std::string out = dir.file("disk-full-segmented.bin");
    DownloadOptions options;
    options.max_connections = 3;
    options.min_segment_size = 1;
    const auto task = makeTask(1303, server().url("/disk-full-segmented.bin"), out, options);
    (void)task;
    // DLC-102c：原生 Range 会话 publish barrier 内 commit 失败同抛
    // FileIOException；状态由调用方管理（原生会话不改任务状态）
    auto parameters = streamParameters(
        "http-disk-seg", 1303, server().url("/disk-full-segmented.bin"),
        out, options);
    parameters.options.max_connections = 3;
    parameters.options.min_segment_size = 1;
    parameters.file_info.total_size = 128;
    parameters.file_info.supports_resume = true;

    {
        falcon::detail::ScopedInjection inject(
            falcon::detail::InjectPoint::OutputCommitFlush);
        EXPECT_THROW(runHttpSession(*handler(), parameters), FileIOException);
    }
    EXPECT_NE(task->status(), TaskStatus::Completed);
    EXPECT_FALSE(fs::exists(out));
    EXPECT_TRUE(fs::exists(out + ".falcon.tmp"));
}

TEST_F(HttpHandlerEdgesTest, WrongExpectedDigestCannotPublishSingleStream) {
    FakeResponse response;
    response.body = "single-stream digest mismatch";
    server().set_response("/bad-digest-single.bin", response);
    TempDir dir;
    const std::string out = dir.file("bad-digest-single.bin");
    auto task = makeTask(1304, server().url("/bad-digest-single.bin"), out);
    auto parameters = streamParameters(
        "http-bad-digest-single", 1304,
        server().url("/bad-digest-single.bin"), out, {});
    parameters.file_info.expected_sha256 = std::string(64, '0');

    // DLC-102c：原生流会话的 SHA-256 校验失败同抛 DownloadFailedException
    // （与 NativeStreamSessionRejectsWrongDigestBeforePublish 同语义）
    std::vector<TransferEvent> events;
    EXPECT_THROW(runHttpSession(*handler(), parameters, &events),
                 DownloadFailedException);
    EXPECT_NE(task->status(), TaskStatus::Completed);
    EXPECT_FALSE(fs::exists(out));
    EXPECT_TRUE(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Verification &&
               event.verification_info &&
               event.verification_info->status == VerificationStatus::Failed;
    }));
}

TEST_F(HttpHandlerEdgesTest, WrongExpectedDigestCannotPublishSegmentedDownload) {
    FakeResponse response;
    response.support_range = true;
    response.body = std::string(128, 'd');
    server().set_response("/bad-digest-segmented.bin", response);
    TempDir dir;
    const std::string out = dir.file("bad-digest-segmented.bin");
    DownloadOptions options;
    options.max_connections = 3;
    options.min_segment_size = 1;
    const auto task = makeTask(1305, server().url("/bad-digest-segmented.bin"), out, options);
    (void)task;
    auto parameters = streamParameters(
        "http-bad-digest-seg", 1305,
        server().url("/bad-digest-segmented.bin"), out, options);
    parameters.options.max_connections = 3;
    parameters.options.min_segment_size = 1;
    parameters.file_info.total_size = 128;
    parameters.file_info.supports_resume = true;
    parameters.file_info.expected_sha256 = std::string(64, '0');

    // DLC-102c：原生 Range 会话的 SHA-256 校验失败同抛 DownloadFailedException
    // （与 NativeRangeSessionRejectsWrongDigestBeforePublish 同语义）
    std::vector<TransferEvent> events;
    EXPECT_THROW(runHttpSession(*handler(), parameters, &events),
                 DownloadFailedException);
    EXPECT_FALSE(fs::exists(out));
    EXPECT_TRUE(std::any_of(events.begin(), events.end(), [](const auto& event) {
        return event.kind == TransferEventKind::Verification &&
               event.verification_info &&
               event.verification_info->status == VerificationStatus::Failed;
    }));
}

TEST_F(HttpHandlerEdgesTest, SegmentedPublishFailureDoesNotReplaceDirectory) {
    FakeResponse response;
    response.support_range = true;
    response.body = std::string(128, 'p');
    server().set_response("/blocked-segmented.bin", response);
    TempDir dir;
    const std::string out = dir.file("blocked-segmented.bin");
    fs::create_directory(out);
    DownloadOptions options;
    options.max_connections = 3;
    options.min_segment_size = 1;

    // DLC-102c：原生 Range 会话 publish 阶段的 OutputReservation 对目录
    // 最终路径 → FileIOException（OutputReservation::acquire 同语义），
    // 已存在的目录绝不被覆盖
    auto parameters = streamParameters(
        "http-blocked-seg", 1306,
        server().url("/blocked-segmented.bin"), out, options);
    parameters.options.max_connections = 3;
    parameters.options.min_segment_size = 1;
    parameters.file_info.total_size = 128;
    parameters.file_info.supports_resume = true;
    EXPECT_THROW(runHttpSession(*handler(), parameters), FileIOException);
    EXPECT_TRUE(fs::is_directory(out));
}
