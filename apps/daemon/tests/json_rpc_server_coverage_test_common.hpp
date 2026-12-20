#pragma once

// Shared loopback/JSON-RPC test infrastructure for the json_rpc_server_coverage
// test family (json_rpc_server_coverage_test*.cpp): SIGPIPE immunity, socket
// helpers, StubHandler and the JsonRpcCoverageTest fixture. Anonymous-namespace
// entities here give each translation unit its own internal copy, which is what
// the gtest fixture and local servers need.

#include "rpc/json_rpc_server.hpp"

#include <csignal>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <falcon/detail/injection.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>
#include <falcon/protocol_handler.hpp>
#include <falcon/transfer_session.hpp>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
/// 本文件回环基建含「写已断连 socket」剧本（客户端失败收口主动 abort
/// 连接、服务器按剧本 drop 短 body/超限请求、超时清理关 fd 后仍有在途
/// 写）——POSIX 默认对 socket 写的 SIGPIPE 做进程级终止，任一写命中
/// RST 即杀死整个测试进程（RangeLiarServer / TlsTestServer /
/// ProxyTestServer 同族红面先例）。进程级忽略让写失败以 EPIPE 返回
/// 值出现（各 send_all 的 n<=0 分支既有吞错路径正常收口）；Windows 无
/// SIGPIPE 语义无需处理
struct SigpipeImmunity {
    SigpipeImmunity() {
#if !defined(_WIN32)
        ::signal(SIGPIPE, SIG_IGN);
#endif
    }
};

const SigpipeImmunity falcon_test_sigpipe_immunity;

using json = nlohmann::json;

#ifdef _WIN32
using recv_send_size_t = int;
static int socket_close(int fd) { return ::closesocket(static_cast<SOCKET>(fd)); }
static void ensure_winsock_started() {
    static std::once_flag once;
    std::call_once(once, []() {
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
    });
}
#else
using recv_send_size_t = ssize_t;
static int socket_close(int fd) { return ::close(fd); }
static void ensure_winsock_started() {}
#endif

struct ScopedFd {
    int fd = -1;
    ~ScopedFd() {
        if (fd >= 0) socket_close(fd);
    }
    ScopedFd() = default;
    explicit ScopedFd(int f) : fd(f) {}
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
};

static bool send_all(int fd, const std::string& data) {
    std::size_t off = 0;
    while (off < data.size()) {
        // POSIX send 的长度参数是 size_t，Windows 是 int
        const auto chunk_len = static_cast<
#ifdef _WIN32
            int
#else
            std::size_t
#endif
            >(data.size() - off);
        recv_send_size_t n = ::send(fd, data.data() + off, chunk_len, 0);
        if (n <= 0) return false;
        off += static_cast<std::size_t>(n);
    }
    return true;
}

// Read from the socket until the peer closes (with a safety timeout).
static std::optional<std::string> recv_all(int fd) {
    std::string buf;
    char tmp[4096];
    while (true) {
        recv_send_size_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n == 0) break;
        if (n < 0) return std::nullopt;
        buf.append(tmp, tmp + n);
        if (buf.size() > 4 * 1024 * 1024) return std::nullopt;
    }
    return buf;
}

static std::optional<std::string> extract_body(const std::string& http) {
    const std::string sep = "\r\n\r\n";
    auto pos = http.find(sep);
    if (pos == std::string::npos) return std::nullopt;
    return http.substr(pos + sep.size());
}

static ScopedFd connect_loopback(uint16_t port) {
    ensure_winsock_started();
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    for (int attempt = 0; attempt < 100; ++attempt) {
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return ScopedFd{};

        // Safety timeout so a stuck server can never hang a test.
#ifdef _WIN32
        DWORD rcv_timeout = 5000;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO,
                     reinterpret_cast<const char*>(&rcv_timeout), sizeof(rcv_timeout));
#else
        timeval tv{};
        tv.tv_sec = 5;
        tv.tv_usec = 0;
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
            return ScopedFd{fd};
        }
        socket_close(fd);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return ScopedFd{};
}

static std::string make_http_post(const std::string& body, const std::string& path = "/jsonrpc") {
    std::string http;
    http += "POST " + path + " HTTP/1.1\r\n";
    http += "Host: 127.0.0.1\r\n";
    http += "Content-Type: application/json\r\n";
    http += "Connection: close\r\n";
    http += "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n";
    http += body;
    return http;
}

static std::optional<std::string> raw_request(uint16_t port, const std::string& raw) {
    ScopedFd fd = connect_loopback(port);
    if (fd.fd < 0) return std::nullopt;
    if (!raw.empty() && !send_all(fd.fd, raw)) return std::nullopt;
    return recv_all(fd.fd);
}

static std::string to_lowercase(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

// gtest_discover_tests registers every case as a separate CTest process. All
// RPC tests previously used ::testing::TempDir(), so parallel Coverage jobs
// contended for files such as /tmp/falcon-seed-bad.bin: one process reserved
// the output path while another failed with "Task is not completed" and then
// timed out waiting for engine shutdown. Give each test its own directory and
// remove it at process exit (ASSERT returns still run this destructor).
inline std::vector<std::filesystem::path> falcon_test_temp_dirs;
inline std::mutex falcon_test_temp_dirs_mutex;

struct FalconTestTempDirCleanup {
    ~FalconTestTempDirCleanup() {
        std::lock_guard<std::mutex> lock(falcon_test_temp_dirs_mutex);
        for (const auto& path : falcon_test_temp_dirs) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
};
static FalconTestTempDirCleanup falcon_test_temp_dir_cleanup;

inline std::string falcon_test_temp_dir() {
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    std::string name = info ? std::string(info->test_suite_name()) + "_" + info->name()
                            : "unknown";
    for (char& c : name) {
        if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
    }
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    auto path = std::filesystem::temp_directory_path() /
        ("falcon_rpc_" + name + "_" + std::to_string(stamp));
    std::filesystem::create_directories(path);
    {
        std::lock_guard<std::mutex> lock(falcon_test_temp_dirs_mutex);
        falcon_test_temp_dirs.push_back(path);
    }
    return path.string() + std::string(1, std::filesystem::path::preferred_separator);
}

static std::string gid_of(falcon::TaskId id) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(id));
    return std::string(buf);
}

// Session-native stub. TaskManager now runs every attempt through
// ITransferSessionProvider; a legacy-only handler would immediately fail with
// "Protocol handler does not provide a TransferSession", which made rename /
// move / trash RPC tests observe failed tasks even though the RPC itself was
// correct. The stub writes the 100-byte payload the tests expect.
class StubSession final : public falcon::TransferSession {
public:
    explicit StubSession(falcon::TransferSessionParameters parameters)
        : parameters_(std::move(parameters)) {}

    const falcon::TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    void run(falcon::TransferEventEmitter& events,
             falcon::TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;

        falcon::FileInfo info;
        info.url = parameters_.url;
        info.filename = parameters_.options.output_filename.empty()
                            ? std::string("stub.bin")
                            : parameters_.options.output_filename;
        info.total_size = 100;
        info.supports_resume = true;

        events.emit(falcon::TransferEventKind::Preparing, 0, info.total_size, 0);
        events.emit(falcon::TransferEventKind::FileInfo, 0, info.total_size, 0, {}, info);

        std::string output = parameters_.output_path;
        if (output.empty() && parameters_.options.output_filename.empty()) {
            // Direct engine_.add_task() cases only exercise RPC parsing/control.
            // Do not invent a shared ./stub.bin: that would reserve one path
            // across many tests and stall task teardown.
            events.emit(falcon::TransferEventKind::Completed,
                        info.total_size, info.total_size, 0);
            return;
        }
        if (output.empty()) {
            const auto directory = parameters_.options.output_directory.empty()
                                       ? std::string(".")
                                       : parameters_.options.output_directory;
            output = (std::filesystem::path(directory) /
                      parameters_.options.output_filename).string();
        }
        const std::string payload(100, 'x');
        if (!writes.write([&] {
                const auto parent = std::filesystem::path(output).parent_path();
                if (!parent.empty()) std::filesystem::create_directories(parent);
                std::ofstream out(output, std::ios::binary | std::ios::trunc);
                if (!out.is_open()) throw std::runtime_error("stub cannot open output");
                out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
                if (!out.good()) throw std::runtime_error("stub cannot write output");
            })) {
            return;
        }

        events.emit(falcon::TransferEventKind::OutputReady, 0, info.total_size, 0, output);
        events.emit(falcon::TransferEventKind::Progress, info.total_size, info.total_size, 0);
        events.emit(falcon::TransferEventKind::Completed, info.total_size, info.total_size, 0);
    }

private:
    falcon::TransferSessionParameters parameters_;
};

// A fully deterministic in-process protocol handler. The real builtin
// handlers are irrelevant for RPC-server coverage, and using a local stub
// keeps the tests offline and reproducible.
class StubHandler final : public falcon::IProtocolHandler,
                          public falcon::ITransferSessionProvider {
public:
    std::string protocol_name() const override { return "test"; }

    std::vector<std::string> supported_schemes() const override { return {"test"}; }

    bool can_handle(const std::string& url) const override {
        return url.rfind("test://", 0) == 0;
    }

    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "stub.bin";
        info.total_size = 100;
        info.supports_resume = true;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        task->update_progress(100, 100, 0);
        task->set_status(falcon::TaskStatus::Completed);
    }

    void pause(falcon::DownloadTask::Ptr task) override {
        task->set_status(falcon::TaskStatus::Paused);
    }

    void resume(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        task->set_status(falcon::TaskStatus::Downloading);
    }

    void cancel(falcon::DownloadTask::Ptr task) override {
        task->set_status(falcon::TaskStatus::Cancelled);
    }

    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& parameters) override {
        return std::make_unique<StubSession>(parameters);
    }

    bool supports_resume() const override { return true; }
};

} // namespace

class JsonRpcCoverageTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine_.register_handler(std::make_unique<StubHandler>());
        cfg_.listen_port = 0;
        cfg_.secret.clear();
        cfg_.allow_origin_all = false;
        cfg_.bind_address = "127.0.0.1";
    }

    void TearDown() override {
        // Several tests create tasks directly through engine_.add_task() purely
        // to exercise RPC lookup/control. Such tasks may still be Pending when
        // TearDown runs; wait_all() alone would spin forever on a nonfinished
        // task. Cancel first (Completed tasks are unaffected), then drain so
        // completion notifications cannot race the server event bridge.
        engine_.cancel_all();
        engine_.wait_all();
        if (server_) server_->stop();
    }

    void start_server() {
        server_ = std::make_unique<falcon::daemon::rpc::JsonRpcServer>(&engine_, cfg_);
        ASSERT_TRUE(server_->start());
        ASSERT_NE(server_->port(), 0);
    }

    uint16_t port() const { return server_->port(); }

    // Send a JSON-RPC request over HTTP and parse the JSON body of the reply.
    json call(const std::string& method, json params) {
        json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", std::move(params)}};
        return roundtrip(req);
    }

    json roundtrip(const json& req) {
        auto full = raw_request(port(), make_http_post(req.dump()));
        EXPECT_TRUE(full.has_value());
        if (!full.has_value()) return json();
        auto body = extract_body(*full);
        EXPECT_TRUE(body.has_value());
        if (!body.has_value()) return json();
        return json::parse(*body);
    }

    falcon::DownloadEngine engine_;
    falcon::daemon::rpc::JsonRpcServerConfig cfg_;
    std::unique_ptr<falcon::daemon::rpc::JsonRpcServer> server_;
};

namespace {


} // namespace
