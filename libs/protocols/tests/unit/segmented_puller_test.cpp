/**
 * @file segmented_puller_test.cpp
 * @brief V1 multi-source pick-one puller tests (P2SP-S3-001).
 *
 * Loopback dual-source tests per docs/design/p2sp-segmented-pull.md §7
 * (loopback S3-1 row) and the todo P2SP-S3-001 acceptance line:
 *   - dual-source loopback: task-URL mirror + provider node source serving
 *     the same bytes by sha256 -> task completes through the multi-source
 *     path with the chosen (fast) source;
 *   - slow-source injection: probe ranking must pick the fast source;
 *   - chosen-source kill mid-transfer (one-shot abort injection) -> switch
 *     to the other source, Range-resume from the byte offset, task still
 *     completes with byte-correct content and passing terminal sha256;
 *   - probe failure -> graceful fallback (scoreless sources keep pool
 *     order, transfer still completes);
 *   - bad-source injection: a source serving wrong bytes -> terminal
 *     whole-file sha256 fails -> task fails with existing semantics (§6.3
 *     zero-privilege nail);
 *   - single-source / no-hash / flag-off regressions: the gate never
 *     engages and the existing path is unchanged;
 *   - pure helpers: aggregate/dedup, EWMA seeding, sha256 form check.
 */

#include <gtest/gtest.h>
#include <falcon/download_task.hpp>
#include <falcon/download_options.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocols/file_hash.hpp>
#include <falcon/pull/segmented_puller.hpp>

#include "../../tests/unit/scripted_http_server.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace falcon;
using namespace falcon::protocols;
using falcon::testscripts::FakeResponse;
using falcon::testscripts::ScriptedHttpServer;

namespace fs = std::filesystem;

namespace {

const char* kBody =
    "Falcon P2SP S3-1 multi-source pick-one loopback payload. "
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

std::string sha256_hex_of(const std::string& data) {
    return FileHasher::calculate(data.data(), data.size(),
                                 HashAlgorithm::SHA256);
}

/// Standard loopback fixture: task URL at /mirror.bin + provider source at
/// /by-sha256/<hex>, both serving the same body with Range support.
class DualSourceFixture {
public:
    DualSourceFixture() {
        const std::string hex = sha256_hex_of(kBody);
        FakeResponse resp;
        resp.status = 200;
        resp.body = kBody;
        resp.support_range = true;
        server_.set_response("/mirror.bin", resp);
        server_.set_response("/by-sha256/" + hex, resp);
        server_.start();
    }

    std::string mirror_url() const { return server_.url("/mirror.bin"); }
    std::string node_url() const {
        return server_.url("/by-sha256/" + sha256_hex_of(kBody));
    }
    const std::string& body() const { return body_; }
    const std::string& sha() const { return sha_; }

    testscripts::ScriptedHttpServer server_;

private:
    std::string body_ = kBody;
    std::string sha_ = sha256_hex_of(kBody);
};

/// Build a task wired to out_dir/<name> with the known sha256 in FileInfo
/// (the §6.4 pre-download hash tracks — the gate precondition).
DownloadTask::Ptr make_task(TaskId id, const std::string& url,
                            const std::string& out_dir,
                            const std::string& sha_hex,
                            std::size_t total_size,
                            bool multi_source) {
    DownloadOptions options;
    options.output_directory = out_dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = multi_source;
    options.timeout_seconds = 10;
    options.max_retries = 3;
    auto task = std::make_shared<DownloadTask>(id, url, options);
    FileInfo info;
    info.url = url;
    info.filename = "out.bin";
    info.total_size = total_size;
    info.supports_resume = true;
    info.expected_sha256 = sha_hex;
    task->set_file_info(info);
    task->set_output_path((fs::path(out_dir) / "out.bin").string());
    return task;
}

std::string read_file_or_empty(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return {};
    std::string data((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    return data;
}

}  // namespace

// ---------------------------------------------------------------------------
// Pure helpers (zero network)
// ---------------------------------------------------------------------------

TEST(SegmentedPullerTest, NormalizeUrlKeyStripsQueryFragmentAndCase) {
    EXPECT_EQ(SegmentedPuller::normalize_url_key(
                  "HTTP://Example.COM:8080/By-Sha256/Abc?token=x#frag"),
              "http://example.com:8080/by-sha256/abc");
    // Non-URL strings lowercase verbatim.
    EXPECT_EQ(SegmentedPuller::normalize_url_key("MiRRoR"), "mirror");
}

TEST(SegmentedPullerTest, AggregateMergesDedupsAndKeepsTaskUrlFirst) {
    const auto pool = SegmentedPuller::aggregate_sources(
        "http://host.test/mirror.bin",
        {"http://other.test/by-sha256/aa",
         "http://host.test/mirror.bin?sig=1",  // same key as task URL
         "ftp://not-http.test/file",
         "http://other.test/by-sha256/aa"});   // exact duplicate

    ASSERT_EQ(pool.size(), 2u);
    EXPECT_EQ(pool[0].kind, PullSource::Kind::TaskUrl);
    EXPECT_EQ(pool[0].origin, "task");
    EXPECT_EQ(pool[1].kind, PullSource::Kind::SwarmNode);
    EXPECT_EQ(pool[1].url, "http://other.test/by-sha256/aa");
    // Zero privilege: node sources share the candidate struct (same fields
    // probed/scored as the task URL).
    EXPECT_TRUE(pool[1].accept_ranges);
    EXPECT_DOUBLE_EQ(pool[1].ewma_bytes_per_s, 0.0);
}

TEST(SegmentedPullerTest, EwmaFirstSampleSeedsThenSmooths) {
    const double a = 0.3;
    EXPECT_DOUBLE_EQ(SegmentedPuller::ewma_update(0.0, 100.0, a), 100.0);
    EXPECT_DOUBLE_EQ(SegmentedPuller::ewma_update(100.0, 200.0, a),
                     0.3 * 200.0 + 0.7 * 100.0);
}

TEST(SegmentedPullerTest, Sha256HexFormCheck) {
    EXPECT_TRUE(SegmentedPuller::is_sha256_hex(std::string(64, 'a')));
    EXPECT_TRUE(SegmentedPuller::is_sha256_hex(std::string(64, 'F')));
    EXPECT_FALSE(SegmentedPuller::is_sha256_hex(std::string(63, 'a')));
    EXPECT_FALSE(SegmentedPuller::is_sha256_hex(std::string(64, 'g')));
    EXPECT_FALSE(SegmentedPuller::is_sha256_hex(""));
}

// ---------------------------------------------------------------------------
// Provider seam (registration + degradation)
// ---------------------------------------------------------------------------

TEST(SegmentedPullerTest, ProviderSeamRoundTripAndClear) {
    ASSERT_FALSE(pull_source_provider_snapshot());  // default: unregistered
    set_pull_source_provider([](const std::string& sha) {
        return std::vector<std::string>{"http://node.test/by-sha256/" + sha};
    });
    const auto provider = pull_source_provider_snapshot();
    ASSERT_TRUE(provider);
    EXPECT_EQ(provider(std::string(64, 'a')),
              (std::vector<std::string>{"http://node.test/by-sha256/" +
                                        std::string(64, 'a')}));
    set_pull_source_provider(nullptr);
    EXPECT_FALSE(pull_source_provider_snapshot());
}

// ---------------------------------------------------------------------------
// Loopback: dual-source pick-one, probe ranking, failure switch
// ---------------------------------------------------------------------------

TEST(SegmentedPullerLoopbackTest, DualSourceCompletesThroughMultiSourcePath) {
    DualSourceFixture fx;
    const std::string dir = "test_data_pull_basic";
    fs::create_directories(dir);

    DownloadOptions options;
    options.output_directory = dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = true;
    options.timeout_seconds = 10;
    auto task = std::make_shared<DownloadTask>(1, fx.mirror_url(), options);
    FileInfo info;
    info.url = fx.mirror_url();
    info.filename = "out.bin";
    info.total_size = fx.body().size();
    info.supports_resume = true;
    info.expected_sha256 = fx.sha();
    task->set_file_info(info);
    task->set_output_path((fs::path(dir) / "out.bin").string());

    // Probe both loopback sources with the default probe size (256KB >> the
    // test body): both succeed, ranking picks one, single-connection pull
    // completes, terminal sha256 passes, publish renames the temp file.
    SegmentedPuller puller;
    auto pool = SegmentedPuller::aggregate_sources(
        fx.mirror_url(), {fx.node_url()});
    ASSERT_EQ(pool.size(), 2u);
    puller.download(task, nullptr, std::move(pool));

    ASSERT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(read_file_or_empty((fs::path(dir) / "out.bin").string()), fx.body());
    const auto verification = task->get_verification();
    ASSERT_TRUE(verification.has_value());
    EXPECT_TRUE(verification->passed);
    EXPECT_EQ(verification->algorithm, "sha-256");
    EXPECT_EQ(verification->expected_hash, fx.sha());
    EXPECT_FALSE(fs::exists((fs::path(dir) / "out.bin").string() + ".falcon.tmp"));
    fs::remove_all(dir);
}

TEST(SegmentedPullerLoopbackTest, ProbeRanksFastSourceFirst) {
    DualSourceFixture fx;
    // Slow the mirror path (the task URL) hard; the node source stays fast.
    fx.server_.set_slow_body("/mirror.bin", 20000, 16);
    const std::string dir = "test_data_pull_rank";
    fs::create_directories(dir);

    DownloadOptions options;
    options.output_directory = dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = true;
    auto task = std::make_shared<DownloadTask>(2, fx.mirror_url(), options);
    FileInfo info;
    info.url = fx.mirror_url();
    info.filename = "out.bin";
    info.total_size = fx.body().size();
    info.supports_resume = true;
    info.expected_sha256 = fx.sha();
    task->set_file_info(info);
    task->set_output_path((fs::path(dir) / "out.bin").string());

    SegmentedPuller puller;
    auto pool = SegmentedPuller::aggregate_sources(
        fx.mirror_url(), {fx.node_url()});
    // Small probe window keeps the slow probe cheap (the body is tiny; the
    // delay dominates).
    puller.probe_and_rank(pool, options);

    ASSERT_GE(pool.size(), 2u);
    EXPECT_GT(pool[0].ewma_bytes_per_s, 0.0);
    EXPECT_EQ(pool[0].url, fx.node_url())
        << "fast (unthrottled) source must rank first";
    fs::remove_all(dir);
}

TEST(SegmentedPullerLoopbackTest, ChosenSourceKilledMidTransferSwitches) {
    DualSourceFixture fx;
    // One-shot injection: the node source (expected winner after ranking —
    // mirror path is slowed so the probe scores it lower) delivers a short
    // body then hard-disconnects. The puller must switch to the other
    // source and finish with byte-correct content.
    fx.server_.set_slow_body("/mirror.bin", 8000, 64);
    fx.server_.set_abort_after("/by-sha256/" + sha256_hex_of(kBody),
                               fx.body().size() / 2);
    const std::string dir = "test_data_pull_switch";
    fs::create_directories(dir);

    DownloadOptions options;
    options.output_directory = dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = true;
    options.timeout_seconds = 10;
    options.retry_delay_seconds = 0;  // keep the test fast
    auto task = std::make_shared<DownloadTask>(3, fx.mirror_url(), options);
    FileInfo info;
    info.url = fx.mirror_url();
    info.filename = "out.bin";
    info.total_size = fx.body().size();
    info.supports_resume = true;
    info.expected_sha256 = fx.sha();
    task->set_file_info(info);
    task->set_output_path((fs::path(dir) / "out.bin").string());

    SegmentedPuller puller;
    auto pool = SegmentedPuller::aggregate_sources(
        fx.mirror_url(), {fx.node_url()});
    puller.download(task, nullptr, std::move(pool));

    ASSERT_EQ(task->status(), TaskStatus::Completed)
        << "killed source must be switched away from, not fail the task";
    EXPECT_EQ(read_file_or_empty((fs::path(dir) / "out.bin").string()), fx.body());
    EXPECT_TRUE(task->get_verification().has_value());
    EXPECT_TRUE(task->get_verification()->passed);
    fs::remove_all(dir);
}

TEST(SegmentedPullerLoopbackTest, AllSourcesDeadFailsTask) {
    DualSourceFixture fx;
    // Every Range request from offset >0 gets a 500: after the first source
    // transfer fails, all further attempts fail too -> task-level failure
    // with the existing NetworkException semantics.
    fx.server_.set_response("/mirror.bin", [&] {
        FakeResponse r;
        r.status = 200;
        r.body = kBody;
        r.support_range = true;
        r.fail_nonzero_range = true;
        return r;
    }());
    fx.server_.set_response("/by-sha256/" + sha256_hex_of(kBody), [&] {
        FakeResponse r;
        r.status = 200;
        r.body = kBody;
        r.support_range = true;
        r.fail_nonzero_range = true;
        return r;
    }());
    const std::string dir = "test_data_pull_dead";
    fs::create_directories(dir);

    DownloadOptions options;
    options.output_directory = dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = true;
    options.timeout_seconds = 5;
    options.retry_delay_seconds = 0;
    auto task = std::make_shared<DownloadTask>(4, fx.mirror_url(), options);
    FileInfo info;
    info.url = fx.mirror_url();
    info.filename = "out.bin";
    info.total_size = fx.body().size();
    info.supports_resume = true;
    info.expected_sha256 = fx.sha();
    task->set_file_info(info);
    task->set_output_path((fs::path(dir) / "out.bin").string());

    SegmentedPuller puller;
    auto pool = SegmentedPuller::aggregate_sources(
        fx.mirror_url(), {fx.node_url()});
    // First attempt pulls from offset 0 (fresh temp file) and succeeds on
    // one source only if that source never errors; force a resume shape by
    // pre-seeding a partial temp file so the first request carries Range.
    const std::string temp = (fs::path(dir) / "out.bin").string() + ".falcon.tmp";
    {
        std::ofstream out(temp, std::ios::binary);
        out << fx.body().substr(0, 16);
    }

    EXPECT_THROW(puller.download(task, nullptr, std::move(pool)),
                 NetworkException);
    // Failure semantics match download_single: the puller throws and the
    // engine worker catch turns that into Failed; a direct call therefore
    // leaves the task status untouched (never Completed).
    EXPECT_NE(task->status(), TaskStatus::Completed);
    fs::remove_all(dir);
}

TEST(SegmentedPullerLoopbackTest, BadSourceBytesFailTerminalVerification) {
    DualSourceFixture fx;
    // §6.3 zero-privilege nail: the node source serves same-length wrong
    // bytes. Terminal whole-file sha256 must fail the task and delete the
    // half-truth.
    FakeResponse bad;
    bad.status = 200;
    bad.body = fx.body();
    std::string corrupted = bad.body;
    corrupted[0] = static_cast<char>(corrupted[0] ^ 0xFF);
    bad.body = corrupted;
    bad.support_range = true;
    fx.server_.set_response("/by-sha256/" + sha256_hex_of(kBody), bad);
    // Probe must also prefer... actually both probe fine; make the bad
    // source win ranking deterministically so the corrupted bytes are the
    // ones that land: slow the mirror path.
    fx.server_.set_slow_body("/mirror.bin", 12000, 32);
    const std::string dir = "test_data_pull_bad";
    fs::create_directories(dir);

    DownloadOptions options;
    options.output_directory = dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = true;
    options.timeout_seconds = 10;
    options.retry_delay_seconds = 0;
    auto task = std::make_shared<DownloadTask>(5, fx.mirror_url(), options);
    FileInfo info;
    info.url = fx.mirror_url();
    info.filename = "out.bin";
    info.total_size = fx.body().size();
    info.supports_resume = true;
    info.expected_sha256 = fx.sha();
    task->set_file_info(info);
    task->set_output_path((fs::path(dir) / "out.bin").string());

    SegmentedPuller puller;
    auto pool = SegmentedPuller::aggregate_sources(
        fx.mirror_url(), {fx.node_url()});
    bool thrown = false;
    try {
        puller.download(task, nullptr, std::move(pool));
        FAIL() << "corrupted bytes must fail the task";
    } catch (const DownloadFailedException& e) {
        thrown = true;
        EXPECT_NE(std::string(e.what()).find("sha256"), std::string::npos)
            << "failure must name the verification: " << e.what();
    }
    EXPECT_TRUE(thrown);
    // Same failure channel as download_single: exception (worker -> Failed),
    // a direct call never reports Completed on corrupted bytes.
    EXPECT_NE(task->status(), TaskStatus::Completed);
    EXPECT_FALSE(fs::exists((fs::path(dir) / "out.bin").string() + ".falcon.tmp"))
        << "half-finished (corrupted) file must be deleted";
    fs::remove_all(dir);
}

// ---------------------------------------------------------------------------
// HttpHandler gate (flag off = byte-identical legacy path; flag on + pool
// >= 2 = multi-source puller)
// ---------------------------------------------------------------------------

#include "../../plugins/http/http_handler.hpp"

TEST(SegmentedPullerGateTest, FlagOffTakesExistingPathEvenWithProvider) {
    falcon::testscripts::ScriptedHttpServer server;
    FakeResponse resp;
    resp.status = 200;
    resp.body = kBody;
    resp.support_range = true;
    server.set_response("/mirror.bin", resp);
    server.start();

    // Provider registered: without the per-task flag the gate must ignore
    // it entirely (default-off byte-identical iron rule).
    set_pull_source_provider([](const std::string& sha) {
        return std::vector<std::string>{"http://127.0.0.1:1/by-sha256/" + sha};
    });
    struct ProviderGuard {
        ~ProviderGuard() { set_pull_source_provider(nullptr); }
    } guard;

    const std::string dir = "test_data_pull_gate_off";
    fs::create_directories(dir);
    HttpHandler handler;
    DownloadOptions options;
    options.output_directory = dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = false;  // default off
    options.timeout_seconds = 10;
    auto task = std::make_shared<DownloadTask>(11, server.url("/mirror.bin"),
                                               options);
    FileInfo info;
    info.url = server.url("/mirror.bin");
    info.filename = "out.bin";
    info.total_size = std::string(kBody).size();
    info.supports_resume = true;
    info.expected_sha256 = sha256_hex_of(kBody);
    task->set_file_info(info);
    task->set_output_path((fs::path(dir) / "out.bin").string());

    handler.download(task, nullptr);
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(read_file_or_empty((fs::path(dir) / "out.bin").string()),
              std::string(kBody));
    // Legacy path publishes no verification snapshot (existing semantics).
    EXPECT_FALSE(task->get_verification().has_value());
    fs::remove_all(dir);
}

TEST(SegmentedPullerGateTest, FlagOnWithoutHashTakesExistingPath) {
    falcon::testscripts::ScriptedHttpServer server;
    FakeResponse resp;
    resp.status = 200;
    resp.body = kBody;
    resp.support_range = true;
    server.set_response("/mirror.bin", resp);
    server.start();

    set_pull_source_provider([](const std::string& sha) {
        return std::vector<std::string>{"http://127.0.0.1:1/by-sha256/" + sha};
    });
    struct ProviderGuard {
        ~ProviderGuard() { set_pull_source_provider(nullptr); }
    } guard;

    const std::string dir = "test_data_pull_gate_nohash";
    fs::create_directories(dir);
    HttpHandler handler;
    DownloadOptions options;
    options.output_directory = dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = true;  // on, but no known sha256
    options.timeout_seconds = 10;
    auto task = std::make_shared<DownloadTask>(12, server.url("/mirror.bin"),
                                               options);
    FileInfo info;
    info.url = server.url("/mirror.bin");
    info.filename = "out.bin";
    info.total_size = std::string(kBody).size();
    info.supports_resume = true;
    info.expected_sha256.clear();  // unknown during download (§6.4 rule 3)
    task->set_file_info(info);
    task->set_output_path((fs::path(dir) / "out.bin").string());

    handler.download(task, nullptr);
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(read_file_or_empty((fs::path(dir) / "out.bin").string()),
              std::string(kBody));
    fs::remove_all(dir);
}

TEST(SegmentedPullerGateTest, FlagOnSingleSourceTakesExistingPath) {
    falcon::testscripts::ScriptedHttpServer server;
    FakeResponse resp;
    resp.status = 200;
    resp.body = kBody;
    resp.support_range = true;
    server.set_response("/mirror.bin", resp);
    server.start();

    // Provider yields nothing: pool = task URL only -> legacy path.
    set_pull_source_provider(
        [](const std::string&) { return std::vector<std::string>{}; });
    struct ProviderGuard {
        ~ProviderGuard() { set_pull_source_provider(nullptr); }
    } guard;

    const std::string dir = "test_data_pull_gate_single";
    fs::create_directories(dir);
    HttpHandler handler;
    DownloadOptions options;
    options.output_directory = dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = true;
    options.timeout_seconds = 10;
    auto task = std::make_shared<DownloadTask>(13, server.url("/mirror.bin"),
                                               options);
    FileInfo info;
    info.url = server.url("/mirror.bin");
    info.filename = "out.bin";
    info.total_size = std::string(kBody).size();
    info.supports_resume = true;
    info.expected_sha256 = sha256_hex_of(kBody);
    task->set_file_info(info);
    task->set_output_path((fs::path(dir) / "out.bin").string());

    handler.download(task, nullptr);
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(read_file_or_empty((fs::path(dir) / "out.bin").string()),
              std::string(kBody));
    fs::remove_all(dir);
}

TEST(SegmentedPullerGateTest, FlagOnDualSourceEngagesMultiSourcePuller) {
    falcon::testscripts::ScriptedHttpServer server;
    FakeResponse resp;
    resp.status = 200;
    resp.body = kBody;
    resp.support_range = true;
    const std::string sha = sha256_hex_of(kBody);
    server.set_response("/mirror.bin", resp);
    server.set_response("/by-sha256/" + sha, resp);
    server.start();

    set_pull_source_provider([&sha](const std::string&) {
        // Simulated swarm node source (by-sha256 expansion, §10.4 mapping).
        return std::vector<std::string>{
            "http://127.0.0.1:1/by-sha256/" + sha,  // dead provider source
        };
    });
    struct ProviderGuard {
        ~ProviderGuard() { set_pull_source_provider(nullptr); }
    } guard;

    const std::string dir = "test_data_pull_gate_dual";
    fs::create_directories(dir);
    HttpHandler handler;
    DownloadOptions options;
    options.output_directory = dir;
    options.output_filename = "out.bin";
    options.pull_multi_source = true;
    options.timeout_seconds = 10;
    options.retry_delay_seconds = 0;
    auto task = std::make_shared<DownloadTask>(14, server.url("/mirror.bin"),
                                               options);
    FileInfo info;
    info.url = server.url("/mirror.bin");
    info.filename = "out.bin";
    info.total_size = std::string(kBody).size();
    info.supports_resume = true;
    info.expected_sha256 = sha;
    task->set_file_info(info);
    task->set_output_path((fs::path(dir) / "out.bin").string());

    handler.download(task, nullptr);
    // The provider source (127.0.0.1:1) is unreachable: probe fails, the
    // transfer picks the healthy task-URL source, and the puller publishes
    // the verification snapshot (multi-source path marker the legacy path
    // never emits).
    ASSERT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(read_file_or_empty((fs::path(dir) / "out.bin").string()),
              std::string(kBody));
    const auto verification = task->get_verification();
    ASSERT_TRUE(verification.has_value())
        << "verification snapshot = multi-source path was taken";
    EXPECT_TRUE(verification->passed);
    fs::remove_all(dir);
}
