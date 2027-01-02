/**
 * @file provider_isolation_test.cpp
 * @brief PLUGCAT-009 out-of-process provider host and sandbox matrix tests
 */
#include <falcon/provider_isolation.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <cerrno>
#  include <cstring>
#  include <fcntl.h>
#  include <sys/resource.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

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

#if !defined(_WIN32)
TEST(ProviderIsolationTest, WriteFailureToExitedProviderTriggersRestart) {
    // A child that execs successfully but exits immediately leaves the pipe
    // reader closed, so native_write fails before a request can be delivered.
    falcon::ProviderIpcHost host(test_policy(""));
    std::string error;
    ASSERT_TRUE(host.start("/bin/true", {"--provider-child"}, error)) << error;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    const auto failed = host.request(falcon::kIpcPing, "");
    EXPECT_FALSE(failed.ok);
    EXPECT_EQ(failed.reason_code, "provider_crashed_restarted");
    EXPECT_EQ(failed.restart_count, 1u);
    EXPECT_EQ(host.crash_count(), 1u);
    host.stop();
}
#endif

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

TEST(ProviderIsolationTest, StartValidatesExecutableAndProcessCreation) {
    falcon::ProviderIpcHost host(test_policy(""));
    std::string error;
    EXPECT_FALSE(host.start("", {}, error));
    EXPECT_EQ(error, "missing_child_executable");

    const auto missing = std::filesystem::temp_directory_path() /
                         "falcon-nonexistent-provider-child.exe";
    EXPECT_FALSE(host.start(missing.string(), {}, error));
    EXPECT_EQ(error, "create_process_failed");
}

#if !defined(_WIN32)
#if defined(__GNUC__) && !defined(__clang__)
// Flush gcov counters from forked children before _exit so failure branches
// executed only in the child are included in the Linux coverage report.
extern "C" void __gcov_dump() __attribute__((weak));
void exit_with_coverage_flush(int code) {
    if (__gcov_dump) __gcov_dump();
    ::_exit(code);
}
#else
void exit_with_coverage_flush(int code) { ::_exit(code); }
#endif

TEST(ProviderIsolationTest, PipeCreationFailuresAreReported) {
    // Leave a controlled number of free descriptors so the first, second, or
    // third pipe() call in spawn() fails with EMFILE.
    for (const int free_fds : {1, 3, 5}) {
        const pid_t pid = ::fork();
        ASSERT_GE(pid, 0);
        if (pid == 0) {
            struct rlimit limit {};
            limit.rlim_cur = 32;
            limit.rlim_max = 32;
            if (::setrlimit(RLIMIT_NOFILE, &limit) != 0)
                exit_with_coverage_flush(44);
            for (int fd = 3; fd < 32; ++fd) ::close(fd);
            for (int fd = 3; fd < 32 - free_fds; ++fd) {
                if (::open("/dev/null", O_RDONLY) < 0)
                    exit_with_coverage_flush(45);
            }
            falcon::ProviderIpcHost host(test_policy(""));
            std::string error;
            const bool started = host.start("/bin/true", {}, error);
            exit_with_coverage_flush(
                started ? 0 : (error == "pipe_creation_failed" ? 42 : 43));
        }
        int status = 0;
        ASSERT_EQ(::waitpid(pid, &status, 0), pid);
        ASSERT_TRUE(WIFEXITED(status));
        EXPECT_EQ(WEXITSTATUS(status), 42) << "free_fds=" << free_fds;
    }
}

TEST(ProviderIsolationTest, ForkFailureIsReported) {
    const pid_t pid = ::fork();
    ASSERT_GE(pid, 0);
    if (pid == 0) {
        struct rlimit limit {};
        limit.rlim_cur = 1;
        limit.rlim_max = 1;
        if (::setrlimit(RLIMIT_NPROC, &limit) != 0)
            exit_with_coverage_flush(44);
        falcon::ProviderIpcHost host(test_policy(""));
        std::string error;
        const bool started = host.start("/bin/true", {}, error);
        exit_with_coverage_flush(
            started ? 0 : (error == "fork_failed" ? 42 : 43));
    }
    int status = 0;
    ASSERT_EQ(::waitpid(pid, &status, 0), pid);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 42);
}
#endif

TEST(ProviderIsolationTest, ProtocolVersionAndInFlightLimitsAreEnforced) {
    const std::string exe = child_executable();
    ASSERT_FALSE(exe.empty());
    auto policy = test_policy("");
    policy.protocol_version = 2u;
    falcon::ProviderIpcHost unsupported(policy);
    std::string error;
    ASSERT_TRUE(unsupported.start(exe, {"--provider-child"}, error)) << error;
    EXPECT_EQ(unsupported.request(falcon::kIpcPing, "").reason_code,
              "unsupported_ipc_version");
    unsupported.stop();

    auto busy_policy = test_policy("");
    busy_policy.max_in_flight = 0u;
    falcon::ProviderIpcHost busy(busy_policy);
    ASSERT_TRUE(busy.start(exe, {"--provider-child"}, error)) << error;
    EXPECT_EQ(busy.request(falcon::kIpcPing, "").reason_code,
              "too_many_in_flight");
    busy.stop();
}

TEST(ProviderIsolationTest, ChildDeniesAndMissingPathsAndUnknownRequests) {
    const std::string exe = child_executable();
    ASSERT_FALSE(exe.empty());
    const auto temp = std::filesystem::temp_directory_path() /
                      "falcon-plugcat009-child-scope";
    std::filesystem::create_directories(temp);
    const auto missing = temp / "does-not-exist.txt";

    auto policy = test_policy(temp.string());
    policy.timeout_ms = 2000u;
    // The child is given a different root so its own allowlist rejects a
    // request that the host allowlist accepted.
    falcon::ProviderIpcHost host(policy);
    std::string error;
    ASSERT_TRUE(host.start(exe, {"--provider-child",
                                 (temp.parent_path() / "other-root").string()},
                           error)) << error;

    const auto child_denied = host.request(falcon::kIpcOpenFile,
                                           (temp / "allowed.txt").string());
    EXPECT_FALSE(child_denied.ok);
    EXPECT_EQ(child_denied.reason_code, "child_file_denied");

    falcon::ProviderIpcHost matching_host(policy);
    ASSERT_TRUE(matching_host.start(exe, {"--provider-child", temp.string()}, error))
        << error;
    const auto child_missing = matching_host.request(falcon::kIpcOpenFile,
                                                     missing.string());
    EXPECT_FALSE(child_missing.ok);
    EXPECT_EQ(child_missing.reason_code, "child_file_missing");
    matching_host.stop();

    auto network_policy = test_policy("");
    network_policy.allowed_network_hosts = {"evil.example"};
    falcon::ProviderIpcHost network_host(network_policy);
    ASSERT_TRUE(network_host.start(exe, {"--provider-child"}, error)) << error;
    const auto network_denied = network_host.request(
        falcon::kIpcHttpGet, "https://evil.example/file");
    EXPECT_FALSE(network_denied.ok);
    EXPECT_EQ(network_denied.reason_code, "child_network_denied");
    network_host.stop();
    host.stop();
}

TEST(ProviderIsolationTest, UnknownRequestKindAndSlowResponseAreHandled) {
    const std::string exe = child_executable();
    ASSERT_FALSE(exe.empty());
    auto policy = test_policy("");
    policy.timeout_ms = 1000u;
    falcon::ProviderIpcHost host(policy);
    std::string error;
    ASSERT_TRUE(host.start(exe, {"--provider-child"}, error)) << error;

    const auto unknown = host.request(99u, "");
    EXPECT_FALSE(unknown.ok);
    EXPECT_EQ(unknown.reason_code, "unknown_request_kind");
    host.stop();

    auto slow_policy = test_policy("");
    slow_policy.timeout_ms = 7000u;
    falcon::ProviderIpcHost slow(slow_policy);
    ASSERT_TRUE(slow.start(exe, {"--provider-child"}, error)) << error;
    const auto late = slow.request(falcon::kIpcSleep, "");
    EXPECT_TRUE(late.ok) << late.reason_code;
    EXPECT_EQ(late.payload, "late");
    slow.stop();
}

void write_child_stdout(const std::string& bytes) {
#if defined(_WIN32)
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes.data(),
              static_cast<DWORD>(bytes.size()), &written, nullptr);
#else
    (void)::write(STDOUT_FILENO, bytes.data(), bytes.size());
#endif
}

std::string read_child_stdin() {
    char buf[4096];
#if defined(_WIN32)
    DWORD got = 0;
    if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), buf, sizeof(buf), &got, nullptr)) {
        return {};
    }
    return std::string(buf, got);
#else
    const ssize_t got = ::read(STDIN_FILENO, buf, sizeof(buf));
    return got > 0 ? std::string(buf, static_cast<std::size_t>(got)) : std::string();
#endif
}

int run_malformed_child_mode(const std::string& mode) {
    if (mode == "--provider-child-oversized") {
        std::string frame = falcon::encode_ipc_frame(1u, falcon::kIpcPong, 1u, "");
        // Frame header advertises 100000 payload bytes, above the host limit.
        frame[12] = static_cast<char>(0xA0);
        frame[13] = static_cast<char>(0x86);
        frame[14] = static_cast<char>(0x01);
        frame[15] = 0;
        write_child_stdout(frame);
        return 0;
    }
    if (mode == "--provider-child-bad-crc") {
        std::string frame = falcon::encode_ipc_frame(1u, falcon::kIpcPong, 1u, "x");
        frame.back() ^= 0x01;
        write_child_stdout(frame);
        return 0;
    }
    if (mode == "--provider-child-bad-version") {
        write_child_stdout(falcon::encode_ipc_frame(2u, falcon::kIpcPong, 1u, ""));
        return 0;
    }
    if (mode == "--provider-child-wrong-sequence") {
        const std::string request = read_child_stdin();
        std::uint16_t version = 0;
        std::uint8_t kind = 0;
        std::uint32_t sequence = 0;
        std::string payload;
        if (!falcon::decode_ipc_frame(request, version, kind, sequence, payload)) {
            return 5;
        }
        write_child_stdout(falcon::encode_ipc_frame(1u, falcon::kIpcPong,
                                                    sequence + 7u, "pong"));
        return 0;
    }
    return 6;
}

TEST(ProviderIsolationTest, PathAllowlistHandlesTrailingDotDotSegment) {
    // A literal ".." inside a filename is not a parent-directory traversal,
    // while a final "/.." segment must be rejected by the allowlist guard.
    EXPECT_TRUE(falcon::path_in_allowlist("/data/file..", {"/data"}));
    EXPECT_TRUE(falcon::path_in_allowlist("/data/file..txt", {"/data"}));
    EXPECT_FALSE(falcon::path_in_allowlist("/data/..", {"/data"}));
}

TEST(ProviderIsolationTest, ReaderAndHostRejectMalformedResponseFrames) {
    const std::string exe = child_executable();
    ASSERT_FALSE(exe.empty());

    for (const char* mode : {"--provider-child-oversized",
                             "--provider-child-bad-crc",
                             "--provider-child-bad-version"}) {
        falcon::ProviderIpcHost host(test_policy(""));
        std::string error;
        ASSERT_TRUE(host.start(exe, {mode}, error)) << error;
        const auto response = host.request(falcon::kIpcPing, "");
        EXPECT_FALSE(response.ok) << mode;
        EXPECT_EQ(response.reason_code, "provider_crashed_restarted") << mode;
        EXPECT_EQ(response.restart_count, 1u) << mode;
        host.stop();
    }

    falcon::ProviderIpcHost host(test_policy(""));
    std::string error;
    ASSERT_TRUE(host.start(exe, {"--provider-child-wrong-sequence"}, error)) << error;
    const auto response = host.request(falcon::kIpcPing, "");
    EXPECT_FALSE(response.ok);
    EXPECT_EQ(response.reason_code, "ipc_sequence_mismatch");
    EXPECT_EQ(host.restart_count(), 0u);
    host.stop();
}

#if !defined(_WIN32)
// Drive the child IPC loop in-process with redirected stdio so its read/write
// and malformed-frame branches contribute to the test binary's own coverage.
TEST(ProviderIsolationTest, ChildLoopHandlesValidAndMalformedFramesInProcess) {
    const auto root = std::filesystem::temp_directory_path() / "falcon-ipc-direct";
    std::filesystem::create_directories(root);
    const std::string allowed = root.string();

    const auto run_child = [&](const std::string& input) {
        int in[2] = {-1, -1};
        int out[2] = {-1, -1};
        EXPECT_EQ(::pipe(in), 0);
        EXPECT_EQ(::pipe(out), 0);
        const int saved_in = ::dup(STDIN_FILENO);
        const int saved_out = ::dup(STDOUT_FILENO);
        EXPECT_GE(saved_in, 0);
        EXPECT_GE(saved_out, 0);
        EXPECT_EQ(::dup2(in[0], STDIN_FILENO), STDIN_FILENO);
        EXPECT_EQ(::dup2(out[1], STDOUT_FILENO), STDOUT_FILENO);
        ::close(in[0]);
        ::close(out[1]);

        std::size_t written = 0;
        while (written < input.size()) {
            const ssize_t n = ::write(in[1], input.data() + written, input.size() - written);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) continue;
                break;
            }
            written += static_cast<std::size_t>(n);
        }
        ::close(in[1]);

        char* argv[] = {const_cast<char*>("child"), const_cast<char*>(allowed.c_str())};
        const int rc = falcon::run_provider_ipc_child(2, argv);

        // Restore stdio before draining the pipe: STDOUT_FILENO still holds
        // the duplicated write end, so reading to EOF would block otherwise.
        EXPECT_EQ(::dup2(saved_in, STDIN_FILENO), STDIN_FILENO);
        EXPECT_EQ(::dup2(saved_out, STDOUT_FILENO), STDOUT_FILENO);
        ::close(saved_in);
        ::close(saved_out);

        std::string output;
        char buf[1024];
        for (;;) {
            const ssize_t n = ::read(out[0], buf, sizeof(buf));
            if (n <= 0) {
                if (n < 0 && errno == EINTR) continue;
                break;
            }
            output.append(buf, static_cast<std::size_t>(n));
        }
        ::close(out[0]);
        return std::make_pair(rc, output);
    };

    const auto ping = falcon::encode_ipc_frame(1u, falcon::kIpcPing, 3u, "");
    const auto shutdown = falcon::encode_ipc_frame(1u, falcon::kIpcShutdown, 4u, "");
    const auto [ok_rc, response] = run_child(ping + shutdown);
    EXPECT_EQ(ok_rc, 0);
    std::uint16_t version = 0;
    std::uint8_t kind = 0;
    std::uint32_t sequence = 0;
    std::string payload;
    ASSERT_TRUE(falcon::decode_ipc_frame(response, version, kind, sequence, payload));
    EXPECT_EQ(kind, falcon::kIpcPong);
    EXPECT_EQ(sequence, 3u);
    EXPECT_EQ(payload, "pong");

    auto bad_crc = ping;
    bad_crc.back() ^= 0x01;
    const auto [bad_rc, ignored] = run_child(bad_crc);
    EXPECT_EQ(bad_rc, 3);
    EXPECT_TRUE(ignored.empty());

    auto oversized = ping;
    // 64 MiB + 1 in little-endian exceeds the 64 MiB frame limit.
    oversized[12] = static_cast<char>(0x01);
    oversized[13] = 0;
    oversized[14] = 0;
    oversized[15] = static_cast<char>(0x04);
    const auto [huge_rc, ignored_huge] = run_child(oversized);
    EXPECT_EQ(huge_rc, 2);
    EXPECT_TRUE(ignored_huge.empty());

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}
#endif

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "--provider-child") {
        return falcon::run_provider_ipc_child(argc - 1, argv + 1);
    }
    if (argc > 1 && std::string(argv[1]).rfind("--provider-child-", 0) == 0) {
        return run_malformed_child_mode(argv[1]);
    }
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
