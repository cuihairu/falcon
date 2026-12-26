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
