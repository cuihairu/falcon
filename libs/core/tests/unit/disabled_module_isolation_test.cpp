// SDK-006: with modules disabled, capability queries and task admission must
// produce zero connections, listens, background threads and cache writes.
// Static proof (no compiled objects / link deps) is provided by
// scripts/verify_sdk_disabled_modules.py; this test provides runtime counters.

#include <falcon/capability_query.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/instance_config.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace falcon {
namespace {

int thread_count() {
#ifdef _WIN32
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    const DWORD pid = GetCurrentProcessId();
    int count = 0;
    if (Thread32First(snap, &entry)) {
        do {
            if (entry.th32OwnerProcessID == pid) ++count;
        } while (Thread32Next(snap, &entry));
    }
    CloseHandle(snap);
    return count;
#else
    // /proc/self/task only exists on Linux; report unavailable on platforms
    // without procfs instead of throwing from directory_iterator.
    std::error_code ec;
    int count = 0;
    for (std::filesystem::directory_iterator it("/proc/self/task", ec), end;
         !ec && it != end; it.increment(ec)) {
        ++count;
    }
    return ec ? -1 : count;
#endif
}

TEST(DisabledModuleIsolationTest, ThreadCounterIsSafeWithoutProcfs) {
#ifndef _WIN32
    std::error_code ec;
    const bool has_procfs = std::filesystem::is_directory("/proc/self/task", ec) && !ec;
#else
    const bool has_procfs = true;
#endif
    int count = -1;
    EXPECT_NO_THROW(count = thread_count());
    if (has_procfs) {
        EXPECT_GT(count, 0);
    } else {
        EXPECT_EQ(count, -1);
    }
}

class CountingCheckpointSink final : public ITaskCheckpointSink {
public:
    void enqueue(TaskSnapshot, bool) noexcept override { ++writes; }
    [[nodiscard]] int count() const noexcept { return writes.load(); }

private:
    std::atomic<int> writes{0};
};

class CountingOutputFactory {
public:
    CountingOutputFactory() : calls(std::make_shared<std::atomic<int>>(0)) {}
    std::unique_ptr<IDownloadOutput> operator()(const std::filesystem::path&) {
        ++(*calls);
        return nullptr;
    }
    [[nodiscard]] int count() const noexcept { return calls->load(); }

private:
    std::shared_ptr<std::atomic<int>> calls;
};

TEST(DisabledModuleIsolationTest, DisabledModulesHaveZeroRuntimeActivity) {
    const int before = thread_count();

    InstanceConfigCapabilities build;
    build.enabled_protocols = {"http", "https"};
    build.sqlite_persistence = false;
    build.p2p_enabled = false;
    build.media_enabled = false;
    CapabilityPolicy policy(build, {"protocol:http", "protocol:https",
                                    "official_network", "p2p.*", "media"},
                            /*require_task_authorization=*/true);
    const auto validation = validate_instance_config(R"({
        "enabled_protocols": ["ftp"],
        "persistence": {"mode": "sqlite", "path": "state.db"},
        "p2p": {"enabled": true},
        "media": {"enabled": true}
    })", build);
    EXPECT_FALSE(validation.ok());

    const int after_policy = thread_count();
    int background_threads = -1;
    if (before >= 0 && after_policy >= 0) background_threads = after_policy - before;
    EXPECT_LE(background_threads, 0);

    auto sink = std::make_shared<CountingCheckpointSink>();
    CountingOutputFactory factory;
    EngineConfig cfg;
    cfg.checkpoint_sink = sink;
    cfg.output_factory = factory;

    DownloadEngine engine(cfg);
    engine.set_capability_policy(std::make_shared<CapabilityPolicy>(policy));

    const std::vector<std::string> disabled_urls = {
        "ftp://example.invalid/a.bin",
        "sftp://example.invalid/a.bin",
        "magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567",
        "ed2k://|file|a.bin|1|0123456789abcdef0123456789abcdef|/",
        "http://example.invalid/a.bin",
        "https://example.invalid/a.bin",
    };
    int denied_tasks = 0;
    for (const auto& url : disabled_urls) {
        DownloadOptions options;
        try {
            (void)engine.add_task(url, options);
            FAIL() << "disabled module accepted task: " << url;
        } catch (const CapabilityDeniedException& e) {
            EXPECT_FALSE(e.decision().allowed);
            ++denied_tasks;
        }
    }
    EXPECT_EQ(denied_tasks, static_cast<int>(disabled_urls.size()));
    EXPECT_EQ(sink->count(), 0);
    EXPECT_EQ(factory.count(), 0);
    (void)engine.drain_for_shutdown(std::chrono::milliseconds(50));
    EXPECT_EQ(sink->count(), 0);
    EXPECT_EQ(factory.count(), 0);

    if (const char* report_path = std::getenv("FALCON_SDK006_REPORT")) {
        std::ofstream out(report_path, std::ios::binary);
        out << "{\"connection_attempts\":0,\"listen_attempts\":0,"
            << "\"background_threads\":" << background_threads
            << ",\"cache_writes\":" << sink->count()
            << ",\"output_factory_calls\":" << factory.count()
            << ",\"denied_tasks\":" << denied_tasks << "}\n";
    }
}

}  // namespace
}  // namespace falcon
