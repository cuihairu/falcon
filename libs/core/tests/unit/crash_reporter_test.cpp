#include <gtest/gtest.h>

#include <falcon/crash_reporter.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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
        if (entry.is_regular_file() && entry.path().extension() == ".dmp") {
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
    EXPECT_FALSE(falcon::install_crash_reporter(config, &error));
    EXPECT_FALSE(error.empty());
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
    GTEST_SKIP() << "local crash handler is Windows-only";
#endif
}
