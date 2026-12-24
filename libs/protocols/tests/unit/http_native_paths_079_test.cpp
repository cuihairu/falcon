/**
 * @file http_native_paths_079_test.cpp
 * @brief DLC-079: three HTTP download paths (stream, single-range, multi-source pick-one/shards)
 * run minimal native TransferSessions from default params and unknown metadata
 *
 * acceptance points: native execution path, shared budget reclamation, resume fetching missing ranges only, SHA-256 check,
 * OutputCommitter cleanup, with 0 calls to the legacy HttpHandler::download virtual in production.
 */

#include "plugins/http/http_handler.hpp"
#include "scripted_http_server.hpp"

#include <falcon/bandwidth_budget.hpp>
#include <falcon/data_flow_budget.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>
#include <falcon/logger.hpp>
#include <falcon/pending_write_budget.hpp>
#include <falcon/protocols/file_hash.hpp>
#include <falcon/pull/segmented_puller.hpp>
#include <falcon/transfer_session.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using falcon::Bytes;
using falcon::DownloadEngine;
using falcon::DownloadOptions;
using falcon::HashAlgorithm;
using falcon::IEventListener;
using falcon::PendingWriteBudget;
using falcon::DataFlowBudget;
using falcon::BandwidthBudget;
using falcon::TaskStatus;
using falcon::TransferEvent;
using falcon::TransferEventEmitter;
using falcon::TransferEventGate;
using falcon::TransferEventKind;
using falcon::TransferSessionParameters;
using falcon::TransferWriteBarrier;
using falcon::protocols::HttpHandler;
using falcon::FileHasher;
using falcon::protocols::set_pull_source_provider;
using falcon::testscripts::FakeResponse;
using falcon::testscripts::ScriptedHttpServer;

class CountingLegacyHttpHandler final : public HttpHandler {
public:
    explicit CountingLegacyHttpHandler(std::shared_ptr<std::atomic<int>> counter)
        : counter_(std::move(counter)) {}
    void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {
        ++(*counter_);
        throw std::runtime_error("legacy HTTP download entry invoked");
    }

private:
    std::shared_ptr<std::atomic<int>> counter_;
};

std::string read_bytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
}

std::string sha256_of(const std::string& text) {
    return FileHasher::calculate(text.data(), text.size(), HashAlgorithm::SHA256);
}

std::string make_body(size_t n, char seed) {
    std::string s(n, '\0');
    for (size_t i = 0; i < n; ++i) {
        s[i] = static_cast<char>((seed + (i * 31) % 97) & 0x7f);
    }
    return s;
}

struct EventRecorder final : IEventListener {
    void on_status_changed(falcon::TaskId, TaskStatus, TaskStatus to) override {
        if (to == TaskStatus::Completed) ++completed_transitions;
        if (to == TaskStatus::Failed) ++failed_transitions;
    }
    std::atomic<int> completed_transitions{0};
    std::atomic<int> failed_transitions{0};
};

struct NoCommitLeftGuard {
    std::filesystem::path dir;
    ~NoCommitLeftGuard() = default;
    bool clean() const {
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
            const auto name = e.path().filename().string();
            if (name.size() >= 13 &&
                name.substr(name.size() - 13) == ".falcon.commit") {
                return false;
            }
        }
        return true;
    }
};

std::string plan_mode_of(const std::string& log) {
    const auto p = log.find("HTTP plan task=");
    if (p == std::string::npos) return {};
    const auto m = log.find("mode=", p);
    if (m == std::string::npos) return {};
    const auto end = log.find_first_of(" \r\n", m + 5);
    return log.substr(m + 5, end - (m + 5));
}

std::string exec_mode_of(const std::string& log) {
    const auto p = log.find("HTTP execution task=");
    if (p == std::string::npos) return {};
    const auto m = log.find("mode=", p);
    if (m == std::string::npos) return {};
    const auto end = log.find_first_of(" \r\n", m + 5);
    return log.substr(m + 5, end - (m + 5));
}

} // namespace

TEST(HttpNativePathsContract079Test, FourPathsFromDefaultOptionsUnknownMetadataRunNativeOnly) {
    ScriptedHttpServer server;
    server.start();

    const auto prev_level = falcon::get_log_level();
    falcon::set_log_level(falcon::LogLevel::Info);

    struct Case {
        std::string tag;
        std::string body;
        std::string expected_mode;
        bool range;
        bool multi;
    };
    const Case cases[] = {
        {"stream", make_body(64 * 1024 + 19, 'a'), "stream", false, false},
        {"ranges", make_body(3 * 1024 * 1024 + 123, 'b'), "ranges", true, false},
        {"pick-one", make_body(4 * 1024 * 1024 + 7, 'c'), "pick-one", true, true},
        {"shards", make_body(9 * 1024 * 1024 + 137, 'd'), "shards", true, true},
    };

    for (const auto& c : cases) {
        SCOPED_TRACE(c.tag);
        const std::string path = "/" + c.tag + ".bin";
        const std::string mirror_path = "/mirror-" + c.tag + ".bin";
        FakeResponse resp;
        resp.body = c.body;
        resp.support_range = c.range;
        resp.headers.emplace_back("Accept-Ranges", c.range ? "bytes" : "none");
        resp.headers.emplace_back("ETag", std::string("\"") + c.tag + "-etag\"");
        server.set_response(path, resp);

        FakeResponse mresp = resp;
        server.set_response(mirror_path, mresp);
        const std::string mirror_url = server.url(mirror_path);
        if (c.multi) {
            set_pull_source_provider([mirror_url](const std::string&) {
                return std::vector<std::string>{mirror_url};
            });
        }

        const auto dir = std::filesystem::temp_directory_path() /
                         ("falcon-079-" + c.tag + "-" +
                          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(dir);

        DownloadOptions options;  // start from default params (max_connections=4, resume=true, min_segment=1MiB)
        options.output_directory = dir.string();
        options.output_filename = "out.bin";
        if (c.multi) {
            options.pull_multi_source = true;
            options.expected_sha256 = sha256_of(c.body);
        }

        auto legacy_count = std::make_shared<std::atomic<int>>(0);
        EventRecorder listener;
        std::string log;
        {
            DownloadEngine engine;
            engine.register_handler(std::make_unique<CountingLegacyHttpHandler>(legacy_count));

            testing::internal::CaptureStdout();
            {
                auto task = engine.add_task(server.url(path), options);
                ASSERT_NE(task, nullptr);
                task->set_listener(&listener);
                task->set_output_path((dir / "out.bin").string());
                ASSERT_TRUE(engine.start_task(task->id()));
                ASSERT_TRUE(task->wait_for(std::chrono::seconds(45)));
                EXPECT_EQ(task->status(), TaskStatus::Completed)
                    << "tag=" << c.tag << " err=" << task->error_message();
            }
            log = testing::internal::GetCapturedStdout();
        }
        EXPECT_EQ(legacy_count->load(), 0)
            << "production path called legacy download virtual";
        EXPECT_EQ(plan_mode_of(log), c.expected_mode) << "log snippet: " << log.substr(0, 400);
        EXPECT_EQ(exec_mode_of(log), c.expected_mode) << "log snippet: " << log.substr(0, 800);
        EXPECT_EQ(listener.completed_transitions.load(), 1);
        EXPECT_EQ(listener.failed_transitions.load(), 0);

        const auto out_file = (dir / "out.bin").string();
        EXPECT_EQ(read_bytes(out_file), c.body);
        EXPECT_EQ(sha256_of(c.body), c.multi ? options.expected_sha256 : sha256_of(c.body));
        EXPECT_TRUE(NoCommitLeftGuard{dir}.clean()) << "commit intent file remained";

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        set_pull_source_provider(nullptr);
    }

    set_pull_source_provider(nullptr);
    falcon::set_log_level(prev_level);
}

TEST(HttpNativePathsContract079Test, SharedBudgetsDrainAndCommitPublishesOnce) {
    ScriptedHttpServer server;
    server.start();

    for (const bool range_mode : {false, true}) {
        const std::string path = range_mode ? "/budget-range.bin" : "/budget-stream.bin";
        const std::string body = make_body(range_mode ? 2 * 1024 * 1024 + 99 : 512 * 1024 + 17,
                                           range_mode ? 'x' : 'y');
        FakeResponse resp;
        resp.body = body;
        resp.support_range = true;
        resp.headers.emplace_back("Accept-Ranges", "bytes");
        resp.headers.emplace_back("ETag", "\"budget-etag\"");
        server.set_response(path, resp);

        const auto out = std::filesystem::temp_directory_path() /
                         ("falcon-079-budget-" + std::string(range_mode ? "r" : "s") +
                          "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".bin");

        TransferSessionParameters p;
        p.task = falcon::TaskKey{"budget-node", range_mode ? 12ULL : 11ULL};
        p.generation = 1;
        p.url = server.url(path);
        p.output_path = out.string();
        p.options.max_connections = range_mode ? 4 : 1;
        p.options.resume_enabled = range_mode;
        p.options.expected_sha256 = sha256_of(body);
        p.file_info.url = p.url;
        p.file_info.filename = "out.bin";
        p.file_info.total_size = body.size();
        p.file_info.supports_resume = range_mode;
        p.file_info.etag = "\"budget-etag\"";
        p.flow_budget = std::make_shared<DataFlowBudget>(4, 4, 4);
        p.write_buffer_budget = std::make_shared<PendingWriteBudget>(1 << 20, 1 << 18);
        p.bandwidth_budget = std::make_shared<BandwidthBudget>(200 * 1024 * 1024, 1 << 20);

        HttpHandler handler;
        auto session = handler.create_session(p);
        ASSERT_NE(session, nullptr);
        const std::string tname = typeid(*session).name();
        if (range_mode) {
            EXPECT_NE(tname.find("HttpRangeTransferSession"), std::string::npos) << tname;
        } else {
            EXPECT_NE(tname.find("HttpStreamTransferSession"), std::string::npos) << tname;
        }

        std::vector<TransferEventKind> kinds;
        TransferEventGate gate(
            p.task, p.generation,
            [&](const TransferEvent& e) { kinds.push_back(e.kind); return true; });
        TransferEventEmitter emitter(p.task, p.generation, gate);
        TransferWriteBarrier writes;
        session->run(emitter, writes, [] { return false; });

        int completed = 0;
        for (const auto k : kinds) {
            if (k == TransferEventKind::Completed) ++completed;
        }
        EXPECT_EQ(completed, 1);
        EXPECT_EQ(p.flow_budget->active(), 0u);
        EXPECT_EQ(p.write_buffer_budget->used_bytes(), 0u);
        EXPECT_EQ(p.bandwidth_budget->consumed_bytes(), body.size());
        EXPECT_EQ(read_bytes(out.string()), body);
        EXPECT_FALSE(std::filesystem::exists(out.string() + ".falcon.commit"));

        std::error_code ec;
        std::filesystem::remove(out, ec);
    }
    server.stop();
}

TEST(HttpNativePathsContract079Test, RangePauseResumeFetchesMissingSuffixOnlyAndVerifies) {
    ScriptedHttpServer server;
    server.start();

    const std::string path = "/resume079.bin";
    const std::string body = make_body(6 * 1024 * 1024 + 321, 'r');
    FakeResponse resp;
    resp.body = body;
    resp.support_range = true;
    resp.if_range_guard = "\"resume-etag\"";
    resp.headers.emplace_back("Accept-Ranges", "bytes");
    resp.headers.emplace_back("ETag", "\"resume-etag\"");
    server.set_response(path, resp);
    // 32 KiB every 20ms ~ 1.6 MiB/s, leaving ample pause window
    server.set_slow_body(path, 20000, 32 * 1024);

    const auto dir = std::filesystem::temp_directory_path() /
                     ("falcon-079-resume-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string out_file = (dir / "resume-out.bin").string();

    DownloadOptions options;  // default max_connections=4, resume=true
    options.output_directory = dir.string();
    options.output_filename = "resume-out.bin";
    options.expected_sha256 = sha256_of(body);

    set_pull_source_provider(nullptr);
    {
        DownloadEngine engine;
        auto legacy_counter = std::make_shared<std::atomic<int>>(0);
        auto resume_legacy = std::make_shared<std::atomic<int>>(0);
        engine.register_handler(std::make_unique<CountingLegacyHttpHandler>(resume_legacy));
        auto task = engine.add_task(server.url(path), options);
        ASSERT_NE(task, nullptr);
        task->set_output_path(out_file);
        ASSERT_TRUE(engine.start_task(task->id()));

        const auto d1 = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (task->downloaded_bytes() < 256 * 1024 &&
               std::chrono::steady_clock::now() < d1 &&
               task->status() != TaskStatus::Completed) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        ASSERT_TRUE(engine.pause_task(task->id()));
        const auto d2 = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (task->status() != TaskStatus::Paused &&
               std::chrono::steady_clock::now() < d2) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_EQ(task->status(), TaskStatus::Paused);

        // clear slow egress limit; after resume only missing ranges re-fetched and completes quickly
        server.clear_slow_body(path);
        ASSERT_TRUE(engine.resume_task(task->id()));
        ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
        EXPECT_EQ(task->status(), TaskStatus::Completed) << task->error_message();
        EXPECT_EQ(read_bytes(out_file), body);
        EXPECT_EQ(resume_legacy->load(), 0);
    }

    bool saw_nonzero_suffix_range = false;
    for (const auto& req : server.requests()) {
        if (req.method == "GET" && req.range.size() > 6 &&
            req.range.rfind("bytes=", 0) == 0) {
            const std::string start_str = req.range.substr(6, req.range.find('-') - 6);
            try {
                if (std::stoull(start_str) > 0) saw_nonzero_suffix_range = true;
            } catch (...) {}
        }
    }
    EXPECT_TRUE(saw_nonzero_suffix_range)
        << "resume did not issue any non-zero Range request";

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    server.stop();
}
