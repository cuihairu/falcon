// Falcon Download Integration Tests
// Copyright (c) 2025 Falcon Project

#include <falcon/download_engine.hpp>
#include <falcon/download_options.hpp>
#include <falcon/pull/segmented_puller.hpp>
#include <falcon/transfer_session.hpp>
#include <falcon/detail/injection.hpp>
#include <csignal>
#include <gtest/gtest.h>

// HTTP handler factory for V1 engine tests
#include "../../plugins/http/http_handler.hpp"
#include "../../plugins/bittorrent/bittorrent_transfer_session.hpp"
#ifdef FALCON_ENABLE_HLS
#include "../../plugins/hls/hls_plugin.hpp"
#endif

#include <fstream>
#include <filesystem>
#include <future>
#include <thread>
#include <chrono>
#include <atomic>
#include <array>
#include <cmath>
#include <cstdlib>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstring>
#include <chrono>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>
#include <mutex>
#ifdef FALCON_ENABLE_OPENSSL
#include <openssl/evp.h>
#endif

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

using namespace falcon;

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

bool env_truthy(const char* name) {
    const char* value = std::getenv(name);
    if (!value) return false;
    return std::string(value) == "1" || std::string(value) == "true" || std::string(value) == "TRUE";
}

std::filesystem::path make_unique_test_dir(const char* prefix) {
    const auto* test_info = ::testing::UnitTest::GetInstance()->current_test_info();
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
    const auto pid = static_cast<unsigned long long>(::GetCurrentProcessId());
#else
    const auto pid = static_cast<unsigned long long>(::getpid());
#endif

    std::string name = prefix;
    if (test_info) {
        name += "_";
        name += test_info->test_suite_name();
        name += "_";
        name += test_info->name();
    }
    name += "_";
    name += std::to_string(pid);
    name += "_";
    name += std::to_string(static_cast<unsigned long long>(stamp));

    return std::filesystem::temp_directory_path() / name;
}

/// Deterministic service-rate limiter for loopback benchmark egress.
/// Sharing one instance across servers models a common uplink; separate
/// instances model independent uplinks with the same per-server capacity.
class TestEgressLimiter final {
public:
    explicit TestEgressLimiter(std::size_t bytes_per_second)
        : bytes_per_second_(std::max<std::size_t>(1, bytes_per_second)),
          next_service_(Clock::now()) {}

    void consume(std::size_t bytes) {
        if (bytes == 0) return;
        const auto duration = std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(
                static_cast<double>(bytes) / bytes_per_second_));
        Clock::time_point service_end;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto service_start = std::max(Clock::now(), next_service_);
            service_end = service_start + std::max(duration, Clock::duration{1});
            next_service_ = service_end;
        }
        std::this_thread::sleep_until(service_end);
    }

private:
    using Clock = std::chrono::steady_clock;
    const std::size_t bytes_per_second_;
    std::mutex mutex_;
    Clock::time_point next_service_;
};

class LocalHttpServer {
public:
    enum class ResponseMode { Normal, DisconnectMidBody, ChangeVersion };

    LocalHttpServer() = default;
    ~LocalHttpServer() { stop(); }

    LocalHttpServer(const LocalHttpServer&) = delete;
    LocalHttpServer& operator=(const LocalHttpServer&) = delete;

    void add_file(std::string path, std::vector<std::uint8_t> data, std::string content_type) {
        if (path.empty() || path[0] != '/') {
            path.insert(path.begin(), '/');
        }
        routes_[std::move(path)] = Route{std::move(data), std::move(content_type)};
    }

    void set_response_mode(ResponseMode mode) {
        mode_.store(mode);
        version_request_count_.store(0);
    }

    void set_egress_limiter(std::shared_ptr<TestEgressLimiter> limiter) {
        egress_limiter_ = std::move(limiter);
    }

    std::size_t request_count() const noexcept { return request_count_.load(); }
    std::size_t body_bytes_sent() const noexcept { return body_bytes_sent_.load(); }

    std::vector<std::string> requested_ranges() const {
        std::lock_guard<std::mutex> lock(request_mutex_);
        return requested_ranges_;
    }

    std::vector<std::unordered_map<std::string, std::string>> received_headers() const {
        std::lock_guard<std::mutex> lock(request_mutex_);
        return received_headers_;
    }

    bool start() {
        stop();

#ifdef _WIN32
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            return false;
        }
        winsock_started_ = true;
#endif

        listen_fd_ = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
        if (listen_fd_ < 0) {
            cleanup_winsock();
            return false;
        }

        int opt = 1;
        (void)::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR,
#ifdef _WIN32
                           reinterpret_cast<const char*>(&opt),
#else
                           &opt,
#endif
                           sizeof(opt));

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;  // ephemeral

        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            close_socket(listen_fd_);
            listen_fd_ = -1;
            cleanup_winsock();
            return false;
        }

        sockaddr_in bound{};
        socklen_t len = sizeof(bound);
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &len) != 0) {
            close_socket(listen_fd_);
            listen_fd_ = -1;
            cleanup_winsock();
            return false;
        }

        port_ = ntohs(bound.sin_port);

        if (::listen(listen_fd_, 16) != 0) {
            close_socket(listen_fd_);
            listen_fd_ = -1;
            cleanup_winsock();
            return false;
        }

        running_.store(true);
        accept_thread_ = std::thread([this] { accept_loop(); });
        return true;
    }

    void stop() {
        running_.store(false);

        if (listen_fd_ >= 0) {
            // On POSIX, shutdown() on the listening socket does not wake a
            // blocked accept() on macOS, so accept_loop() selects() with a
            // timeout instead; only close the fd after the thread joined.
            // Windows closesocket() does wake accept().
#ifdef _WIN32
            close_socket(listen_fd_);
#else
            ::shutdown(listen_fd_, SHUT_RDWR);
#endif
        }

        if (accept_thread_.joinable()) {
            accept_thread_.join();
        }
#ifndef _WIN32
        if (listen_fd_ >= 0) close_socket(listen_fd_);
#endif
        listen_fd_ = -1;

        // accept_thread_ is already joined above, so accept_loop() can no
        // longer emplace into client_threads_ and the join loop below is
        // safe without extra synchronization.
        for (auto& t : client_threads_) {
            if (t.joinable()) {
                t.join();
            }
        }
        client_threads_.clear();

        cleanup_winsock();
    }

    std::string base_url() const {
        return "http://127.0.0.1:" + std::to_string(port_);
    }

    // Direct fixture probe; returns the complete HTTP response including headers.
    std::string request(const std::string& path, const std::string& range = {}) const {
        const int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
        if (fd < 0) return {};
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port_);
        if (::connect(
#ifdef _WIN32
                static_cast<SOCKET>(fd),
#else
                fd,
#endif
                reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            close_socket(fd);
            return {};
        }
        std::string request_line = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n";
        if (!range.empty()) request_line += "Range: " + range + "\r\n";
        request_line += "Connection: close\r\n\r\n";
        if (!send_all(fd, request_line.data(), request_line.size())) {
            close_socket(fd);
            return {};
        }
        std::string response;
        char buffer[4096];
        while (true) {
#ifdef _WIN32
            const int count = ::recv(static_cast<SOCKET>(fd), buffer,
                                     static_cast<int>(sizeof(buffer)), 0);
#else
            const auto count = ::recv(fd, buffer, sizeof(buffer), 0);
#endif
            if (count <= 0) break;
            response.append(buffer, static_cast<std::size_t>(count));
        }
        close_socket(fd);
        return response;
    }

private:
    struct Route {
        std::vector<std::uint8_t> data;
        std::string content_type;
    };

    static void close_socket(int fd) {
#ifdef _WIN32
        ::closesocket(static_cast<SOCKET>(fd));
#else
        ::close(fd);
#endif
    }

    static bool send_all(int fd, const char* data, std::size_t len) {
        while (len > 0) {
#ifdef _WIN32
            const int chunk = static_cast<int>(std::min<std::size_t>(len, static_cast<std::size_t>(INT_MAX)));
            const int sent = ::send(static_cast<SOCKET>(fd), data, chunk, 0);
            if (sent <= 0) {
                return false;
            }
            data += sent;
            len -= static_cast<std::size_t>(sent);
#else
            const ssize_t sent = ::send(fd, data, len, 0);
            if (sent <= 0) {
                return false;
            }
            data += static_cast<std::size_t>(sent);
            len -= static_cast<std::size_t>(sent);
#endif
        }
        return true;
    }

    void cleanup_winsock() {
#ifdef _WIN32
        if (winsock_started_) {
            WSACleanup();
            winsock_started_ = false;
        }
#endif
    }

    void accept_loop() {
        while (running_.load()) {
#ifndef _WIN32
            // select() with a short timeout instead of a bare accept():
            // shutdown() on a listening socket does not wake accept() on
            // macOS (it returns ENOTCONN and leaves the thread parked), so
            // stop() would join forever — the 120 s ctest timeouts seen for
            // LocalHttpTestSource / SourceProviderContractTest on macOS.
            // The timeout re-checks running_ so stop() returns promptly.
            fd_set read_fds;
            FD_ZERO(&read_fds);
            FD_SET(listen_fd_, &read_fds);
            timeval timeout{};
            timeout.tv_usec = 100 * 1000;
            const int ready = ::select(listen_fd_ + 1, &read_fds, nullptr,
                                       nullptr, &timeout);
            if (ready < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (ready == 0) continue;
#endif
            sockaddr_in client{};
            socklen_t len = sizeof(client);
            int fd = static_cast<int>(::accept(listen_fd_, reinterpret_cast<sockaddr*>(&client), &len));
            if (fd < 0) {
                if (running_.load()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                continue;
            }

            client_threads_.emplace_back([this, fd] { handle_client(fd); });
        }
    }    static bool recv_until(int fd, std::string& out, const char* needle, std::size_t max_bytes) {
        out.clear();
        while (out.size() < max_bytes) {
            char buf[2048];
#ifdef _WIN32
            int n = ::recv(static_cast<SOCKET>(fd), buf, static_cast<int>(sizeof(buf)), 0);
#else
            ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
#endif
            if (n <= 0) {
                return false;
            }
            out.append(buf, static_cast<std::size_t>(n));
            if (out.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

    static std::string trim(std::string s) {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) {
            s.pop_back();
        }
        std::size_t i = 0;
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) {
            ++i;
        }
        s.erase(0, i);
        return s;
    }

    static bool parse_range_header(const std::string& value, std::size_t total, std::size_t& start, std::size_t& end) {
        // Expect: bytes=start-end or bytes=start-
        if (value.rfind("bytes=", 0) != 0) {
            return false;
        }
        std::string spec = value.substr(6);
        auto dash = spec.find('-');
        if (dash == std::string::npos) {
            return false;
        }

        std::string start_str = spec.substr(0, dash);
        std::string end_str = spec.substr(dash + 1);
        if (start_str.empty()) {
            return false;
        }

        std::size_t s = static_cast<std::size_t>(std::stoull(start_str));
        std::size_t e = total > 0 ? total - 1 : 0;
        if (!end_str.empty()) {
            e = static_cast<std::size_t>(std::stoull(end_str));
        }

        if (s >= total) {
            return false;
        }
        if (e >= total) {
            e = total - 1;
        }
        if (e < s) {
            return false;
        }

        start = s;
        end = e;
        return true;
    }

    void handle_client(int fd) {
        std::string req;
        if (!recv_until(fd, req, "\r\n\r\n", 64 * 1024)) {
            close_socket(fd);
            return;
        }

        // Parse request line
        std::string method;
        std::string path;
        {
            auto line_end = req.find("\r\n");
            if (line_end == std::string::npos) {
                close_socket(fd);
                return;
            }
            std::string request_line = req.substr(0, line_end);
            std::istringstream iss(request_line);
            iss >> method >> path;
        }

        // Parse headers
        std::unordered_map<std::string, std::string> headers;
        {
            std::size_t pos = req.find("\r\n") + 2;
            while (pos < req.size()) {
                auto next = req.find("\r\n", pos);
                if (next == std::string::npos) break;
                if (next == pos) break;  // blank line
                std::string line = req.substr(pos, next - pos);
                pos = next + 2;
                auto colon = line.find(':');
                if (colon == std::string::npos) continue;
                std::string key = line.substr(0, colon);
                std::string val = trim(line.substr(colon + 1));
                for (auto& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                headers[key] = val;
            }
        }

        const auto request_number = ++request_count_;
        const auto range_header = headers.find("range");
        {
            std::lock_guard<std::mutex> lock(request_mutex_);
            requested_ranges_.push_back(range_header == headers.end()
                ? std::string{} : range_header->second);
            received_headers_.push_back(headers);
        }

        auto route_it = routes_.find(path);
        if (route_it == routes_.end()) {
            const char* resp = "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
            (void)send_all(fd, resp, std::strlen(resp));
            close_socket(fd);
            return;
        }

        const Route& route = route_it->second;
        const std::size_t total = route.data.size();
        const auto mode = mode_.load();
        std::vector<std::uint8_t> changed_body;
        const std::vector<std::uint8_t>* response_body = &route.data;
        if (mode == ResponseMode::ChangeVersion) {
            changed_body = route.data;
            if (!changed_body.empty() && version_request_count_.fetch_add(1) > 0) {
                changed_body.front() ^= 0x01;
            }
            response_body = &changed_body;
        }

        bool has_range = false;
        std::size_t range_start = 0;
        std::size_t range_end = total > 0 ? total - 1 : 0;

        auto it = headers.find("range");
        if (it != headers.end()) {
            has_range = parse_range_header(it->second, total, range_start, range_end);
        }

        const bool is_head = (method == "HEAD");
        const bool is_get = (method == "GET");
        if (!is_head && !is_get) {
            const char* resp = "HTTP/1.1 405 Method Not Allowed\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
            (void)send_all(fd, resp, std::strlen(resp));
            close_socket(fd);
            return;
        }

        std::ostringstream oss;
        if (has_range) {
            const std::size_t len_bytes = range_end - range_start + 1;
            oss << "HTTP/1.1 206 Partial Content\r\n";
            oss << "Content-Length: " << len_bytes << "\r\n";
            oss << "Content-Range: bytes " << range_start << "-" << range_end << "/" << total << "\r\n";
        } else {
            oss << "HTTP/1.1 200 OK\r\n";
            oss << "Content-Length: " << total << "\r\n";
        }
        oss << "Content-Type: " << route.content_type << "\r\n";
        oss << "Accept-Ranges: bytes\r\n";
        if (mode == ResponseMode::ChangeVersion) {
            oss << "ETag: \"fixture-v" << request_number << "\"\r\n";
        } else {
            oss << "ETag: \"fixture-stable\"\r\n";
        }
        oss << "Connection: close\r\n\r\n";

        std::string header_blob = oss.str();
        (void)send_all(fd, header_blob.data(), header_blob.size());

        if (!is_head && total > 0) {
            const std::uint8_t* begin = response_body->data() + (has_range ? range_start : 0);
            std::size_t to_send = has_range ? (range_end - range_start + 1) : total;
            if (mode == ResponseMode::DisconnectMidBody) {
                to_send = std::min(to_send, std::max<std::size_t>(1, to_send / 2));
            }
            constexpr std::size_t kChunkBytes = 64 * 1024;
            for (std::size_t offset = 0; offset < to_send;) {
                const auto chunk = std::min(kChunkBytes, to_send - offset);
                if (egress_limiter_) egress_limiter_->consume(chunk);
                if (!send_all(fd, reinterpret_cast<const char*>(begin + offset), chunk)) {
                    break;
                }
                body_bytes_sent_.fetch_add(chunk);
                offset += chunk;
            }
        }

        close_socket(fd);
    }

    std::atomic<bool> running_{false};
    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::thread accept_thread_;
    std::vector<std::thread> client_threads_;
    std::unordered_map<std::string, Route> routes_;
    std::shared_ptr<TestEgressLimiter> egress_limiter_;
    std::atomic<ResponseMode> mode_{ResponseMode::Normal};
    std::atomic<std::size_t> request_count_{0};
    std::atomic<std::size_t> body_bytes_sent_{0};
    std::atomic<std::size_t> version_request_count_{0};
    mutable std::mutex request_mutex_;
    std::vector<std::string> requested_ranges_;
    std::vector<std::unordered_map<std::string, std::string>> received_headers_;
#ifdef _WIN32
    bool winsock_started_ = false;
#endif
};

} // namespace

#ifdef FALCON_ENABLE_HLS
namespace {

class BudgetBtNativeSession final : public protocols::BitTorrentNativeSession {
public:
    void run(const TransferSessionParameters&,
             const protocols::BitTorrentSessionCallbacks& callbacks,
             const std::function<bool()>& cancelled) override {
        if (cancelled()) return;
        callbacks.wire_bytes(32);
        callbacks.piece_progress(32, 32, 0);
    }
};

struct MixedBudgetObservation {
    std::mutex mutex;
    std::shared_ptr<DataFlowBudget> flows;
    std::shared_ptr<PendingWriteBudget> pending;
    std::shared_ptr<BandwidthBudget> bandwidth;
};

class BudgetBtHandler final : public IProtocolHandler,
                              public ITransferSessionProvider {
public:
    explicit BudgetBtHandler(std::shared_ptr<MixedBudgetObservation> observation)
        : observation_(std::move(observation)) {}

    std::string protocol_name() const override { return "budget-bittorrent"; }
    std::vector<std::string> supported_schemes() const override {
        return {"bt-budget"};
    }
    bool can_handle(const std::string& url) const override {
        return url.rfind("bt-budget://", 0) == 0;
    }
    FileInfo get_file_info(const std::string& url,
                           const DownloadOptions&) override {
        FileInfo info;
        info.url = url;
        info.filename = "native-payload.bin";
        info.total_size = 32;
        return info;
    }
    void download(DownloadTask::Ptr task, IEventListener*) override {
        task->set_error("native session expected");
    }
    void pause(DownloadTask::Ptr) override {}
    void resume(DownloadTask::Ptr, IEventListener*) override {}
    void cancel(DownloadTask::Ptr) override {}
    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        {
            std::lock_guard<std::mutex> lock(observation_->mutex);
            observation_->flows = parameters.flow_budget;
            observation_->pending = parameters.write_buffer_budget;
            observation_->bandwidth = parameters.bandwidth_budget;
        }
        return std::make_unique<protocols::BitTorrentTransferSession>(
            parameters, [](const TransferSessionParameters&) {
                return std::make_unique<BudgetBtNativeSession>();
            });
    }

private:
    std::shared_ptr<MixedBudgetObservation> observation_;
};

TEST(MixedProtocolBudgetIntegrationTest,
     HttpHlsAndNativeBitTorrentSessionsProgressUnderSharedBudgetsWithSlowDisk) {
    constexpr char http_body[] = "http-109a-budget-payload-0123456";
    constexpr char hls_body[] = "hls-109a-budget-payload-01234567";
    static_assert(sizeof(http_body) - 1 == 32);
    static_assert(sizeof(hls_body) - 1 == 32);

    LocalHttpServer origin;
    origin.add_file("/http.bin",
        std::vector<std::uint8_t>(http_body, http_body + sizeof(http_body) - 1),
        "application/octet-stream");
    ASSERT_TRUE(origin.start());

    const std::string playlist =
        "#EXTM3U\n#EXTINF:1,part\npart.ts\n#EXT-X-ENDLIST\n";
    auto hls_fetcher = [&](const std::string& url,
        const protocols::HlsTransferSession::ChunkSink& sink,
        const protocols::HlsTransferSession::Cancelled& cancelled) {
        if (cancelled()) return;
        if (url.find(".m3u8") != std::string::npos) {
            ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(playlist.data()),
                             playlist.size()));
        } else {
            ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(hls_body), 32));
        }
    };

    EngineConfig config;
    config.max_concurrent_tasks = 3;
    config.max_active_data_flows = 2;
    config.max_data_flows_per_task = 1;
    config.max_data_flows_per_host = 2;
    config.max_buffered_write_bytes = 64;
    config.write_buffer_low_watermark = 32;
    config.global_speed_burst = 128;
    DownloadEngine engine(config);
    engine.register_handler(protocols::create_http_handler());
    engine.register_handler(
        std::make_unique<protocols::HLSHandler>(hls_fetcher));
    auto observation = std::make_shared<MixedBudgetObservation>();
    engine.register_handler(std::make_unique<BudgetBtHandler>(observation));
    const auto write_delays_before = detail::injection_hit_count(
        detail::InjectPoint::TransferWriteDelay);
    detail::ScopedInjection slow_disk(detail::InjectPoint::TransferWriteDelay);

    const auto output_dir = std::filesystem::temp_directory_path() /
        ("fmx-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(output_dir);
    std::vector<DownloadTask::Ptr> tasks;
    const std::vector<std::string> urls = {
        origin.base_url() + "/http.bin",
        origin.base_url() + "/playlist.m3u8",
        "bt-budget://swarm/file",
    };
    std::atomic<bool> observe_budgets{true};
    std::atomic<std::size_t> peak_flows{0};
    for (std::size_t i = 0; i < urls.size(); ++i) {
        DownloadOptions options;
        options.resume_enabled = false;
        options.max_connections = i == 1 ? 2 : 1;
        options.output_directory = output_dir.string();
        options.output_filename = "mixed-" + std::to_string(i) + ".bin";
        auto task = engine.add_task(urls[i], options);
        ASSERT_TRUE(task);
        ASSERT_TRUE(engine.start_task(task->id()));
        tasks.push_back(std::move(task));
    }
    std::thread budget_observer([&] {
        while (observe_budgets.load()) {
            std::shared_ptr<DataFlowBudget> flows;
            {
                std::lock_guard<std::mutex> lock(observation->mutex);
                flows = observation->flows;
            }
            if (flows) {
                auto peak = peak_flows.load();
                while (peak < flows->active() &&
                       !peak_flows.compare_exchange_weak(peak, flows->active())) {}
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });

    bool all_ready = true;
    for (const auto& task : tasks) {
        const bool ready = task->wait_for(std::chrono::seconds(30));
        EXPECT_TRUE(ready);
        all_ready = all_ready && ready;
        EXPECT_EQ(task->status(), TaskStatus::Completed) << task->error_message();
        EXPECT_EQ(task->downloaded_bytes(), 32U);
    }
    engine.wait_all();
    observe_budgets.store(false);
    budget_observer.join();
    EXPECT_TRUE(all_ready);
    EXPECT_EQ(origin.body_bytes_sent(), 32U);
    std::shared_ptr<DataFlowBudget> flows;
    std::shared_ptr<PendingWriteBudget> pending;
    std::shared_ptr<BandwidthBudget> bandwidth;
    {
        std::lock_guard<std::mutex> lock(observation->mutex);
        flows = observation->flows;
        pending = observation->pending;
        bandwidth = observation->bandwidth;
    }
    ASSERT_TRUE(flows);
    ASSERT_TRUE(pending);
    ASSERT_TRUE(bandwidth);
    EXPECT_LE(peak_flows.load(), 2U);
    const auto flow_release_deadline = std::chrono::steady_clock::now() +
        std::chrono::seconds(2);
    while ((flows->active() != 0 || flows->waiting() != 0 ||
            pending->used_bytes() != 0) &&
           std::chrono::steady_clock::now() < flow_release_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(flows->active(), 0U);
    EXPECT_EQ(flows->waiting(), 0U);
    EXPECT_EQ(pending->used_bytes(), 0U);
    EXPECT_LE(pending->peak_bytes(), pending->limit_bytes());
    EXPECT_GT(bandwidth->consumed_bytes(), 96U);
    EXPECT_GE(detail::injection_hit_count(detail::InjectPoint::TransferWriteDelay) -
                  write_delays_before,
              3U);
    std::error_code ec;
    std::filesystem::remove_all(output_dir, ec);
}


TEST(MixedProtocolBudget109aTest, SlowDiskSharedBudgetsAndBackendCapabilityReport) {
    constexpr char http_body[] = "http-109a-budget-payload-0123456";
    constexpr char hls_body[] = "hls-109a-budget-payload-01234567";
    static_assert(sizeof(http_body) - 1 == 32);
    static_assert(sizeof(hls_body) - 1 == 32);

    LocalHttpServer origin;
    origin.add_file("/http109a.bin",
        std::vector<std::uint8_t>(http_body, http_body + sizeof(http_body) - 1),
        "application/octet-stream");
    ASSERT_TRUE(origin.start());

    const std::string playlist = "#EXTM3U\n#EXTINF:1,p\np.ts\n#EXT-X-ENDLIST\n";
    auto hls_fetcher = [&](const std::string& url,
        const protocols::HlsTransferSession::ChunkSink& sink,
        const protocols::HlsTransferSession::Cancelled& cancelled) {
        if (cancelled()) return;
        const std::string data = url.find(".m3u8") != std::string::npos ? playlist : std::string(hls_body, 32);
        ASSERT_TRUE(sink(reinterpret_cast<const std::uint8_t*>(data.data()), data.size()));
    };

    EngineConfig config;
    config.max_concurrent_tasks = 3;
    config.max_active_data_flows = 2;
    config.max_data_flows_per_task = 1;
    config.max_data_flows_per_host = 2;
    config.max_buffered_write_bytes = 64;
    config.write_buffer_low_watermark = 32;
    config.global_speed_burst = 128;
    DownloadEngine engine(config);
    engine.register_handler(protocols::create_http_handler());
    engine.register_handler(std::make_unique<protocols::HLSHandler>(hls_fetcher));
    auto observation = std::make_shared<MixedBudgetObservation>();
    engine.register_handler(std::make_unique<BudgetBtHandler>(observation));

    const auto write_hits_before =
        detail::injection_hit_count(detail::InjectPoint::TransferWriteDelay);
    detail::ScopedInjection slow_disk(detail::InjectPoint::TransferWriteDelay);

    const auto out_dir = std::filesystem::temp_directory_path() /
        ("fmx109a-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(out_dir);
    std::vector<DownloadTask::Ptr> tasks;
    const std::vector<std::string> urls = {
        origin.base_url() + "/http109a.bin",
        origin.base_url() + "/playlist.m3u8",
        "bt-budget://swarm/file109a",
    };
    std::atomic<bool> watching{true};
    std::atomic<size_t> peak_flows{0};
    std::atomic<size_t> peak_pending{0};
    for (size_t i = 0; i < urls.size(); ++i) {
        DownloadOptions options;
        options.resume_enabled = false;
        options.max_connections = 1;
        options.output_directory = out_dir.string();
        options.output_filename = "t" + std::to_string(i) + ".bin";
        auto task = engine.add_task(urls[i], options);
        ASSERT_NE(task, nullptr);
        ASSERT_TRUE(engine.start_task(task->id()));
        tasks.push_back(task);
    }
    std::thread watcher([&] {
        while (watching.load()) {
            std::shared_ptr<DataFlowBudget> fl;
            std::shared_ptr<PendingWriteBudget> pe;
            {
                std::lock_guard<std::mutex> lk(observation->mutex);
                fl = observation->flows; pe = observation->pending;
            }
            if (fl) {
                auto p = peak_flows.load();
                while (p < fl->active() && !peak_flows.compare_exchange_weak(p, fl->active())) {}
            }
            if (pe) {
                auto p = peak_pending.load();
                while (p < pe->used_bytes() && !peak_pending.compare_exchange_weak(p, pe->used_bytes())) {}
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    for (const auto& t : tasks) {
        ASSERT_TRUE(t->wait_for(std::chrono::seconds(30)));
        ASSERT_EQ(t->status(), TaskStatus::Completed) << t->error_message();
        EXPECT_EQ(t->downloaded_bytes(), 32u);
    }
    engine.wait_all();
    watching.store(false);
    watcher.join();

    std::shared_ptr<DataFlowBudget> flows;
    std::shared_ptr<PendingWriteBudget> pending;
    std::shared_ptr<BandwidthBudget> bandwidth;
    {
        std::lock_guard<std::mutex> lk(observation->mutex);
        flows = observation->flows; pending = observation->pending; bandwidth = observation->bandwidth;
    }
    ASSERT_TRUE(flows && pending && bandwidth);
    EXPECT_LE(peak_flows.load(), 2u);
    EXPECT_LE(pending->peak_bytes(), pending->limit_bytes());
    EXPECT_LE(peak_pending.load(), pending->limit_bytes());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((flows->active() != 0 || flows->waiting() != 0 || pending->used_bytes() != 0) &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(flows->active(), 0u);
    EXPECT_EQ(flows->waiting(), 0u);
    EXPECT_EQ(pending->used_bytes(), 0u);
    EXPECT_GT(bandwidth->consumed_bytes(), 0u);
    EXPECT_GE(detail::injection_hit_count(detail::InjectPoint::TransferWriteDelay) - write_hits_before, 3u);

    // record budget capabilities declared at TransferSession layer for the three backends (unsupported items recorded explicitly)
    protocols::HttpHandler http_h;
    TransferSessionParameters hp;
    hp.task = {"cap-http", 1}; hp.generation = 1;
    hp.url = origin.base_url() + "/http109a.bin";
    hp.options.resume_enabled = false;
    auto http_s = http_h.create_session(hp);
    protocols::HLSHandler hls_h(hls_fetcher);
    TransferSessionParameters sp = hp;
    sp.task = {"cap-hls", 2}; sp.url = origin.base_url() + "/playlist.m3u8";
    auto hls_s = hls_h.create_session(sp);
    TransferSessionParameters bp = hp;
    bp.task = {"cap-bt", 3};
    protocols::BitTorrentTransferSession bt_s(bp, [](const TransferSessionParameters&) {
        return std::make_unique<BudgetBtNativeSession>();
    });
    ASSERT_NE(http_s, nullptr);
    ASSERT_NE(hls_s, nullptr);
    const auto hc = http_s->capabilities();
    const auto sc = hls_s->capabilities();
    const auto bc = bt_s.capabilities();
    EXPECT_FALSE(bc.per_flow_budget);
    EXPECT_FALSE(bc.pending_write_backpressure);
    EXPECT_TRUE(bc.session_rate_limit);

    if (const char* report_env = std::getenv("FALCON_WRITE_BUDGET_REPORT")) {
        std::ofstream out(report_env, std::ios::binary | std::ios::trunc);
        auto bstr = [](bool v) { return v ? "true" : "false"; };
        out << "{\n"
            << "  \"item\": \"DLC-109a\",\n"
            << "  \"platform\": \"Windows x64 MSVC Debug\",\n"
            << "  \"shared_limits\": {\n"
            << "    \"max_active_data_flows\": " << config.max_active_data_flows << ",\n"
            << "    \"max_data_flows_per_task\": " << config.max_data_flows_per_task << ",\n"
            << "    \"max_buffered_write_bytes\": " << config.max_buffered_write_bytes << ",\n"
            << "    \"global_speed_burst\": " << config.global_speed_burst << "\n  },\n"
            << "  \"observed\": {\n"
            << "    \"peak_flows\": " << peak_flows.load() << ",\n"
            << "    \"flow_active_end\": " << flows->active() << ",\n"
            << "    \"flow_waiting_end\": " << flows->waiting() << ",\n"
            << "    \"pending_peak_bytes\": " << pending->peak_bytes() << ",\n"
            << "    \"pending_peak_observed_bytes\": " << peak_pending.load() << ",\n"
            << "    \"pending_used_end\": " << pending->used_bytes() << ",\n"
            << "    \"bandwidth_consumed_bytes\": " << bandwidth->consumed_bytes() << "\n  },\n"
            << "  \"budget_support\": {\n"
            << "    \"http\": {\"per_flow_budget\": " << bstr(hc.per_flow_budget)
            << ", \"session_rate_limit\": " << bstr(hc.session_rate_limit)
            << ", \"pending_write_backpressure\": " << bstr(hc.pending_write_backpressure) << "},\n"
            << "    \"hls\": {\"per_flow_budget\": " << bstr(sc.per_flow_budget)
            << ", \"session_rate_limit\": " << bstr(sc.session_rate_limit)
            << ", \"pending_write_backpressure\": " << bstr(sc.pending_write_backpressure) << "},\n"
            << "    \"bittorrent\": {\"per_flow_budget\": " << bstr(bc.per_flow_budget)
            << ", \"session_rate_limit\": " << bstr(bc.session_rate_limit)
            << ", \"pending_write_backpressure\": " << bstr(bc.pending_write_backpressure) << "}\n"
            << "  },\n"
            << "  \"unsupported_notes\": [\n"
            << "    \"BitTorrent per-flow flow lease and core pending-write backpressure are unsupported by design (libtorrent native piece scheduling); session rate limit and wire-byte global bandwidth accounting are supported.\",\n"
            << "    \"BitTorrent native engine in this budget stress fixture is driven via BitTorrentTransferSession adapter (native fake driver), while HTTP and HLS use real handler sessions.\"\n"
            << "  ]\n"
            << "}\n";
    }

    std::error_code ec;
    std::filesystem::remove_all(out_dir, ec);
}

} // namespace
#endif  // FALCON_ENABLE_HLS

TEST(LocalHttpTestSource, SwitchesResponseModesAndRecordsRangeRequests) {
    LocalHttpServer server;
    const std::string payload = "0123456789";
    server.add_file("/fixed.bin",
                    std::vector<std::uint8_t>(payload.begin(), payload.end()),
                    "application/octet-stream");
    ASSERT_TRUE(server.start());

    const auto body_of = [](const std::string& response) {
        const auto separator = response.find("\r\n\r\n");
        return separator == std::string::npos
            ? std::string{} : response.substr(separator + 4);
    };
    const auto header_value = [](const std::string& response,
                                 const std::string& name) {
        const auto start = response.find(name + ": ");
        if (start == std::string::npos) return std::string{};
        const auto value_start = start + name.size() + 2;
        const auto end = response.find("\r\n", value_start);
        return response.substr(value_start, end - value_start);
    };

    const auto full = server.request("/fixed.bin");
    EXPECT_NE(full.find("HTTP/1.1 200 OK"), std::string::npos);
    EXPECT_EQ(body_of(full), payload);

    const auto partial = server.request("/fixed.bin", "bytes=2-5");
    EXPECT_NE(partial.find("HTTP/1.1 206 Partial Content"), std::string::npos);
    EXPECT_NE(partial.find("Content-Range: bytes 2-5/10"), std::string::npos);
    EXPECT_EQ(body_of(partial), "2345");

    server.set_response_mode(LocalHttpServer::ResponseMode::DisconnectMidBody);
    const auto disconnected = server.request("/fixed.bin");
    EXPECT_NE(disconnected.find("HTTP/1.1 200 OK"), std::string::npos);
    const auto declared_length = static_cast<std::size_t>(
        std::stoull(header_value(disconnected, "Content-Length")));
    EXPECT_LT(body_of(disconnected).size(), declared_length);

    server.set_response_mode(LocalHttpServer::ResponseMode::ChangeVersion);
    const auto version_one = server.request("/fixed.bin");
    const auto version_two = server.request("/fixed.bin");
    EXPECT_NE(header_value(version_one, "ETag"), header_value(version_two, "ETag"));
    EXPECT_EQ(body_of(version_one).size(), body_of(version_two).size());
    EXPECT_NE(body_of(version_one), body_of(version_two));

    EXPECT_EQ(server.request_count(), 5U);
    const auto ranges = server.requested_ranges();
    ASSERT_EQ(ranges.size(), 5U);
    EXPECT_TRUE(ranges[0].empty());
    EXPECT_EQ(ranges[1], "bytes=2-5");
}

namespace {

std::string sha256_hex(const std::vector<std::uint8_t>& bytes) {
#ifdef FALCON_ENABLE_OPENSSL
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    if (!context) return {};
    unsigned char digest[EVP_MAX_MD_SIZE]{};
    unsigned int digest_size = 0;
    const bool ok = EVP_DigestInit_ex(context, EVP_sha256(), nullptr) == 1 &&
        EVP_DigestUpdate(context, bytes.data(), bytes.size()) == 1 &&
        EVP_DigestFinal_ex(context, digest, &digest_size) == 1;
    EVP_MD_CTX_free(context);
    if (!ok) return {};
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(digest_size * 2);
    for (unsigned int i = 0; i < digest_size; ++i) {
        out.push_back(hex[digest[i] >> 4]);
        out.push_back(hex[digest[i] & 0x0f]);
    }
    return out;
#else
    (void)bytes;
    return {};
#endif
}

struct DownloadBaselineRow {
    std::string path;
    std::string egress_mode;
    std::size_t repetition = 0;
    std::size_t payload_bytes = 0;
    std::size_t connections = 0;
    std::size_t minimum_segment_size = 0;
    bool multi_source = false;
    std::int64_t elapsed_ms = 0;
    std::string expected_sha256;
    std::string output_sha256;
    std::size_t requests = 0;
    std::size_t request_body_bytes = 0;
    std::size_t primary_bytes = 0;
    std::size_t mirror_bytes = 0;
    bool succeeded = false;
    std::string error;
};

struct ScopedBaselineDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("fdb-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    ScopedBaselineDirectory() { std::filesystem::create_directories(path); }
    ~ScopedBaselineDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

bool run_download_baseline(const std::string& label,
                           const DownloadOptions& options,
                           const std::vector<std::uint8_t>& payload,
                           const std::string& expected_hash,
                           const std::filesystem::path& output_dir,
                           LocalHttpServer& primary,
                           LocalHttpServer& mirror,
                           const std::string& primary_path,
                           DownloadBaselineRow& row,
                           std::string& error) {
    row.path = label;
    row.payload_bytes = payload.size();
    const auto request_start = primary.request_count() + mirror.request_count();
    const auto primary_start = primary.body_bytes_sent();
    const auto mirror_start = mirror.body_bytes_sent();
    const auto start = std::chrono::steady_clock::now();

    auto capture_traffic = [&] {
        row.requests = primary.request_count() + mirror.request_count() - request_start;
        row.primary_bytes = primary.body_bytes_sent() - primary_start;
        row.mirror_bytes = mirror.body_bytes_sent() - mirror_start;
        row.request_body_bytes = row.primary_bytes + row.mirror_bytes;
    };

    row.connections = options.max_connections;
    row.minimum_segment_size = options.min_segment_size;
    row.multi_source = options.pull_multi_source;
    row.expected_sha256 = expected_hash;
    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());
    DownloadOptions task_options = options;
    task_options.expected_sha256 = expected_hash;
    task_options.output_directory = output_dir.string();
    task_options.output_filename = label + ".bin";
    auto task = engine.add_task(primary.base_url() + primary_path, task_options);
    if (!task) {
        error = label + ": engine rejected source URL";
        row.error = error;
        row.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        capture_traffic();
        return false;
    }
    FileInfo file_info = task->file_info();
    file_info.expected_sha256 = expected_hash;
    task->set_file_info(file_info);

    if (!engine.start_task(task->id()) ||
        !task->wait_for(std::chrono::minutes(2))) {
        error = label + ": task did not finish";
        row.error = error;
        row.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        capture_traffic();
        return false;
    }
    row.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    capture_traffic();
    if (task->status() != TaskStatus::Completed) {
        error = label + ": download failed: " + task->error_message();
        row.error = error;
        return false;
    }

    std::ifstream input(task->output_path(), std::ios::binary);
    std::vector<std::uint8_t> output((std::istreambuf_iterator<char>(input)),
                                     std::istreambuf_iterator<char>());
    row.output_sha256 = sha256_hex(output);
    if (output != payload || row.output_sha256 != expected_hash) {
        error = label + ": output bytes or SHA-256 differ from the fixed source";
        row.error = error;
        return false;
    }
    row.succeeded = true;
    return true;
}

bool run_provider_contract_download(const std::string& url,
                                   const DownloadOptions& options,
                                   const std::vector<std::uint8_t>& payload,
                                   const std::string& expected_hash,
                                   const std::filesystem::path& output_dir,
                                   std::string& error) {
    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());
    DownloadOptions task_options = options;
    task_options.output_directory = output_dir.string();
    task_options.output_filename = "provider-contract.bin";
    // The native TransferSession path carries the caller digest in options
    // (DLC-058a); the FileInfo assignment below keeps the legacy path too.
    task_options.expected_sha256 = expected_hash;
    auto task = engine.add_task(url, task_options);
    if (!task) {
        error = "engine rejected provider contract source URL";
        return false;
    }
    FileInfo info = task->file_info();
    info.expected_sha256 = expected_hash;
    task->set_file_info(info);
    if (!engine.start_task(task->id()) || !task->wait_for(std::chrono::seconds(30))) {
        error = "provider contract task did not finish";
        return false;
    }
    if (task->status() != TaskStatus::Completed) {
        error = "provider contract download failed: " + task->error_message();
        return false;
    }
    std::ifstream input(task->output_path(), std::ios::binary);
    std::vector<std::uint8_t> output((std::istreambuf_iterator<char>(input)),
                                     std::istreambuf_iterator<char>());
    if (output != payload || sha256_hex(output) != expected_hash) {
        error = "provider contract output differs from the expected bytes";
        return false;
    }
    return true;
}

} // namespace

TEST(DownloadBaselineTest, RecordsSinglePickOneAndShardedPathsAcrossEgressModes) {
#ifndef FALCON_ENABLE_OPENSSL
    GTEST_SKIP() << "Baseline integrity comparison requires OpenSSL SHA-256";
#else
    if (!env_truthy("FALCON_RUN_DOWNLOAD_BENCHMARK")) {
        GTEST_SKIP() << "Set FALCON_RUN_DOWNLOAD_BENCHMARK=1 to run the timed baseline";
    }
    constexpr std::size_t payload_size = 64 * 1024 * 1024 + 137;
    constexpr std::size_t pick_one_payload_size = 4 * 1024 * 1024 + 137;
    constexpr std::size_t egress_bytes_per_second = 16 * 1024 * 1024;
    constexpr std::size_t repetitions = 3;
    std::vector<std::uint8_t> payload(payload_size);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 31 + 17) % 251);
    }
    const auto expected_hash = sha256_hex(payload);
    ASSERT_EQ(expected_hash.size(), 64U);
    std::vector<std::uint8_t> pick_one_payload(pick_one_payload_size);
    for (std::size_t i = 0; i < pick_one_payload.size(); ++i) {
        pick_one_payload[i] = static_cast<std::uint8_t>((i * 19 + 7) % 239);
    }
    const auto pick_one_hash = sha256_hex(pick_one_payload);
    ASSERT_EQ(pick_one_hash.size(), 64U);
    ScopedBaselineDirectory output_dir;

    std::vector<DownloadBaselineRow> rows;
    DownloadOptions single;
    single.max_connections = 1;
    DownloadOptions segmented = single;
    segmented.max_connections = 4;
    DownloadOptions multi = segmented;
    multi.pull_multi_source = true;
    single.timeout_seconds = 30;
    single.min_segment_size = 2 * 1024 * 1024;
    segmented = single;
    segmented.max_connections = 4;
    multi = segmented;
    multi.pull_multi_source = true;

    std::vector<std::string> failures;
    for (const auto& egress_mode : {std::string("shared"), std::string("independent")}) {
        LocalHttpServer primary;
        LocalHttpServer mirror;
        primary.add_file("/file.bin", payload, "application/octet-stream");
        mirror.add_file("/mirror.bin", payload, "application/octet-stream");
        primary.add_file("/small.bin", pick_one_payload, "application/octet-stream");
        mirror.add_file("/small-mirror.bin", pick_one_payload,
                        "application/octet-stream");
        if (egress_mode == "shared") {
            auto shared_egress = std::make_shared<TestEgressLimiter>(
                egress_bytes_per_second);
            primary.set_egress_limiter(shared_egress);
            mirror.set_egress_limiter(shared_egress);
        } else {
            primary.set_egress_limiter(std::make_shared<TestEgressLimiter>(
                egress_bytes_per_second));
            mirror.set_egress_limiter(std::make_shared<TestEgressLimiter>(
                egress_bytes_per_second));
        }
        ASSERT_TRUE(primary.start());
        ASSERT_TRUE(mirror.start());

        for (std::size_t repetition = 1; repetition <= repetitions; ++repetition) {
            const std::array<std::pair<std::string, DownloadOptions>, 3> cases = {{
                {"single_connection_64m", single},
                {"single_source_segmented_64m", segmented},
                {"multi_source_sharded_64m", multi},
            }};
            for (const auto& test_case : cases) {
                DownloadBaselineRow row;
                row.egress_mode = egress_mode;
                row.repetition = repetition;
                const auto label = egress_mode + "_" + test_case.first + "_" +
                                   std::to_string(repetition);
                std::string error;
                if (test_case.second.pull_multi_source) {
                    falcon::protocols::set_pull_source_provider(
                        [&](const std::string& hash) {
                            return hash == expected_hash
                                ? std::vector<std::string>{mirror.base_url() + "/mirror.bin"}
                                : std::vector<std::string>{};
                        });
                }
                const bool success = run_download_baseline(label, test_case.second,
                    payload, expected_hash, output_dir.path, primary, mirror,
                    "/file.bin", row, error);
                falcon::protocols::set_pull_source_provider({});
                row.path = test_case.first;
                rows.push_back(row);
                if (!success) failures.push_back(error);
            }

            DownloadOptions small_single = single;
            DownloadOptions small_segmented = segmented;
            DownloadOptions small_pick_one = single;
            small_pick_one.pull_multi_source = true;
            const std::array<std::pair<std::string, DownloadOptions>, 3> small_cases = {{
                {"single_connection_4m", small_single},
                {"single_source_segmented_4m", small_segmented},
                {"multi_source_pick_one_4m", small_pick_one},
            }};
            for (const auto& test_case : small_cases) {
                DownloadBaselineRow row;
                row.egress_mode = egress_mode;
                row.repetition = repetition;
                const auto label = egress_mode + "_" + test_case.first + "_" +
                                   std::to_string(repetition);
                std::string error;
                if (test_case.second.pull_multi_source) {
                    falcon::protocols::set_pull_source_provider(
                        [&](const std::string& hash) {
                            return hash == pick_one_hash
                                ? std::vector<std::string>{mirror.base_url() + "/small-mirror.bin"}
                                : std::vector<std::string>{};
                        });
                }
                const bool success = run_download_baseline(label, test_case.second,
                    pick_one_payload, pick_one_hash, output_dir.path, primary, mirror,
                    "/small.bin", row, error);
                falcon::protocols::set_pull_source_provider({});
                row.path = test_case.first;
                rows.push_back(row);
                if (!success) failures.push_back(error);
            }
        }
        primary.stop();
        mirror.stop();
    }

    const auto report = std::filesystem::current_path() /
                        "docs" / "performance" / "download-baseline-2026-12.csv";
    std::filesystem::create_directories(report.parent_path());
    std::ofstream output(report, std::ios::trunc);
    ASSERT_TRUE(output.is_open()) << "cannot write baseline artifact: " << report.string();
    output << "record_type,egress_mode,path,repetition,payload_bytes,max_connections,min_segment_size,"
              "pull_multi_source,elapsed_ms,success,extra_bytes,expected_sha256,"
              "output_sha256,requests,request_body_bytes,primary_bytes,mirror_bytes,"
              "median_ms,p95_ms,mean_extra_bytes,failure_rate\n";
    for (const auto& row : rows) {
        const auto extra_bytes = row.request_body_bytes > row.payload_bytes
            ? row.request_body_bytes - row.payload_bytes : 0;
        output << "sample," << row.egress_mode << ',' << row.path << ','
               << row.repetition << ',' << row.payload_bytes << ',' << row.connections << ','
               << row.minimum_segment_size << ',' << (row.multi_source ? "true" : "false")
               << ',' << row.elapsed_ms << ',' << (row.succeeded ? "true" : "false")
               << ',' << extra_bytes << ',' << row.expected_sha256 << ','
               << row.output_sha256 << ',' << row.requests << ','
               << row.request_body_bytes << ',' << row.primary_bytes << ','
               << row.mirror_bytes << ",,,,\n";
    }

    for (const auto& egress_mode : {std::string("shared"), std::string("independent")}) {
        for (const auto& path : {std::string("single_connection_64m"),
                                 std::string("single_source_segmented_64m"),
                                 std::string("multi_source_sharded_64m"),
                                 std::string("single_connection_4m"),
                                 std::string("single_source_segmented_4m"),
                                 std::string("multi_source_pick_one_4m")}) {
            std::vector<std::int64_t> elapsed;
            std::size_t failed = 0;
            std::size_t extra_total = 0;
            std::size_t samples = 0;
            std::size_t payload_bytes = 0;
            std::string group_hash;
            for (const auto& row : rows) {
                if (row.egress_mode != egress_mode || row.path != path) continue;
                ++samples;
                payload_bytes = row.payload_bytes;
                group_hash = row.expected_sha256;
                if (row.succeeded) elapsed.push_back(row.elapsed_ms);
                else ++failed;
                const auto extra = row.request_body_bytes > row.payload_bytes
                    ? row.request_body_bytes - row.payload_bytes : 0;
                extra_total += extra;
            }
            std::sort(elapsed.begin(), elapsed.end());
            const auto median = elapsed.empty() ? 0 : elapsed[elapsed.size() / 2];
            const auto p95_index = elapsed.empty() ? 0 :
                std::min(elapsed.size() - 1,
                    static_cast<std::size_t>(std::ceil(0.95 * elapsed.size())) - 1);
            const auto p95 = elapsed.empty() ? 0 : elapsed[p95_index];
            const auto mean_extra = samples == 0 ? 0 : extra_total / samples;
            const double failure_rate = samples == 0 ? 0.0 :
                static_cast<double>(failed) / samples;
            output << "summary," << egress_mode << ',' << path << ",0,"
                   << payload_bytes << ",0,0,false,0,"
                   << (failed == 0 ? "true" : "false") << ",0," << group_hash
                   << ",,0,0,0,0," << median << ',' << p95 << ',' << mean_extra
                   << ',' << failure_rate << '\n';
        }
    }
    output.close();
    std::cout << "HTTP download baseline saved to " << report.string()
              << " (" << rows.size() << " samples, rate="
              << egress_bytes_per_second << " B/s)\n";
    EXPECT_TRUE(failures.empty()) << (failures.empty() ? std::string{} : failures.front());
#endif
}

TEST(SourceProviderContractTest, DiscoveryTimeoutFallsBackToTaskUrl) {
#ifndef FALCON_ENABLE_OPENSSL
    GTEST_SKIP() << "Provider fallback test requires SHA-256 integrity verification";
#else
    const std::vector<std::uint8_t> payload{'f', 'a', 'l', 'l', 'b', 'a', 'c', 'k'};
    const auto expected_hash = sha256_hex(payload);
    ScopedBaselineDirectory output_dir;
    LocalHttpServer origin;
    origin.add_file("/file.bin", payload, "application/octet-stream");
    ASSERT_TRUE(origin.start());

    DownloadOptions options;
    options.pull_multi_source = true;
    options.timeout_seconds = 5;
    falcon::protocols::set_pull_source_provider(
        [](const std::string&) -> std::vector<std::string> {
            throw std::runtime_error("simulated source discovery timeout");
        });
    std::string error;
    const bool ok = run_provider_contract_download(
        origin.base_url() + "/file.bin", options, payload, expected_hash,
        output_dir.path, error);
    falcon::protocols::set_pull_source_provider({});
    ASSERT_TRUE(ok) << error;
    EXPECT_GT(origin.request_count(), 0U);
#endif
}

TEST(SourceProviderContractTest, PrivateTaskHeadersNeverReachDiscoveredMirror) {
#ifndef FALCON_ENABLE_OPENSSL
    GTEST_SKIP() << "Provider privacy test requires SHA-256 integrity verification";
#else
    // Above the default 1 MiB shard threshold so the multi-source plan is
    // actually engaged and the discovered mirror receives requests; a tiny
    // 7-byte payload legitimately stays on the single-origin path, which
    // would make this privacy assertion vacuous.
    std::vector<std::uint8_t> payload(2 * 1024 * 1024 + 7);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 31 + 7) % 251);
    }
    const auto expected_hash = sha256_hex(payload);
    ScopedBaselineDirectory output_dir;
    LocalHttpServer origin;
    LocalHttpServer mirror;
    origin.add_file("/file.bin", payload, "application/octet-stream");
    mirror.add_file("/mirror.bin", payload, "application/octet-stream");
    ASSERT_TRUE(origin.start());
    ASSERT_TRUE(mirror.start());

    DownloadOptions options;
    options.pull_multi_source = true;
    options.timeout_seconds = 5;
    options.headers["Authorization"] = "Bearer private-origin-token";
    options.headers["Cookie"] = "session=private-origin-cookie";
    options.headers["X-Private-Token"] = "private-origin-header";
    int discovery_calls = 0;
    falcon::protocols::set_pull_source_provider(
        [&](const std::string& hash) {
            ++discovery_calls;
            EXPECT_EQ(hash, expected_hash);
            return std::vector<std::string>{mirror.base_url() + "/mirror.bin"};
        });
    std::string error;
    const bool ok = run_provider_contract_download(
        origin.base_url() + "/file.bin", options, payload, expected_hash,
        output_dir.path, error);
    falcon::protocols::set_pull_source_provider({});
    ASSERT_TRUE(ok) << error;
    EXPECT_EQ(discovery_calls, 1) << "discovery must see the caller digest";

    const auto mirror_headers = mirror.received_headers();
    ASSERT_FALSE(mirror_headers.empty());  // probe reaches every candidate
    for (const auto& headers : mirror_headers) {
        EXPECT_EQ(headers.count("authorization"), 0U);
        EXPECT_EQ(headers.count("cookie"), 0U);
        EXPECT_EQ(headers.count("x-private-token"), 0U);
    }
#endif
}

class DownloadIntegrationTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Create test directory
        test_dir_ = make_unique_test_dir("falcon_test");
        std::filesystem::create_directories(test_dir_);
    }

    void TearDown() override {
        // Clean up test directory
        std::error_code ec;
        std::filesystem::remove_all(test_dir_, ec);
    }

    std::filesystem::path test_dir_;
};

TEST_F(DownloadIntegrationTest, LocalHttpDownloadFile) {
    if (!env_truthy("FALCON_RUN_INTEGRATION_TESTS")) {
        GTEST_SKIP() << "Set FALCON_RUN_INTEGRATION_TESTS=1 to enable local HTTP integration tests";
    }

    LocalHttpServer server;
    const std::string payload = R"({"hello":"world"})";
    server.add_file("/test.json",
                    std::vector<std::uint8_t>(payload.begin(), payload.end()),
                    "application/json");
    ASSERT_TRUE(server.start());

    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());

    DownloadOptions options;
    options.output_directory = test_dir_.string();
    options.output_filename = "test_download.json";
    options.max_connections = 1;
    options.timeout_seconds = 10;
    options.resume_enabled = false;

    std::string url = server.base_url() + "/test.json";
    auto task = engine.add_task(url, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    ASSERT_TRUE(task->wait_for(std::chrono::seconds(40)));
    EXPECT_EQ(task->status(), TaskStatus::Completed);

    std::filesystem::path output_file = test_dir_ / "test_download.json";
    ASSERT_TRUE(std::filesystem::exists(output_file));

    std::ifstream file(output_file);
    std::string content((std::istreambuf_iterator<char>(file)),
                        std::istreambuf_iterator<char>());
    EXPECT_NE(content.find("\"hello\""), std::string::npos);
}

TEST_F(DownloadIntegrationTest, LocalHttpSegmentedDownloadFile) {
    if (!env_truthy("FALCON_RUN_INTEGRATION_TESTS")) {
        GTEST_SKIP() << "Set FALCON_RUN_INTEGRATION_TESTS=1 to enable local HTTP integration tests";
    }

    LocalHttpServer server;

    std::vector<std::uint8_t> payload(512 * 1024);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>(i % 251);
    }

    server.add_file("/blob.bin", payload, "application/octet-stream");
    ASSERT_TRUE(server.start());

    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());

    DownloadOptions options;
    options.output_directory = test_dir_.string();
    options.output_filename = "blob.bin";
    options.max_connections = 4;
    options.min_segment_size = 64 * 1024;
    options.timeout_seconds = 10;
    options.resume_enabled = false;

    std::string url = server.base_url() + "/blob.bin";
    auto task = engine.add_task(url, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    ASSERT_TRUE(task->wait_for(std::chrono::seconds(40)));
    EXPECT_EQ(task->status(), TaskStatus::Completed);

    std::filesystem::path output_file = test_dir_ / "blob.bin";
    ASSERT_TRUE(std::filesystem::exists(output_file));
    EXPECT_EQ(std::filesystem::file_size(output_file), payload.size());

    std::ifstream file(output_file, std::ios::binary);
    std::vector<std::uint8_t> downloaded((std::istreambuf_iterator<char>(file)),
                                         std::istreambuf_iterator<char>());

    ASSERT_EQ(downloaded.size(), payload.size());
    EXPECT_EQ(std::memcmp(downloaded.data(), payload.data(), payload.size()), 0);
}

TEST_F(DownloadIntegrationTest, HttpDownloadFile) {
    if (!env_truthy("FALCON_RUN_NETWORK_TESTS")) {
        GTEST_SKIP() << "Set FALCON_RUN_NETWORK_TESTS=1 to enable external network tests";
    }

    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());

    DownloadOptions options;
    options.output_directory = test_dir_.string();
    options.output_filename = "test_download.json";
    options.max_connections = 1;
    options.timeout_seconds = 30;
    options.resume_enabled = false;

    // Test with httpbin.org
    std::string url = "https://httpbin.org/json";
    auto task = engine.add_task(url, options);

    ASSERT_NE(task, nullptr);
    EXPECT_EQ(task->id(), 1);
    EXPECT_EQ(task->url(), url);
    EXPECT_EQ(task->status(), TaskStatus::Pending);

    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));

    // Check result
    EXPECT_EQ(task->status(), TaskStatus::Completed);

    // Verify file exists
    std::filesystem::path output_file = test_dir_ / "test_download.json";
    EXPECT_TRUE(std::filesystem::exists(output_file));

    // Check file size (httpbin.org/json returns known content)
    auto file_size = std::filesystem::file_size(output_file);
    EXPECT_GT(file_size, 0);

    // Verify content
    std::ifstream file(output_file);
    std::string content((std::istreambuf_iterator<char>(file)),
                        std::istreambuf_iterator<char>());
    EXPECT_FALSE(content.empty());
    EXPECT_TRUE(content.find("\"slideshow\"") != std::string::npos);
}

TEST_F(DownloadIntegrationTest, MultipleDownloads) {
    if (!env_truthy("FALCON_RUN_NETWORK_TESTS")) {
        GTEST_SKIP() << "Set FALCON_RUN_NETWORK_TESTS=1 to enable external network tests";
    }

    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());

    DownloadOptions options;
    options.output_directory = test_dir_.string();
    options.max_connections = 2;
    options.timeout_seconds = 30;
    options.resume_enabled = false;

    std::vector<std::string> urls = {
        "https://httpbin.org/uuid",
        "https://httpbin.org/ip",
        "https://httpbin.org/user-agent"
    };

    std::vector<std::string> filenames = {
        "uuid.json",
        "ip.json",
        "user-agent.json"
    };

    std::vector<DownloadTask::Ptr> tasks;

    // Add multiple tasks
    for (size_t i = 0; i < urls.size(); ++i) {
        options.output_filename = filenames[i];
        auto task = engine.add_task(urls[i], options);
        ASSERT_NE(task, nullptr);
        ASSERT_TRUE(engine.start_task(task->id()));
        tasks.push_back(task);
    }

    // Wait for all to complete
    for (auto& task : tasks) {
        ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
        EXPECT_EQ(task->status(), TaskStatus::Completed);

        // Verify file exists
        std::filesystem::path output_file = test_dir_ / filenames[task->id() - 1];
        EXPECT_TRUE(std::filesystem::exists(output_file));
        EXPECT_GT(std::filesystem::file_size(output_file), 0);
    }
}

TEST_F(DownloadIntegrationTest, PauseAndResume) {
    if (!env_truthy("FALCON_RUN_NETWORK_TESTS")) {
        GTEST_SKIP() << "Set FALCON_RUN_NETWORK_TESTS=1 to enable external network tests";
    }

    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());

    DownloadOptions options;
    options.output_directory = test_dir_.string();
    options.output_filename = "pause_test.bin";
    options.max_connections = 1;
    options.timeout_seconds = 30;
    options.resume_enabled = true;

    // Use a larger file for pause/resume test
    std::string url = "https://httpbin.org/bytes/1024"; // 1KB file
    auto task = engine.add_task(url, options);

    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    // Wait a bit then pause
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_TRUE(engine.pause_task(task->id()));
    EXPECT_EQ(task->status(), TaskStatus::Paused);

    // Verify partial file exists
    std::filesystem::path output_file = test_dir_ / "pause_test.bin";
    if (std::filesystem::exists(output_file)) {
        auto partial_size = std::filesystem::file_size(output_file);
        EXPECT_GT(partial_size, 0);
        EXPECT_LT(partial_size, 1024);
    }

    // Resume
    EXPECT_TRUE(engine.resume_task(task->id()));

    // Wait for completion
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));

    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_TRUE(std::filesystem::exists(output_file));
    EXPECT_EQ(std::filesystem::file_size(output_file), 1024);
}

TEST_F(DownloadIntegrationTest, CancelDownload) {
    if (!env_truthy("FALCON_RUN_NETWORK_TESTS")) {
        GTEST_SKIP() << "Set FALCON_RUN_NETWORK_TESTS=1 to enable external network tests";
    }

    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());

    DownloadOptions options;
    options.output_directory = test_dir_.string();
    options.output_filename = "cancel_test.bin";
    options.max_connections = 1;
    options.timeout_seconds = 30;

    // Use a large file
    std::string url = "https://httpbin.org/bytes/1048576"; // 1MB file
    auto task = engine.add_task(url, options);

    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));

    // Wait a bit then cancel
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_TRUE(engine.cancel_task(task->id()));
    EXPECT_EQ(task->status(), TaskStatus::Cancelled);

    // File might exist but should be incomplete
    std::filesystem::path output_file = test_dir_ / "cancel_test.bin";
    if (std::filesystem::exists(output_file)) {
        auto file_size = std::filesystem::file_size(output_file);
        EXPECT_LT(file_size, 1048576);
    }
}

TEST_F(DownloadIntegrationTest, GetStatistics) {
    if (!env_truthy("FALCON_RUN_NETWORK_TESTS")) {
        GTEST_SKIP() << "Set FALCON_RUN_NETWORK_TESTS=1 to enable external network tests";
    }

    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());

    DownloadOptions options;
    options.output_directory = test_dir_.string();
    options.max_connections = 2;
    options.timeout_seconds = 30;

    // Add some tasks
    std::vector<std::string> urls = {
        "https://httpbin.org/uuid",
        "https://httpbin.org/ip",
        "https://httpbin.org/user-agent"
    };

    for (const auto& url : urls) {
        auto task = engine.add_task(url, options);
        ASSERT_NE(task, nullptr);
    }

    // Get statistics
    auto tasks = engine.get_all_tasks();
    EXPECT_EQ(tasks.size(), 3);

    auto active_tasks = engine.get_active_tasks();
    EXPECT_GE(active_tasks.size(), 0);

    auto total_speed = engine.get_total_speed();
    EXPECT_GE(total_speed, 0);
}
