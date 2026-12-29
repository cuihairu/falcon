/**
 * @file provider_isolation_test.cpp
 * @brief PLUGCAT-009 out-of-process provider host and sandbox matrix tests
 */
#include <falcon/provider_isolation.hpp>

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::string child_executable() {
#if defined(_WIN32)
    char* buffer = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&buffer, &size, "FALCON_IPC_CHILD_EXE") == 0 && buffer != nullptr) {
        std::string value(buffer);
        std::free(buffer);
        return value;
    }
    return {};
#else
    const char* env = std::getenv("FALCON_IPC_CHILD_EXE");
    return env ? std::string(env) : std::string();
#endif
}

falcon::ProviderIpcPolicy test_policy(const std::string& root) {
    falcon::ProviderIpcPolicy policy;
    policy.allowed_file_roots = {root};
    policy.allowed_network_hosts = {"allowed.example"};
    policy.max_frame_bytes = 4096u;
    policy.timeout_ms = 1200u;
    policy.max_restarts = 2u;
    policy.max_in_flight = 1u;
    return policy;
}

} // namespace

TEST(ProviderIsolationTest, FrameCodecRoundTripAndCorruptionRejected) {
    const std::string payload = "PLUGCAT-009 framed payload";
    const std::string frame = falcon::encode_ipc_frame(1u, falcon::kIpcPong, 7u, payload);
    EXPECT_EQ(frame.size(), 20u + payload.size());

    std::uint16_t version = 0;
    std::uint8_t kind = 0;
    std::uint32_t sequence = 0;
    std::string decoded;
    ASSERT_TRUE(falcon::decode_ipc_frame(frame, version, kind, sequence, decoded));
    EXPECT_EQ(version, 1u);
    EXPECT_EQ(kind, falcon::kIpcPong);
    EXPECT_EQ(sequence, 7u);
    EXPECT_EQ(decoded, payload);

    std::string bad_magic = frame;
    bad_magic[0] = 'X';
    EXPECT_FALSE(falcon::decode_ipc_frame(bad_magic, version, kind, sequence, decoded));

    std::string bad_crc = frame;
    bad_crc[frame.size() - 1] ^= 0x01;
    EXPECT_FALSE(falcon::decode_ipc_frame(bad_crc, version, kind, sequence, decoded));

    std::string truncated = frame.substr(0, frame.size() - 1);
    EXPECT_FALSE(falcon::decode_ipc_frame(truncated, version, kind, sequence, decoded));
}

TEST(ProviderIsolationTest, AllowlistBoundaryRejectsPrefixSpoofAndTraversal) {
    EXPECT_TRUE(falcon::path_in_allowlist("/data/a.txt", {"/data"}));
    EXPECT_TRUE(falcon::path_in_allowlist("/data/sub/a.txt", {"/data/"}));
    EXPECT_FALSE(falcon::path_in_allowlist("/data-evil/a.txt", {"/data"}));
    EXPECT_FALSE(falcon::path_in_allowlist("/data/../secret.txt", {"/data"}));
    EXPECT_FALSE(falcon::path_in_allowlist("/data", {}));
    EXPECT_FALSE(falcon::path_in_allowlist("/", {"/data"}));

    EXPECT_TRUE(falcon::host_in_allowlist("https://Allowed.Example:8443/path",
                                          {"allowed.example"}));
    EXPECT_TRUE(falcon::host_in_allowlist("allowed.example", {"https://allowed.example/"}));
    EXPECT_FALSE(falcon::host_in_allowlist("https://allowed.example.evil/path",
                                           {"allowed.example"}));
    EXPECT_FALSE(falcon::host_in_allowlist("https://evil.example/path",
                                           {"allowed.example"}));
}

TEST(ProviderIsolationTest, SandboxMatrixNeverClaimsUnsupportedPlatform) {
    const auto matrix = falcon::sandbox_matrix();
    ASSERT_EQ(matrix.size(), 3u);
    for (const auto& cap : matrix) {
        EXPECT_EQ(cap.support, falcon::SandboxSupport::Unsupported);
        EXPECT_TRUE(cap.out_of_process);
        EXPECT_TRUE(cap.file_scope_enforced);
        EXPECT_TRUE(cap.network_egress_enforced);
        EXPECT_FALSE(cap.unsupported_reason.empty());
    }
    EXPECT_FALSE(falcon::is_sandbox_supported(falcon::IsolationPlatform::Windows));
    EXPECT_FALSE(falcon::is_sandbox_supported(falcon::IsolationPlatform::Linux));
    EXPECT_FALSE(falcon::is_sandbox_supported(falcon::IsolationPlatform::MacOS));
    EXPECT_FALSE(falcon::is_sandbox_supported(falcon::IsolationPlatform::Unknown));
    EXPECT_EQ(falcon::current_platform_capability().support,
              falcon::SandboxSupport::Unsupported);
}

TEST(ProviderIsolationTest, OutOfProcessHostEnforcesFileAndNetworkScope) {
    const std::string exe = child_executable();
    ASSERT_FALSE(exe.empty()) << "FALCON_IPC_CHILD_EXE must point to this test binary";
    const auto temp = std::filesystem::temp_directory_path() /
                      "falcon-plugcat009-scope";
    std::filesystem::create_directories(temp);
    const auto inside = temp / "allowed.txt";
    const auto outside = temp.parent_path() / "falcon-plugcat009-outside.txt";
    {
        std::ofstream out(inside, std::ios::binary);
        out << "allowed-content";
    }
    {
        std::ofstream out(outside, std::ios::binary);
        out << "secret-content";
    }

    falcon::ProviderIpcHost host(test_policy(temp.string()));
    std::string error;
    ASSERT_TRUE(host.start(exe, {"--provider-child", temp.string()}, error)) << error;

    const auto ping = host.request(falcon::kIpcPing, "");
    ASSERT_TRUE(ping.ok) << ping.reason_code;
    EXPECT_EQ(ping.payload, "pong");
    EXPECT_FALSE(ping.sandbox_verified);

    const auto read_ok = host.request(falcon::kIpcOpenFile, inside.string());
    ASSERT_TRUE(read_ok.ok) << read_ok.reason_code;
    EXPECT_EQ(read_ok.payload, "allowed-content");

    const auto read_denied = host.request(falcon::kIpcOpenFile, outside.string());
    EXPECT_FALSE(read_denied.ok);
    EXPECT_EQ(read_denied.reason_code, "file_scope_denied");

    const auto host_ok = host.request(falcon::kIpcHttpGet,
                                      "https://allowed.example/file");
    ASSERT_TRUE(host_ok.ok) << host_ok.reason_code;
    EXPECT_EQ(host_ok.payload, "200 ok");

    const auto host_denied = host.request(falcon::kIpcHttpGet,
                                          "https://evil.example/file");
    EXPECT_FALSE(host_denied.ok);
    EXPECT_EQ(host_denied.reason_code, "network_egress_denied");

    EXPECT_EQ(host.crash_count(), 0u);
    EXPECT_EQ(host.restart_count(), 0u);
    host.stop();
    std::filesystem::remove(outside);
    std::filesystem::remove(inside);
    std::filesystem::remove(temp);
}

TEST(ProviderIsolationTest, CrashIsDetectedAndProviderRestarted) {
    const std::string exe = child_executable();
    ASSERT_FALSE(exe.empty());
    falcon::ProviderIpcHost host(test_policy(""));
    std::string error;
    ASSERT_TRUE(host.start(exe, {"--provider-child"}, error)) << error;

    ASSERT_TRUE(host.request(falcon::kIpcPing, "").ok);
    const auto crashed = host.request(falcon::kIpcCrash, "");
    EXPECT_FALSE(crashed.ok);
    EXPECT_EQ(crashed.reason_code, "provider_crashed_restarted");
    EXPECT_EQ(crashed.restart_count, 1u);
    EXPECT_EQ(host.crash_count(), 1u);

    const auto after_restart = host.request(falcon::kIpcPing, "");
    ASSERT_TRUE(after_restart.ok) << after_restart.reason_code;
    EXPECT_EQ(after_restart.payload, "pong");
    EXPECT_EQ(host.restart_count(), 1u);
    host.stop();
}

TEST(ProviderIsolationTest, TimeoutTerminatesAndRestartsProvider) {
    const std::string exe = child_executable();
    ASSERT_FALSE(exe.empty());
    auto policy = test_policy("");
    policy.timeout_ms = 300u;
    falcon::ProviderIpcHost host(policy);
    std::string error;
    ASSERT_TRUE(host.start(exe, {"--provider-child"}, error)) << error;

    const auto timed_out = host.request(falcon::kIpcSleep, "");
    EXPECT_FALSE(timed_out.ok);
    EXPECT_EQ(timed_out.reason_code, "provider_timeout_restarted");
    EXPECT_EQ(timed_out.restart_count, 1u);
    EXPECT_EQ(host.timeout_count(), 1u);

    const auto after_restart = host.request(falcon::kIpcPing, "");
    ASSERT_TRUE(after_restart.ok) << after_restart.reason_code;
    host.stop();
}

TEST(ProviderIsolationTest, RestartBudgetExhaustionReturnsUnavailable) {
    const std::string exe = child_executable();
    ASSERT_FALSE(exe.empty());
    auto policy = test_policy("");
    policy.max_restarts = 0u;
    falcon::ProviderIpcHost host(policy);
    std::string error;
    ASSERT_TRUE(host.start(exe, {"--provider-child"}, error)) << error;

    const auto crashed = host.request(falcon::kIpcCrash, "");
    EXPECT_FALSE(crashed.ok);
    EXPECT_EQ(crashed.reason_code, "provider_unavailable");
    EXPECT_EQ(host.restart_count(), 0u);
    EXPECT_EQ(host.crash_count(), 1u);
    EXPECT_FALSE(host.request(falcon::kIpcPing, "").ok);
}

TEST(ProviderIsolationTest, OversizedFrameRejectedWithZeroForwarding) {
    const std::string exe = child_executable();
    ASSERT_FALSE(exe.empty());
    auto policy = test_policy("");
    policy.max_frame_bytes = 32u;
    falcon::ProviderIpcHost host(policy);
    std::string error;
    ASSERT_TRUE(host.start(exe, {"--provider-child"}, error)) << error;

    const auto denied = host.request(falcon::kIpcOpenFile, std::string(64, 'a'));
    EXPECT_FALSE(denied.ok);
    EXPECT_EQ(denied.reason_code, "frame_too_large");
    EXPECT_EQ(host.crash_count(), 0u);
    EXPECT_TRUE(host.request(falcon::kIpcPing, "").ok);
    host.stop();
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--provider-child") {
        return falcon::run_provider_ipc_child(argc - 1, argv + 1);
    }
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
