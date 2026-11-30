/**
 * @file incremental_download_test_common.hpp
 * @brief 增量下载测试共享基建（fixture / 回环服务器 / 内容生成）
 *
 * 由拆分前的 incremental_download_test.cpp 抽出，供
 * incremental_download_test{,_part2,_part3}.cpp 三个 TU 共用。
 * 匿名 namespace 实体在每个 TU 各有一份内部副本。
 * @author Falcon Team
 */
#pragma once

#include <csignal>
#include <gtest/gtest.h>
#include <falcon/protocols/incremental_download.hpp>
#include <falcon/detail/injection.hpp>
#include <falcon/types.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <cstdio>
#include <random>
#include <chrono>
#include <cstddef>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
// Windows 缺少 POSIX socket 语义的符号，测试服务器代码统一走这些别名
#include <cstddef> // std::ptrdiff_t（MSVC 不经其他头传递提供）
using ssize_t = std::ptrdiff_t;
#define SHUT_WR SD_SEND
#define CLOSE_SOCKET(fd) closesocket(fd)
// socket()/bind() 前必须初始化 Winsock，否则 socket() 返回 INVALID_SOCKET
static void ensure_winsock_started() {
    static std::once_flag once;
    std::call_once(once, []() {
        WSADATA data{};
        WSAStartup(MAKEWORD(2, 2), &data);
    });
}
#else
static void ensure_winsock_started() {}
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define CLOSE_SOCKET(fd) close(fd)
#endif

#include <atomic>
#include <mutex>
#include <thread>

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
}  // namespace

class IncrementalDownloadTest : public ::testing::Test {
protected:
    void SetUp() override {
        auto base = std::filesystem::temp_directory_path();
        auto unique = std::to_string(static_cast<unsigned long long>(
            std::chrono::steady_clock::now().time_since_epoch().count()));
        testDir_ = (base / ("falcon_test_" + unique)).string();
        std::filesystem::create_directories(testDir_);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(testDir_, ec);
    }

    // 创建测试文件
    std::string createTestFile(const std::string& name, size_t size) {
        std::string path = testDir_ + "/" + name;
        std::ofstream file(path, std::ios::binary);

        std::random_device rd;
        std::mt19937 gen(rd());
        std::uniform_int_distribution<int> dis(0, 255);

        std::vector<uint8_t> data(size);
        for (auto& byte : data) {
            byte = static_cast<uint8_t>(dis(gen));
        }

        file.write(reinterpret_cast<const char*>(data.data()),
                   static_cast<std::streamsize>(data.size()));
        file.close();

        return path;
    }

    std::string testDir_;
};

namespace {

/// 支持文件 + 哈希列表两条路由的极简本地服务器
class IncrementalTestServer {
public:
    bool start(const std::string& file_body, const std::string& hash_list) {
        body_ = file_body;
        hash_list_ = hash_list;

        ensure_winsock_started();
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (listen_fd_ < 0) return false;

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = 0;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(listen_fd_, 8) != 0) {
            CLOSE_SOCKET(listen_fd_);
            listen_fd_ = -1;
            return false;
        }

        sockaddr_in bound{};
        socklen_t len = sizeof(bound);
        if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&bound), &len) != 0) {
            stop();
            return false;
        }
        port_ = ntohs(bound.sin_port);

        thread_ = std::thread([this] { serve_loop(); });
        return true;
    }

    uint16_t port() const { return port_; }

    /// Range 请求短传：声明的 Content-Range 不变，实际只发一半
    /// （Content-Length 与实际字节一致，curl 判 CURLE_OK，由调用方
    /// 的尺寸校验兜底——Range 尺寸不匹配失败路由）
    void set_range_short(bool v) { range_short_ = v; }

    /// Range 请求投毒：尺寸正确但每个字节翻转（0xFF XOR）——
    /// 尺寸校验通过、分块哈希校验必须拦下（数据损坏路由）
    void set_corrupt_ranges(bool v) { corrupt_ranges_ = v; }

    ~IncrementalTestServer() { stop(); }

private:
    void serve_loop() {
        while (listen_fd_ >= 0) {
#ifdef _WIN32
            WSAPOLLFD pfd{};
            pfd.fd = static_cast<SOCKET>(listen_fd_);
            pfd.events = POLLIN;
            pfd.revents = 0;
            if (WSAPoll(&pfd, 1, 5000) <= 0) return;
#else
            struct pollfd pfd;
            pfd.fd = listen_fd_;
            pfd.events = POLLIN;
            pfd.revents = 0;
            if (::poll(&pfd, 1, 5000) <= 0) return;
#endif
            const int conn = static_cast<int>(::accept(listen_fd_, nullptr, nullptr));
            if (conn < 0) return;
            handle_connection(conn);
        }
    }

    static void send_all(int conn, const std::string& data) {
        std::size_t off = 0;
        while (off < data.size()) {
            const ssize_t n = ::send(conn, data.data() + off, data.size() - off, 0);
            if (n <= 0) return;
            off += static_cast<std::size_t>(n);
        }
    }

    void handle_connection(int conn) {
        std::string request;
        char buf[4096];
        while (request.find("\r\n\r\n") == std::string::npos) {
            const ssize_t n = ::recv(conn, buf, sizeof(buf), 0);
            if (n <= 0) {
                CLOSE_SOCKET(conn);
                return;
            }
            request.append(buf, static_cast<std::size_t>(n));
        }

        const auto path_begin = request.find(' ') + 1;
        const auto path_end = request.find(' ', path_begin);
        const std::string path = request.substr(path_begin, path_end - path_begin);

        if (path == "/file.bin.falconhash") {
            send_all(conn,
                     "HTTP/1.1 200 OK\r\nContent-Length: " +
                         std::to_string(hash_list_.size()) +
                         "\r\nConnection: close\r\n\r\n" + hash_list_);
        } else if (path == "/file.bin") {
            // 解析 Range: bytes=A-B
            Bytes range_start = 0;
            Bytes range_end = 0;
            bool has_range = false;
            const std::string marker = "Range: bytes=";
            const auto pos = request.find(marker);
            if (pos != std::string::npos) {
                const std::string value = request.substr(
                    pos + marker.size(),
                    request.find("\r\n", pos) - (pos + marker.size()));
                const auto dash = value.find('-');
                range_start = std::stoull(value.substr(0, dash));
                range_end = std::stoull(value.substr(dash + 1));
                has_range = true;
            }

            if (has_range) {
                const Bytes slice_len = range_end - range_start + 1;
                const Bytes actual = range_short_ ? slice_len / 2 : slice_len;
                std::string slice = body_.substr(
                    static_cast<std::size_t>(range_start),
                    static_cast<std::size_t>(actual));
                if (corrupt_ranges_) {
                    for (auto& byte : slice) {
                        byte = static_cast<char>(static_cast<unsigned char>(byte) ^ 0xFF);
                    }
                }
                send_all(conn,
                         "HTTP/1.1 206 Partial Content\r\n"
                         "Content-Range: bytes " + std::to_string(range_start) + "-" +
                             std::to_string(range_end) + "/" +
                             std::to_string(body_.size()) + "\r\n"
                         "Content-Length: " + std::to_string(actual) +
                         "\r\nConnection: close\r\n\r\n" + slice);
            } else {
                send_all(conn,
                         "HTTP/1.1 200 OK\r\n"
                         "Accept-Ranges: bytes\r\n"
                         "Content-Length: " + std::to_string(body_.size()) +
                         "\r\nConnection: close\r\n\r\n" + body_);
            }
        } else {
            send_all(conn, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n"
                           "Connection: close\r\n\r\n");
        }

        ::shutdown(conn, SHUT_WR);
        while (::recv(conn, buf, sizeof(buf), 0) > 0) {}
        CLOSE_SOCKET(conn);
    }

    std::string body_;
    std::string hash_list_;
    bool range_short_ = false;
    bool corrupt_ranges_ = false;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::thread thread_;

    void stop() {
        if (listen_fd_ >= 0) {
            CLOSE_SOCKET(listen_fd_);
            listen_fd_ = -1;
        }
        if (thread_.joinable()) {
            thread_.join();
        }
    }
};

/// 确定性内容生成
std::string make_content(std::size_t size, unsigned seed) {
    std::string content;
    content.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
        content.push_back(static_cast<char>((i * 13 + seed) % 251));
    }
    return content;
}

std::string read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)),
                       std::istreambuf_iterator<char>());
}

/// 生成一个「5 整块 + 100 字节尾巴」的远端内容（blockSize=1024）
std::string make_rsync_remote(unsigned seed) {
    // 伪随机字节（LCG，uint32 溢出回绕确定性）：不能用 make_content——
    // 其 (i*13+seed)%251 序列以 251 为周期，周期内容会让错位扫描在预期
    // 位置之前命中别名窗口（内容真相同，强哈希照常确认），破坏偏移断言
    constexpr std::size_t kSize = 5 * 1024 + 100;
    std::string content;
    content.reserve(kSize);
    uint32_t x = seed * 2654435761u + 1u;
    for (std::size_t i = 0; i < kSize; ++i) {
        x = x * 1103515245u + 12345u;
        content.push_back(static_cast<char>((x >> 16) & 0xFFu));
    }
    return content;
}
} // namespace
