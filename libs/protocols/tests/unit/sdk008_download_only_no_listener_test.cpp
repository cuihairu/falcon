// SDK-008: separate discovery / download / announce / upload switches;
// download-only must not open any listening socket while downloading from a
// self-owned HTTP source.

#include <falcon/download_engine.hpp>
#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/session_roles.hpp>

#include "scripted_http_server.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <iphlpapi.h>
#include <process.h>
#define FALCON_SDK008_TEST_PID _getpid()
#else
#include <dirent.h>
#include <unistd.h>
#include <cstdio>
#define FALCON_SDK008_TEST_PID getpid()
#endif

namespace {

using falcon::testscripts::FakeResponse;
using falcon::testscripts::ScriptedHttpServer;

using ListeningEndpoints = std::set<std::string>;

#ifdef _WIN32
// Compare listening endpoints rather than raw row counts: Windows can report
// duplicate or transient listener rows for the same PID under parallel load.
ListeningEndpoints listening_endpoints_for_current_pid() {
    const DWORD pid = GetCurrentProcessId();
    ListeningEndpoints endpoints;
    DWORD size = 0;
    if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET,
                            TCP_TABLE_OWNER_PID_LISTENER, 0) == ERROR_INSUFFICIENT_BUFFER) {
        std::vector<unsigned char> buf(size);
        auto* table = reinterpret_cast<MIB_TCPTABLE_OWNER_PID*>(buf.data());
        if (GetExtendedTcpTable(table, &size, FALSE, AF_INET,
                                TCP_TABLE_OWNER_PID_LISTENER, 0) == NO_ERROR) {
            for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                if (table->table[i].dwOwningPid == pid &&
                    table->table[i].dwState == MIB_TCP_STATE_LISTEN) {
                    std::ostringstream name;
                    name << "v4:" << table->table[i].dwLocalAddr << ":"
                         << ntohs(static_cast<u_short>(table->table[i].dwLocalPort));
                    endpoints.insert(name.str());
                }
            }
        }
    }
    size = 0;
    if (GetExtendedTcpTable(nullptr, &size, FALSE, AF_INET6,
                            TCP_TABLE_OWNER_PID_LISTENER, 0) == ERROR_INSUFFICIENT_BUFFER) {
        std::vector<unsigned char> buf(size);
        auto* table = reinterpret_cast<MIB_TCP6TABLE_OWNER_PID*>(buf.data());
        if (GetExtendedTcpTable(table, &size, FALSE, AF_INET6,
                                TCP_TABLE_OWNER_PID_LISTENER, 0) == NO_ERROR) {
            for (DWORD i = 0; i < table->dwNumEntries; ++i) {
                if (table->table[i].dwOwningPid == pid &&
                    table->table[i].dwState == MIB_TCP_STATE_LISTEN) {
                    std::ostringstream name;
                    name << "v6:" << ntohs(static_cast<u_short>(table->table[i].dwLocalPort));
                    for (unsigned int j = 0; j < 16; ++j) {
                        name << ':' << static_cast<unsigned int>(table->table[i].ucLocalAddr[j]);
                    }
                    endpoints.insert(name.str());
                }
            }
        }
    }
    return endpoints;
}
#else
// Key Linux listeners by socket inode so duplicate table rows cannot be
// mistaken for additional listening sockets.
ListeningEndpoints listening_endpoints_for_current_pid() {
    std::set<std::string> inodes;
    if (DIR* dir = opendir("/proc/self/fd")) {
        while (dirent* e = readdir(dir)) {
            const std::string path = "/proc/self/fd/" + std::string(e->d_name);
            char target[256];
            const ssize_t n = readlink(path.c_str(), target, sizeof(target) - 1);
            if (n > 0) {
                target[n] = '\0';
                const std::string s(target);
                const auto p = s.find("socket:[");
                if (p != std::string::npos) {
                    const auto end = s.find(']', p);
                    if (end != std::string::npos) inodes.insert(s.substr(p + 8, end - p - 8));
                }
            }
        }
        closedir(dir);
    }
    ListeningEndpoints endpoints;
    for (const char* file : {"/proc/net/tcp", "/proc/net/tcp6"}) {
        if (FILE* fp = std::fopen(file, "r")) {
            char line[512];
            while (std::fgets(line, sizeof(line), fp)) {
                std::string row(line);
                if (row.find(" 0A ") == std::string::npos) continue;
                // /proc/net/tcp columns: sl local rem st tx:rx tr:tm retrnsmt
                // uid timeout inode ... The inode is the 10th token.
                std::istringstream fields(row);
                std::string token;
                std::string local_address;
                std::string inode;
                for (int column = 0; column < 10 && (fields >> token); ++column) {
                    if (column == 1) local_address = token;
                    if (column == 9) inode = token;
                }
                // /proc/net/tcp also carries mutable ref counts, queues and timers.
                // Key by socket inode and local address so unrelated counter churn
                // cannot be mistaken for a newly opened listening socket.
                if (!inode.empty() && inodes.count(inode) > 0u) {
                    endpoints.insert(inode + " " + local_address);
                }
            }
            std::fclose(fp);
        }
    }
    return endpoints;
}
#endif

TEST(Sdk008DownloadOnlyTest, DownloadingWithOnlyDownloadRoleOpensNoListener) {
    ScriptedHttpServer server;
    server.start();
    const std::string body(8 * 1024 + 19, 'D');
    FakeResponse resp;
    resp.body = body;
    resp.support_range = true;
    server.set_response("/download-only.bin", resp);

    falcon::InstanceConfigCapabilities build;
    build.enabled_protocols = {"http", "https"};
    build.p2p_enabled = true;
    const falcon::SessionRoles roles{false, true, false, false};
    EXPECT_FALSE(falcon::session_role_listening_required(roles));
    EXPECT_TRUE(falcon::validate_session_roles(roles, build).ok());
    auto policy = falcon::make_session_role_policy(roles, build);

    const auto before = listening_endpoints_for_current_pid();
    const auto out_dir = std::filesystem::temp_directory_path() /
                         ("sdk008-download-only-" +
                          std::to_string(static_cast<unsigned long long>(
                              FALCON_SDK008_TEST_PID)));
    std::filesystem::create_directories(out_dir);
    const auto out_path = out_dir / "download-only.bin";
    std::error_code ec;
    std::filesystem::remove(out_path, ec);

    {
        falcon::DownloadEngine engine;
        engine.set_capability_policy(policy);
        engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
        for (auto role : {falcon::SessionRole::Discovery,
                          falcon::SessionRole::Announce,
                          falcon::SessionRole::Upload}) {
            const auto decision = engine.query_capability(
                falcon::CapabilityRequest{falcon::session_role_capability(role)});
            EXPECT_FALSE(decision.allowed);
            EXPECT_EQ(decision.reason_code, "policy_disabled");
        }

        falcon::DownloadOptions options;
        options.output_directory = out_dir.string();
        options.output_filename = out_path.filename().string();
        options.overwrite_existing = true;
        const auto task = engine.add_task(server.url("/download-only.bin"), options);
        ASSERT_NE(task, nullptr);
        ASSERT_TRUE(engine.start_task(task->id()));
        ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
        EXPECT_EQ(task->status(), falcon::TaskStatus::Completed);
        EXPECT_EQ(task->downloaded_bytes(), body.size());
        std::ifstream in(out_path, std::ios::binary);
        const std::string saved((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
        EXPECT_EQ(saved, body);
        const auto after = listening_endpoints_for_current_pid();
        if (after != before) {
            std::fprintf(stderr, "SDK-008 listener endpoints before=%zu after=%zu\n",
                         before.size(), after.size());
            for (const auto& endpoint : before) {
                std::fprintf(stderr, "  before: %s\n", endpoint.c_str());
            }
            for (const auto& endpoint : after) {
                std::fprintf(stderr, "  after: %s\n", endpoint.c_str());
            }
        }
        EXPECT_EQ(after, before) << "download-only instance opened a listening socket";
        (void)engine.drain_for_shutdown(std::chrono::milliseconds(50));
    }
    EXPECT_EQ(listening_endpoints_for_current_pid(), before);
    std::filesystem::remove(out_path, ec);
    std::filesystem::remove(out_dir, ec);
    server.stop();
}

}  // namespace
