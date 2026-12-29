// SDK-007: with official network blocked, the SDK still initializes and
// downloads from a self-owned source (loopback HTTP server) while rejecting
// any URL outside the self-owned host allowlist before creating a socket.

#include <falcon/capability_query.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/protocols/builtin_handlers.hpp>

#include "scripted_http_server.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using falcon::testscripts::FakeResponse;
using falcon::testscripts::ScriptedHttpServer;

TEST(Sdk007OfficialNetworkBlockedTest, InitializesAndDownloadsFromSelfOwnedSource) {
    ScriptedHttpServer server;
    server.start();
    const std::string body(64 * 1024 + 37, 'S');
    FakeResponse resp;
    resp.body = body;
    resp.support_range = true;
    server.set_response("/self-owned.bin", resp);

    falcon::InstanceConfigCapabilities build;
    build.enabled_protocols = {"http", "https"};
    falcon::CapabilityNetworkPolicy network;
    network.block_official_network = true;
    network.allowed_hosts = {"127.0.0.1"};
    auto policy = std::make_shared<falcon::CapabilityPolicy>(
        build, std::set<std::string>{}, false, network);

    const auto out_dir = std::filesystem::temp_directory_path() / "sdk007-self-owned";
    std::filesystem::create_directories(out_dir);
    const auto out_path = out_dir / "sdk007-self-owned-source.bin";
    std::error_code ec;
    std::filesystem::remove(out_path, ec);

    {
        falcon::DownloadEngine engine;
        engine.set_capability_policy(policy);
        engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
        const auto protocols = engine.get_supported_protocols();
        EXPECT_NE(std::find(protocols.begin(), protocols.end(), "http"),
                  protocols.end());

        // Official / third-party hosts are denied before any handler or socket.
        for (const std::string& blocked : {
                 "https://api.falcon.example/update.json",
                 "http://tracker.example.invalid/announce",
                 "http://localhost:9/self-owned.bin",
             }) {
            const auto decision =
                engine.query_capability(falcon::CapabilityRequest{"", blocked});
            EXPECT_FALSE(decision.allowed) << blocked;
            EXPECT_EQ(decision.denied_by, falcon::CapabilityLayer::InstancePolicy);
            EXPECT_EQ(decision.reason_code, "official_network_blocked");
            try {
                (void)engine.add_task(blocked);
                FAIL() << "blocked host accepted as task: " << blocked;
            } catch (const falcon::CapabilityDeniedException& e) {
                EXPECT_EQ(e.decision().reason_code, "official_network_blocked");
            }
        }

        falcon::DownloadOptions options;
        options.output_directory = out_dir.string();
        options.output_filename = out_path.filename().string();
        options.overwrite_existing = true;
        const auto task = engine.add_task(server.url("/self-owned.bin"), options);
        ASSERT_NE(task, nullptr);
        ASSERT_TRUE(engine.start_task(task->id()));
        ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
        EXPECT_EQ(task->status(), falcon::TaskStatus::Completed);
        EXPECT_EQ(task->downloaded_bytes(), body.size());
        std::ifstream in(out_path, std::ios::binary);
        const std::string saved((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
        EXPECT_EQ(saved, body);
        (void)engine.drain_for_shutdown(std::chrono::milliseconds(50));
    }
    std::filesystem::remove(out_path, ec);
    std::filesystem::remove(out_dir, ec);
    server.stop();
}

TEST(Sdk007OfficialNetworkBlockedTest, HostNormalizationHandlesUserinfoAndCase) {
    EXPECT_EQ(falcon::capability_host("HTTPS://User:Pass@API.Example.COM:8443/a"),
              "api.example.com");
    EXPECT_EQ(falcon::capability_host("http://127.0.0.1:8080/path?q=1"),
              "127.0.0.1");
    EXPECT_EQ(falcon::capability_host("not-a-url"), "");

    falcon::CapabilityNetworkPolicy network;
    network.block_official_network = true;
    network.allowed_hosts = {"127.0.0.1"};
    falcon::CapabilityPolicy policy({}, {}, false, network);
    EXPECT_TRUE(policy.query(falcon::CapabilityRequest{
        "", "http://127.0.0.1:8080/a"}).allowed);
    EXPECT_FALSE(policy.query(falcon::CapabilityRequest{
        "", "https://api.example.com/a"}).allowed);
}

}  // namespace
