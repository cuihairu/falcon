// Falcon Download Integration Tests
// Copyright (c) 2025 Falcon Project

#include <falcon/download_engine.hpp>
#include <falcon/download_options.hpp>
#include <csignal>
#include <gtest/gtest.h>

// HTTP handler factory for V1 engine tests
#include "../../plugins/http/http_handler.hpp"

#include <fstream>
#include <filesystem>
#include <future>
#include <thread>
#include <chrono>
#include <atomic>
#include <cstdlib>
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstring>
#include <chrono>
#include <sstream>
#include <unordered_map>
#include <vector>
#include <mutex>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#include <sys/socket.h>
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

    std::size_t request_count() const noexcept { return request_count_.load(); }

    std::vector<std::string> requested_ranges() const {
        std::lock_guard<std::mutex> lock(request_mutex_);
        return requested_ranges_;
    }

    bool start() {
        stop();

#ifdef _WIN32
        WSADATA wsa{};
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            return false;
        }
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
            close_socket(listen_fd_);
            listen_fd_ = -1;
        }

        if (accept_thread_.joinable()) {
            accept_thread_.join();
        }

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

    static void cleanup_winsock() {
#ifdef _WIN32
        WSACleanup();
#endif
    }

    void accept_loop() {
        while (running_.load()) {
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
    }

    static bool recv_until(int fd, std::string& out, const char* needle, std::size_t max_bytes) {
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
            (void)send_all(fd, reinterpret_cast<const char*>(begin), to_send);
        }

        close_socket(fd);
    }

    std::atomic<bool> running_{false};
    int listen_fd_ = -1;
    std::uint16_t port_ = 0;
    std::thread accept_thread_;
    std::vector<std::thread> client_threads_;
    std::unordered_map<std::string, Route> routes_;
    std::atomic<ResponseMode> mode_{ResponseMode::Normal};
    std::atomic<std::size_t> request_count_{0};
    std::atomic<std::size_t> version_request_count_{0};
    mutable std::mutex request_mutex_;
    std::vector<std::string> requested_ranges_;
};

} // namespace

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
