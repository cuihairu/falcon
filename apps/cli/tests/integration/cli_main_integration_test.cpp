
/**
 * @file cli_main_integration_test.cpp
 * @brief Integration tests that exercise the real falcon-cli binary (POSIX only)
 *
 * Runs the actual executable via fork()+execve so that the --coverage
 * instrumentation of main.cpp is taken into account. The child processes are
 * never terminated with SIGKILL; they either exit on their own or receive
 * SIGTERM (which the CLI handles gracefully) so gcda data is still flushed.
 */

#if !defined(_WIN32)

#include "cli_main_integration_test_common.hpp"

#include <falcon/version.hpp>

namespace {

// ============================================================================
// Help / Version
// ============================================================================

TEST_F(CliMainIntegrationTest, HelpLongOptionExitsZero) {
    auto r = run_cli({"--help"});
    EXPECT_EQ(r.exit_code, 0);
    EXPECT_FALSE(r.timed_out);
    EXPECT_TRUE(contains(r.out, std::string("Falcon CLI v") + falcon::VERSION_STRING));
    EXPECT_TRUE(contains(r.out, "Usage:"));
    EXPECT_TRUE(contains(r.out, "--min-split-size"));
}

TEST_F(CliMainIntegrationTest, HelpShortOptionExitsZero) {
    auto r = run_cli({"-h"});
    EXPECT_EQ(r.exit_code, 0);
    EXPECT_TRUE(contains(r.out, "Usage:"));
}

TEST_F(CliMainIntegrationTest, VersionLongOptionExitsZero) {
    auto r = run_cli({"--version"});
    EXPECT_EQ(r.exit_code, 0);
    EXPECT_TRUE(contains(r.out, "Falcon CLI"));
    EXPECT_TRUE(contains(r.out, std::string("v") + falcon::VERSION_STRING));
}

TEST_F(CliMainIntegrationTest, VersionShortOptionExitsZero) {
    auto r = run_cli({"-V"});
    EXPECT_EQ(r.exit_code, 0);
    EXPECT_TRUE(contains(r.out, std::string("v") + falcon::VERSION_STRING));
}

// ============================================================================
// Missing / invalid arguments
// ============================================================================

TEST_F(CliMainIntegrationTest, NoArgumentsReportsMissingUrl) {
    auto r = run_cli({});
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "missing URL"));
    EXPECT_TRUE(contains(r.err, "Use --help"));
}

TEST_F(CliMainIntegrationTest, UnknownOptionIsNotTreatedAsUrl) {
    auto r = run_cli({"--definitely-not-a-known-option"});
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "missing URL"));
}

TEST_F(CliMainIntegrationTest, MissingInputFileFails) {
    auto r = run_cli({"-i", (work_dir_ / "no-such-urls.txt").string()});
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "cannot read URLs from"));
    EXPECT_TRUE(contains(r.err, "missing URL"));
}

TEST_F(CliMainIntegrationTest, OutputOptionRejectedForBatchDownload) {
    auto r = run_cli({"-o", "out.bin", kRefusedUrlA, kRefusedUrlB});
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "not supported for batch downloads"));
}

TEST_F(CliMainIntegrationTest, UnsupportedUrlSchemeFailsToAddTask) {
    auto r = run_cli({"falcon-unknown-scheme://example.invalid/file.bin"});
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "cannot add download tasks"));
}

// ============================================================================
// Config related subcommands
// ============================================================================

TEST_F(CliMainIntegrationTest, ShowConfigPathListsSearchPaths) {
    auto r = run_cli({"--show-config-path"});
    EXPECT_EQ(r.exit_code, 0);
    EXPECT_TRUE(contains(r.out, "Config search paths"));
    EXPECT_TRUE(contains(r.out, "Default config path:"));
    EXPECT_TRUE(contains(r.out, home_dir_.string()));
}

TEST_F(CliMainIntegrationTest, CreateDefaultConfigWritesFileUnderHome) {
    auto r = run_cli({"--create-default-config"});
    EXPECT_EQ(r.exit_code, 0);
    EXPECT_TRUE(contains(r.out, "Default config created at:"));

    const auto created = home_dir_ / ".config" / "falcon" / "config.json";
    EXPECT_TRUE(std::filesystem::exists(created));
}

TEST_F(CliMainIntegrationTest, CreateDefaultConfigFailsOnUnwritablePath) {
    auto r = run_cli({"--create-default-config", "-C", "/proc/falcon-it-readonly/config.json"});
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "Failed to create default config"));
}

// ============================================================================
// Download error paths (immediately-refused local addresses only)
// ============================================================================


TEST_F(CliMainIntegrationTest, SingleDownloadConnectionRefusedFails) {
    auto r = run_cli(fast_fail_args(out_dir_, kRefusedUrlA));
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_FALSE(r.timed_out);
    EXPECT_TRUE(contains(r.out, "Downloading:"));
    EXPECT_TRUE(contains(r.out, kRefusedUrlA));
    EXPECT_TRUE(contains(r.err, "FAIL"));
}

TEST_F(CliMainIntegrationTest, BatchDownloadConnectionRefusedFails) {
    auto args = fast_fail_args(out_dir_, kRefusedUrlA);
    args.push_back(kRefusedUrlB);
    args.push_back("-j");
    args.push_back("2");

    auto r = run_cli(args);
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.out, "Downloading 2 tasks"));
    EXPECT_TRUE(contains(r.out, "Waiting..."));
    // 每个失败任务在 stderr 打印 "FAIL <url>"，汇总 "N FAILED" 在 stdout
    EXPECT_TRUE(contains(r.err, "FAIL"));
    EXPECT_TRUE(contains(r.out, "2 FAILED"));
}

TEST_F(CliMainIntegrationTest, QuietModeSuppressesProgressOutput) {
    auto args = fast_fail_args(out_dir_, kRefusedUrlA);
    args.push_back("-q");

    auto r = run_cli(args);
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_FALSE(contains(r.out, "Downloading:"));
    EXPECT_TRUE(contains(r.err, "FAIL"));
}

TEST_F(CliMainIntegrationTest, InputFileUrlsAreUsedForDownload) {
    const auto url_file = work_dir_ / "urls.txt";
    {
        std::ofstream of(url_file);
        of << "# comment line\n";
        of << kRefusedUrlA << "\n";
        of << "\n";
        of << kRefusedUrlB << "\n";
    }

    auto args = fast_fail_prefix(out_dir_);
    args.push_back("-i");
    args.push_back(url_file.string());

    auto r = run_cli(args);
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.out, "Downloading 2 tasks"));
    // 每个失败任务在 stderr 打印 "FAIL <url>"，汇总 "N FAILED" 在 stdout
    EXPECT_TRUE(contains(r.err, "FAIL"));
    EXPECT_TRUE(contains(r.out, "2 FAILED"));
}

TEST_F(CliMainIntegrationTest, StdinInputUrlsAreUsedForDownload) {
    auto args = fast_fail_prefix(out_dir_);
    args.push_back("-i");
    args.push_back("-");

    auto r = run_cli(args, kDefaultTimeoutSeconds,
                     std::string("# note\n") + kRefusedUrlA + "\n\n");
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "FAIL"));
}

TEST_F(CliMainIntegrationTest, ExplicitConfigFileIsLoadedAndMerged) {
    const auto cfg = work_dir_ / "explicit-config.json";
    {
        std::ofstream of(cfg);
        of << "{\n";
        of << "  \"timeout_seconds\": 15,\n";
        of << "  \"max_retries\": 1,\n";
        of << "  \"max_connections\": 2,\n";
        of << "  \"user_agent\": \"FalconIt/1.0\",\n";
        of << "  \"verbose\": true,\n";
        of << "  \"verify_ssl\": true\n";
        of << "}\n";
    }

    auto args = fast_fail_args(out_dir_, kRefusedUrlA);
    args.push_back("-C");
    args.push_back(cfg.string());

    auto r = run_cli(args);
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "FAIL"));
}

TEST_F(CliMainIntegrationTest, ConfigFromHomeDirectoryIsUsed) {
    const auto cfg_dir = home_dir_ / ".config" / "falcon";
    std::filesystem::create_directories(cfg_dir);
    {
        std::ofstream of(cfg_dir / "config.json");
        of << "{\n";
        of << "  \"timeout_seconds\": 12,\n";
        of << "  \"user_agent\": \"HomeCfg/1.0\",\n";
        of << "  \"proxy\": \"\"\n";
        of << "}\n";
    }

    auto r = run_cli(fast_fail_args(out_dir_, kRefusedUrlA));
    EXPECT_EQ(r.exit_code, 1);
    EXPECT_TRUE(contains(r.err, "FAIL"));
}

// ============================================================================
// Success paths (loopback HTTP server serving a deterministic payload)
// ============================================================================


TEST_F(CliMainIntegrationTest, SingleSuccessDownloadReportsProgressAndFileInfo) {
    const std::string payload = make_payload(256 * 1024, 0x5A);
    SlowFileServer server(payload, 30);
    ASSERT_TRUE(server.start());

    auto args = fast_fail_prefix(out_dir_);
    args.push_back("-v");
    args.push_back("--file-allocation");
    args.push_back("trunc");
    args.push_back(server.url("/success-payload.bin"));

    auto r = run_cli(args);
    server.stop();

    EXPECT_FALSE(r.timed_out);
    EXPECT_EQ(r.exit_code, 0) << r.out << r.err;
    EXPECT_TRUE(contains(r.out, "Downloading:"));
    EXPECT_TRUE(contains(r.out, "OK [Task"));
    EXPECT_TRUE(contains(r.out, "FileInfo [Task"));
    EXPECT_TRUE(contains(r.out, "Size: 256.0 KB"));
    // 终态进度穿透节流，监听者必见 100%
    EXPECT_TRUE(contains(r.out, "100.0%"));
    EXPECT_FALSE(contains(r.err, "FAIL"));
    // 单任务全成功不打印 N OK 摘要行
    EXPECT_FALSE(contains(r.out, "FAILED"));
    EXPECT_TRUE(file_bytes_equals(out_dir_ / "success-payload.bin", payload));
}

TEST_F(CliMainIntegrationTest, BatchSuccessDownloadPrintsMultiTaskProgressAndSummary) {
    const std::string payload = make_payload(192 * 1024, 0xA5);
    SlowFileServer server(payload, 30);
    ASSERT_TRUE(server.start());

    auto args = fast_fail_prefix(out_dir_);
    args.push_back("-j");
    args.push_back("2");
    args.push_back(server.url("/multi-a.bin"));
    args.push_back(server.url("/multi-b.bin"));

    auto r = run_cli(args);
    server.stop();

    EXPECT_FALSE(r.timed_out);
    EXPECT_EQ(r.exit_code, 0) << r.out << r.err;
    EXPECT_TRUE(contains(r.out, "Downloading 2 tasks"));
    EXPECT_TRUE(contains(r.out, "Waiting..."));
    EXPECT_TRUE(contains(r.out, "2 OK"));
    EXPECT_TRUE(file_bytes_equals(out_dir_ / "multi-a.bin", payload));
    EXPECT_TRUE(file_bytes_equals(out_dir_ / "multi-b.bin", payload));
}


} // namespace

#endif  // !defined(_WIN32)
