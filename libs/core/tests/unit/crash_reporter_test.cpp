#include <gtest/gtest.h>

#include <falcon/crash_reporter.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <csignal>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifndef FALCON_CRASH_PROBE_PATH
#define FALCON_CRASH_PROBE_PATH ""
#endif
#ifndef FALCON_CRASH_HANDLER_PATH
#define FALCON_CRASH_HANDLER_PATH ""
#endif

namespace {

namespace fs = std::filesystem;

std::vector<fs::path> dumps_in(const fs::path& dir) {
    std::vector<fs::path> dumps;
    if (!fs::is_directory(dir)) return dumps;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (!entry.is_regular_file()) continue;
        const auto extension = entry.path().extension();
        if (extension == ".dmp" || extension == ".json") {
            dumps.push_back(entry.path());
        }
    }
    return dumps;
}

}  // namespace

TEST(CrashReporterTest, MissingHandlerDoesNotBlockStartup) {
    std::string error;
    falcon::CrashReporterConfig config;
    config.handler_path = fs::temp_directory_path() / "falcon-missing-handler.exe";
    config.report_directory = fs::temp_directory_path() / "falcon-missing-handler-reports";
    config.process_name = "missing-handler-probe";
#ifdef _WIN32
    EXPECT_FALSE(falcon::install_crash_reporter(config, &error));
    EXPECT_FALSE(error.empty());
#else
    // POSIX reports are written in-process, so an external handler is not
    // required and a missing handler path must still allow startup.
    EXPECT_TRUE(falcon::install_crash_reporter(config, &error));
#endif
    falcon::shutdown_crash_reporter();
}

TEST(CrashReporterTest, SeparateHandlerWritesLocalDump) {
#ifdef _WIN32
    const fs::path probe = fs::path(FALCON_CRASH_PROBE_PATH).make_preferred();
    const fs::path handler = fs::path(FALCON_CRASH_HANDLER_PATH).make_preferred();
    ASSERT_TRUE(fs::exists(probe)) << probe;
    ASSERT_TRUE(fs::exists(handler)) << handler;

    const std::string process_names[] = {"falcon-desktop-test", "falcon-daemon-test"};
    for (const std::string& process_name : process_names) {
        const auto unique_id =
            std::chrono::steady_clock::now().time_since_epoch().count();
        const auto dir = (fs::temp_directory_path() /
            ("falcon-crash-reporter-test-" + process_name + "-" +
             std::to_string(unique_id))).make_preferred();
        std::error_code ec;
        fs::remove_all(dir, ec);

        std::wstring command = L"\"" + probe.wstring() + L"\" --dir \"" +
                               dir.wstring() + L"\" --handler \"" + handler.wstring() +
                               L"\" --process " +
                               std::wstring(process_name.begin(), process_name.end());
        STARTUPINFOW startup{};
        PROCESS_INFORMATION process{};
        startup.cb = sizeof(startup);
        ASSERT_TRUE(::CreateProcessW(probe.c_str(), command.data(), nullptr, nullptr,
                                     FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                                     &startup, &process));
        ::WaitForSingleObject(process.hProcess, 10000);
        ::CloseHandle(process.hThread);
        ::CloseHandle(process.hProcess);

        for (int i = 0; i < 50; ++i) {
            if (!dumps_in(dir).empty()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        const auto dumps = dumps_in(dir);
        ASSERT_EQ(dumps.size(), 1u) << process_name;
        std::ifstream dump(dumps.front(), std::ios::binary);
        ASSERT_TRUE(dump.good()) << dumps.front();
        char magic[4] = {};
        dump.read(magic, sizeof(magic));
        EXPECT_EQ(std::string(magic, sizeof(magic)), "MDMP") << dumps.front();
        dump.seekg(0, std::ios::end);
        EXPECT_GT(dump.tellg(), static_cast<std::streamoff>(sizeof(magic)));

        fs::remove_all(dir, ec);
    }
#else
    const fs::path probe = fs::path(FALCON_CRASH_PROBE_PATH).make_preferred();
    ASSERT_TRUE(fs::exists(probe)) << probe;

    const std::string process_names[] = {"falcon-desktop-test", "falcon-daemon-test"};
    for (const std::string& process_name : process_names) {
        const auto unique_id =
            std::chrono::steady_clock::now().time_since_epoch().count();
        const auto dir = fs::temp_directory_path() /
            ("falcon-crash-reporter-test-" + process_name + "-" +
             std::to_string(unique_id));
        std::error_code ec;
        fs::remove_all(dir, ec);

        const pid_t child = ::fork();
        if (child == 0) {
            ::execl(probe.c_str(), probe.c_str(), "--dir", dir.c_str(),
                    "--process", process_name.c_str(), nullptr);
            ::_exit(127);
        }
        ASSERT_GT(child, 0);
        int status = 0;
        ASSERT_EQ(::waitpid(child, &status, 0), child);
        ASSERT_TRUE(WIFEXITED(status));
        EXPECT_GE(WEXITSTATUS(status), 128);

        for (int i = 0; i < 50; ++i) {
            if (!dumps_in(dir).empty()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        const auto reports = dumps_in(dir);
        ASSERT_EQ(reports.size(), 1u) << process_name;

        std::ifstream report(reports.front());
        ASSERT_TRUE(report.good());
        std::ostringstream body;
        body << report.rdbuf();
        const std::string text = body.str();
        EXPECT_NE(text.find("\"schema\": \"falcon-posix-crash/1\""), std::string::npos);
        EXPECT_NE(text.find("\"process\": \"" + process_name + "\""), std::string::npos);
        EXPECT_NE(text.find("\"signal_name\": \"SIGABRT\""), std::string::npos);
        EXPECT_NE(text.find("\"frames\": [\"0x"), std::string::npos);

        struct stat info {};
        ASSERT_EQ(::stat(dir.c_str(), &info), 0);
        EXPECT_EQ(info.st_mode & 0777, 0700);
        ASSERT_EQ(::stat(reports.front().c_str(), &info), 0);
        EXPECT_EQ(info.st_mode & 0777, 0600);

        fs::remove_all(dir, ec);
    }
#endif
}

TEST(CrashReporterTest, CleanupAppliesRetentionAndCapacity) {
    const auto dir = fs::temp_directory_path() /
        ("falcon-crash-cleanup-test-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    ASSERT_TRUE(fs::is_directory(dir));

    const auto old_report = dir / "falcon-old.json";
    const auto fresh_report = dir / "falcon-fresh.json";
    const auto large_report = dir / "falcon-large.json";
    const auto unrelated = dir / "notes.json";
    const std::string schema = "{\n  \"schema\": \"falcon-posix-crash/1\"\n}\n";
    {
        std::ofstream out(old_report);
        out << schema;
    }
    {
        std::ofstream out(fresh_report);
        out << schema;
    }
    {
        std::ofstream out(large_report);
        out << schema << std::string(1024 * 1024 + 16, 'x');
    }
    {
        std::ofstream out(unrelated);
        out << "{\"notes\": true}\n";
    }

    const auto now = fs::last_write_time(fresh_report);
    fs::last_write_time(old_report, now - std::chrono::hours(24 * 10), ec);
    ASSERT_FALSE(ec);
    fs::last_write_time(large_report, now - std::chrono::hours(1), ec);
    ASSERT_FALSE(ec);

    std::string error;
    ASSERT_TRUE(falcon::cleanup_crash_reports(dir, 1, 1, &error)) << error;
    EXPECT_FALSE(fs::exists(old_report));
    EXPECT_FALSE(fs::exists(large_report));
    EXPECT_TRUE(fs::exists(fresh_report));
    EXPECT_TRUE(fs::exists(unrelated));

    fs::remove_all(dir, ec);
}

#if defined(__linux__)
TEST(CrashReporterTest, CleanupReportsStaleAndTrimRemovalFailures) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        ("falcon-crash-cleanup-denied-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::create_directories(dir, ec);
    ASSERT_FALSE(ec);
    const auto stale = dir / "falcon-stale.json";
    const auto large = dir / "falcon-large.json";
    const std::string schema = "{\n  \"schema\": \"falcon-posix-crash/1\"\n}\n";
    {
        std::ofstream out(stale);
        out << schema;
    }
    {
        std::ofstream out(large);
        out << schema << std::string(1024 * 1024 + 16, 'x');
    }
    const auto now = fs::last_write_time(large);
    fs::last_write_time(stale, now - std::chrono::hours(24 * 10), ec);
    ASSERT_FALSE(ec);

    fs::permissions(dir, fs::perms::owner_read | fs::perms::owner_exec,
                    fs::perm_options::replace, ec);
    ASSERT_FALSE(ec);
    {
        std::ofstream probe(dir / "probe");
        if (probe.good()) {
            fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ec);
            fs::remove_all(dir, ec);
            GTEST_SKIP() << "Current user bypasses directory permission denial";
        }
    }

    std::string error;
    EXPECT_FALSE(falcon::cleanup_crash_reports(dir, 1, 0, &error));
    EXPECT_NE(error.find("cannot remove stale crash report"), std::string::npos);

    EXPECT_FALSE(falcon::cleanup_crash_reports(dir, 0, 1, &error));
    EXPECT_NE(error.find("cannot trim crash report"), std::string::npos);

    fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ec);
    fs::remove_all(dir, ec);
}
#endif

TEST(CrashReporterTest, CleanupRejectsNonDirectoryAndIgnoresNonCrashFiles) {
    const auto base = fs::temp_directory_path() /
        ("falcon-crash-cleanup-edges-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::create_directories(base, ec);
    ASSERT_TRUE(fs::is_directory(base));

    const auto regular = base / "notes.txt";
    {
        std::ofstream out(regular);
        out << "not a report\n";
    }
    std::string error;
    EXPECT_FALSE(falcon::cleanup_crash_reports(regular, 1, 1, &error));
    EXPECT_NE(error.find("not a directory"), std::string::npos);

    // These names are deliberately excluded from retention cleanup.
    const auto stall = base / "stall-summary.json";
    const auto exported = base / "exported-report.json";
    const auto unrelated = base / "unrelated.json";
    const auto empty = base / "empty.json";
    const auto dump = base / "sample.dmp";
    for (const auto& path : {stall, exported, unrelated, empty, dump}) {
        std::ofstream out(path, std::ios::binary);
        if (path == unrelated) out << "{\"notes\": true}\n";
        else if (path != empty) out << "{\"schema\": \"falcon-posix-crash/1\"}\n";
    }
    ASSERT_TRUE(falcon::cleanup_crash_reports(base, 1, 1, &error)) << error;
    EXPECT_TRUE(fs::exists(stall));
    EXPECT_TRUE(fs::exists(exported));
    EXPECT_TRUE(fs::exists(unrelated));
    EXPECT_TRUE(fs::exists(empty));
    EXPECT_TRUE(fs::exists(dump));

    fs::remove_all(base, ec);
}

#if !defined(_WIN32) && FALCON_FAILURE_INJECTION
TEST(CrashReporterTest, PosixReportSerializerSanitizesNameAndWritesFrames) {
    const auto dir = fs::temp_directory_path() /
        ("falcon-posix-report-test-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(dir, ec);

    falcon::CrashReporterConfig config;
    config.report_directory = dir;
    config.process_name = "falcon/probe:name";
    std::string error;
    ASSERT_TRUE(falcon::install_crash_reporter(config, &error)) << error;

    // Report filenames include a second-resolution timestamp and pid; use
    // distinct sanitized process names so every report is deterministic.
    const int signals[] = {SIGABRT, SIGSEGV, SIGILL, SIGFPE, SIGBUS, 99};
    const char* names[] = {"falcon/probe:name", "falcon/second:name",
                           "falcon/third:name", "falcon/fourth:name",
                           "falcon/fifth:name", "falcon/sixth:name"};
    for (std::size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) {
        if (i > 0) {
            falcon::shutdown_crash_reporter();
            config.process_name = names[i];
            ASSERT_TRUE(falcon::install_crash_reporter(config, &error)) << error;
        }
        falcon::detail::write_posix_crash_report_for_test(signals[i]);
    }

    const std::string expected_processes[] = {
        "falcon_probe_name", "falcon_second_name", "falcon_third_name",
        "falcon_fourth_name", "falcon_fifth_name", "falcon_sixth_name",
    };
    const std::string expected_signals[] = {
        "SIGABRT", "SIGSEGV", "SIGILL", "SIGFPE", "SIGBUS", "UNKNOWN",
    };
    constexpr std::size_t kExpected = sizeof(signals) / sizeof(signals[0]);
    bool seen_process[kExpected] = {};
    bool seen_signal[kExpected] = {};

    const auto reports = dumps_in(dir);
    ASSERT_EQ(reports.size(), kExpected);
    for (const auto& report : reports) {
        std::ifstream input(report);
        ASSERT_TRUE(input.good());
        std::ostringstream body;
        body << input.rdbuf();
        const std::string text = body.str();
        EXPECT_NE(text.find("\"schema\": \"falcon-posix-crash/1\""), std::string::npos);
        EXPECT_NE(text.find("\"frames\": [\"0x"), std::string::npos);
        bool matched_process = false;
        for (std::size_t i = 0; i < kExpected; ++i) {
            if (text.find("\"process\": \"" + expected_processes[i] + "\"") !=
                std::string::npos) {
                matched_process = true;
                seen_process[i] = true;
            }
        }
        EXPECT_TRUE(matched_process) << text;
        bool matched_signal = false;
        for (std::size_t i = 0; i < kExpected; ++i) {
            if (text.find("\"signal_name\": \"" + expected_signals[i] + "\"") !=
                std::string::npos) {
                matched_signal = true;
                seen_signal[i] = true;
            }
        }
        EXPECT_TRUE(matched_signal) << text;
        struct stat info {};
        ASSERT_EQ(::stat(report.c_str(), &info), 0);
        EXPECT_EQ(info.st_mode & 0777, 0600);
    }
    for (std::size_t i = 0; i < kExpected; ++i) {
        EXPECT_TRUE(seen_process[i]) << expected_processes[i];
        EXPECT_TRUE(seen_signal[i]) << expected_signals[i];
    }
    falcon::shutdown_crash_reporter();
    fs::remove_all(dir, ec);
}

TEST(CrashReporterTest, PosixInstallRejectsEmptyProcessName) {
    const auto dir = fs::temp_directory_path() /
        ("falcon-posix-empty-name-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    falcon::CrashReporterConfig config;
    config.report_directory = dir;
    config.process_name.clear();
    std::string error;
    EXPECT_FALSE(falcon::install_crash_reporter(config, &error));
    EXPECT_NE(error.find("process name is empty"), std::string::npos);
    falcon::shutdown_crash_reporter();
    std::error_code ec;
    fs::remove_all(dir, ec);
}

TEST(CrashReporterTest, PosixInstallRejectsUnusableReportDirectory) {
    const auto blocker = fs::temp_directory_path() /
        ("falcon-posix-file-dir-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    {
        std::ofstream out(blocker, std::ios::binary);
        out << "occupy";
    }
    falcon::CrashReporterConfig config;
    config.report_directory = blocker;
    config.process_name = "falcon-blocked";
    std::string error;
    EXPECT_FALSE(falcon::install_crash_reporter(config, &error));
    EXPECT_NE(error.find("cannot create crash report directory"), std::string::npos);
    falcon::shutdown_crash_reporter();
    std::error_code ec;
    fs::remove(blocker, ec);
}

TEST(CrashReporterTest, PosixSignalHandlerWritesReportAndExits) {
    const auto dir = fs::temp_directory_path() /
        ("falcon-posix-signal-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const pid_t pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        falcon::CrashReporterConfig config;
        config.report_directory = dir;
        config.process_name = "falcon-signal";
        std::string error;
        if (!falcon::install_crash_reporter(config, &error)) ::_exit(90);
        std::raise(SIGABRT);
        ::_exit(91);
    }
    int status = 0;
    ASSERT_EQ(::waitpid(pid, &status, 0), pid);
    ASSERT_TRUE(WIFSIGNALED(status) || WIFEXITED(status));
    if (WIFSIGNALED(status)) EXPECT_EQ(WTERMSIG(status), SIGABRT);
    if (WIFEXITED(status)) EXPECT_EQ(WEXITSTATUS(status), 128 + SIGABRT);

    const auto reports = dumps_in(dir);
    ASSERT_EQ(reports.size(), 1u);
    std::ifstream input(reports.front());
    ASSERT_TRUE(input.good());
    std::ostringstream body;
    body << input.rdbuf();
    EXPECT_NE(body.str().find("\"signal_name\": \"SIGABRT\""), std::string::npos);
    std::error_code ec;
    fs::remove_all(dir, ec);
}
#endif

#if defined(_WIN32) && FALCON_FAILURE_INJECTION
TEST(CrashReporterTest, WindowsMinidumpRequestAndExceptionFilterDoNotCrashProcess) {
    const fs::path handler = fs::path(FALCON_CRASH_HANDLER_PATH).make_preferred();
    if (!fs::exists(handler)) GTEST_SKIP() << "Crash handler binary is unavailable";

    const auto dir = fs::temp_directory_path() /
        ("falcon-crash-hook-test-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    falcon::CrashReporterConfig config;
    config.handler_path = handler;
    config.report_directory = dir;
    config.process_name = "hook-probe";

    std::string error;
    ASSERT_TRUE(falcon::install_crash_reporter(config, &error)) << error;
    falcon::detail::crash_exception_filter_for_test();
    falcon::detail::request_minidump_for_test(/*use_missing_handler=*/true);
    falcon::detail::request_minidump_for_test();
    falcon::shutdown_crash_reporter();

    const auto dumps = dumps_in(dir);
    ASSERT_FALSE(dumps.empty());
    EXPECT_EQ(dumps.front().extension(), ".dmp");
    fs::remove_all(dir, ec);
}
#endif
