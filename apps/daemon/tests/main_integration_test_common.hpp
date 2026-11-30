#pragma once

// Shared infrastructure for the falcon-daemon main() integration tests.
// Split-TU support: everything here used to live in the anonymous namespace
// of the single-file original (main_integration_test.cpp). Kept internal per
// TU via the anonymous namespace below; the pre-split read_file_bytes /
// json_string_field / RangeFileServer helpers were recovered verbatim from
// git history (only usages survived the split).
#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <errno.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <poll.h>
#include <sstream>

#ifdef FALCON_HAS_SQLITE3
#include <sqlite3.h>
#endif
#include <string>
#include <thread>
#include <vector>

#ifndef FALCON_DAEMON_BIN
#define FALCON_DAEMON_BIN ""
#endif

// The JSON helpers are implemented without nlohmann/json to keep this test
// independent of the daemon libraries; we only need to build request strings
// and grep response bodies.

namespace {

namespace fs = std::filesystem;

constexpr int kStartTimeoutMs = 10000;

// ===========================================================================
// Small utilities
// ===========================================================================

std::string make_temp_dir() {
    std::string tmpl = ::testing::TempDir() + "/falcon-daemon-main-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* r = ::mkdtemp(buf.data());
    EXPECT_NE(r, nullptr);
    return r != nullptr ? std::string(r) : tmpl;
}

struct TempDirGuard {
    std::string path;
    explicit TempDirGuard(std::string p) : path(std::move(p)) {}
    ~TempDirGuard() { std::error_code ec; fs::remove_all(path, ec); }
};

bool file_exists(const std::string& path) {
    std::error_code ec;
    return fs::exists(path, ec);
}

template <typename Pred>
bool wait_until(Pred pred, int timeout_ms = kStartTimeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return pred();
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

int count_occurrences(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return 0;
    int count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

bool daemon_binary_available() {
    return std::strlen(FALCON_DAEMON_BIN) > 0 &&
           ::access(FALCON_DAEMON_BIN, X_OK) == 0;
}

// ===========================================================================
// Child process plumbing
// ===========================================================================

struct Proc {
    pid_t pid = -1;
    int out_fd = -1;
    int err_fd = -1;
    bool out_eof = false;
    bool err_eof = false;
    bool exited = false;
    int exit_status = -1;  // raw wait status
    std::string out;
    std::string err;
};

extern char** environ;

void drain_pipe(int& fd, bool& eof, std::string& sink) {
    if (fd < 0 || eof) return;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            sink.append(buf, buf + n);
            continue;
        }
        if (n == 0) {
            eof = true;
            ::close(fd);
            fd = -1;
            return;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        if (errno == EINTR) continue;
        eof = true;
        ::close(fd);
        fd = -1;
        return;
    }
}

void poll_drain(Proc& p, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        if (p.out_eof && p.err_eof) return;
        const auto remain = std::chrono::duration_cast<std::chrono::milliseconds>(
                                deadline - std::chrono::steady_clock::now())
                                .count();
        if (remain <= 0) return;
        pollfd fds[2]{};
        int nfds = 0;
        int out_idx = -1;
        int err_idx = -1;
        if (!p.out_eof) {
            fds[nfds].fd = p.out_fd;
            fds[nfds].events = POLLIN;
            out_idx = nfds;
            ++nfds;
        }
        if (!p.err_eof) {
            fds[nfds].fd = p.err_fd;
            fds[nfds].events = POLLIN;
            err_idx = nfds;
            ++nfds;
        }
        if (nfds == 0) return;
        const int r = ::poll(fds, static_cast<nfds_t>(nfds), static_cast<int>(remain));
        if (r < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (r == 0) return;
        if (out_idx >= 0 && (fds[out_idx].revents & (POLLIN | POLLHUP)) != 0) {
            drain_pipe(p.out_fd, p.out_eof, p.out);
        }
        if (err_idx >= 0 && (fds[err_idx].revents & (POLLIN | POLLHUP)) != 0) {
            drain_pipe(p.err_fd, p.err_eof, p.err);
        }
    }
}

bool proc_start(Proc& p, const std::vector<std::string>& args, const std::string& cwd) {
    int out_pipe[2];
    int err_pipe[2];
    if (::pipe(out_pipe) != 0) return false;
    if (::pipe(err_pipe) != 0) {
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        return false;
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        for (int fd : {out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]}) ::close(fd);
        return false;
    }

    if (pid == 0) {
        // === child ===
        ::close(out_pipe[0]);
        ::close(err_pipe[0]);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        if (out_pipe[1] > STDERR_FILENO) ::close(out_pipe[1]);
        if (err_pipe[1] > STDERR_FILENO) ::close(err_pipe[1]);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
            ::_exit(126);
        }
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(FALCON_DAEMON_BIN));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execv(FALCON_DAEMON_BIN, argv.data());
        ::_exit(127);  // exec failed
    }

    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    p.pid = pid;
    p.out_fd = out_pipe[0];
    p.err_fd = err_pipe[0];
    // Non-blocking reads driven by poll().
    ::fcntl(p.out_fd, F_SETFL, ::fcntl(p.out_fd, F_GETFL) | O_NONBLOCK);
    ::fcntl(p.err_fd, F_SETFL, ::fcntl(p.err_fd, F_GETFL) | O_NONBLOCK);
    return true;
}

void proc_signal(Proc& p, int sig) {
    if (p.pid > 0 && !p.exited) {
        ::kill(p.pid, sig);
    }
}

bool check_exited(Proc& p) {
    int status = 0;
    const pid_t r = ::waitpid(p.pid, &status, WNOHANG);
    if (r == p.pid) {
        p.exited = true;
        p.exit_status = status;
        return true;
    }
    return false;
}

bool proc_wait_exit(Proc& p, int timeout_ms) {
    if (!wait_until([&] { return check_exited(p); }, timeout_ms)) return false;
    poll_drain(p, 500);
    return true;
}

// Wait for the child to exit on its own; SIGKILL only as a last resort.
bool proc_finish(Proc& p, int timeout_ms) {
    if (proc_wait_exit(p, timeout_ms)) return true;
    proc_signal(p, SIGKILL);
    int status = 0;
    ::waitpid(p.pid, &status, 0);
    p.exited = true;
    p.exit_status = status;
    return false;
}

int exit_code_of(const Proc& p) {
    if (!p.exited || !WIFEXITED(p.exit_status)) return -1;
    return WEXITSTATUS(p.exit_status);
}

// ===========================================================================
// Minimal TCP + HTTP/JSON-RPC client
// ===========================================================================

uint16_t pick_free_port() {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = 0;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    uint16_t port = 0;
    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
        sockaddr_in bound{};
        socklen_t len = sizeof(bound);
        if (::getsockname(s, reinterpret_cast<sockaddr*>(&bound), &len) == 0) {
            port = ntohs(bound.sin_port);
        }
    }
    ::close(s);
    return port;
}

bool tcp_connect(uint16_t port) {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return false;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const bool ok = ::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0;
    ::close(s);
    return ok;
}

std::optional<std::string> http_post(uint16_t port, const std::string& body) {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return std::nullopt;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(s);
        return std::nullopt;
    }

    std::string req;
    req += "POST /jsonrpc HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n";
    req += "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
    req += body;

    std::size_t off = 0;
    while (off < req.size()) {
        const ssize_t n = ::send(s, req.data() + off, req.size() - off, 0);
        if (n <= 0) {
            ::close(s);
            return std::nullopt;
        }
        off += static_cast<std::size_t>(n);
    }

    std::string resp;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, buf + n);
        if (resp.size() > 1024 * 1024) break;
    }
    ::close(s);
    return resp;
}

std::string http_body(const std::string& resp) {
    const std::string sep = "\r\n\r\n";
    const auto pos = resp.find(sep);
    if (pos == std::string::npos) return "";
    return resp.substr(pos + sep.size());
}

std::string make_rpc_body(const std::string& method, const std::string& params_json) {
    return std::string("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"") + method +
           "\",\"params\":" + params_json + "}";
}

// ===========================================================================
// High-level runners
// ===========================================================================

struct RunResult {
    int exit_code = -1;
    bool timed_out = false;
    std::string out;
    std::string err;
};

// Run to natural exit (fast-exiting invocations only).
RunResult run_wait(const std::vector<std::string>& args, int timeout_ms = kStartTimeoutMs,
                   const std::string& cwd = "") {
    RunResult result;
    Proc p;
    if (!proc_start(p, args, cwd)) {
        result.timed_out = true;
        return result;
    }
    result.timed_out = !proc_finish(p, timeout_ms);
    result.exit_code = exit_code_of(p);
    result.out = p.out;
    result.err = p.err;
    if (!p.exited || !WIFEXITED(p.exit_status)) result.exit_code = -1;
    return result;
}

// Start, optionally wait for an RPC port to come up, deliver signals, then
// SIGTERM and expect a clean exit.
RunResult run_terminate(const std::vector<std::string>& args,
                        uint16_t rpc_port = 0,
                        const std::vector<int>& pre_signals = {},
                        int uptime_ms = 300) {
    RunResult result;
    Proc p;
    if (!proc_start(p, args, "")) {
        result.timed_out = true;
        return result;
    }

    if (rpc_port != 0) {
        const bool ready = wait_until([&] {
            poll_drain(p, 20);
            return tcp_connect(rpc_port);
        }, 8000);
        if (!ready) {
            proc_finish(p, 3000);
            result.timed_out = true;
            result.out = p.out;
            result.err = p.err;
            return result;
        }
    } else {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(uptime_ms);
        while (std::chrono::steady_clock::now() < until) {
            poll_drain(p, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    for (int sig : pre_signals) {
        proc_signal(p, sig);
        poll_drain(p, 300);
    }

    proc_signal(p, SIGTERM);
    result.timed_out = !proc_finish(p, 8000);
    result.exit_code = exit_code_of(p);
    result.out = p.out;
    result.err = p.err;
    if (!p.exited || !WIFEXITED(p.exit_status)) result.exit_code = -1;
    return result;
}


std::string read_file_bytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

void write_file(const std::string& path, const std::string& content) {
    std::ofstream out(path);
    ASSERT_TRUE(out.good()) << path;
    out << content;
}

/// 从 JSON 应答里提取字符串字段（result/status/completedLength 足够）
std::string json_string_field(const std::string& body, const std::string& field) {
    const std::string key = "\"" + field + "\":";
    const auto pos = body.find(key);
    if (pos == std::string::npos) return "";
    const auto first = body.find('"', pos + key.size());
    if (first == std::string::npos) return "";
    const auto last = body.find('"', first + 1);
    if (last == std::string::npos) return "";
    return body.substr(first + 1, last - first - 1);
}

// 回环 HTTP 文件服务器：内存负载，HEAD → 200 + Accept-Ranges，
// GET 带 Range → 206 区间、不带 → 200 全量。慢速分块投递（构造参数）
// 为暂停/轮询留出传输窗口；每连接独立线程，析构统一 join。
class RangeFileServer {
public:
    RangeFileServer(std::string path, std::string payload, int chunk_delay_ms)
        : path_(std::move(path)), payload_(std::move(payload)),
          chunk_delay_ms_(chunk_delay_ms) {}

    ~RangeFileServer() { stop(); }

    RangeFileServer(const RangeFileServer&) = delete;
    RangeFileServer& operator=(const RangeFileServer&) = delete;

    bool start() {
        const int s = ::socket(AF_INET, SOCK_STREAM, 0);
        if (s < 0) return false;
        int one = 1;
        ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(s, 16) != 0) {
            ::close(s);
            return false;
        }
        sockaddr_in bound{};
        socklen_t len = sizeof(bound);
        if (::getsockname(s, reinterpret_cast<sockaddr*>(&bound), &len) != 0) {
            ::close(s);
            return false;
        }
        port_ = ntohs(bound.sin_port);
        url_ = "http://127.0.0.1:" + std::to_string(port_) + path_;
        listen_fd_ = s;
        accept_thread_ = std::thread([this] { accept_loop(); });
        return true;
    }

    const std::string& url() const { return url_; }

    void stop() {
        if (listen_fd_ >= 0) {
            ::shutdown(listen_fd_, SHUT_RDWR);
            ::close(listen_fd_);
            listen_fd_ = -1;
        }
        if (accept_thread_.joinable()) accept_thread_.join();
        // join accept 线程后再收连接线程：此后不再有新的 push
        for (auto& t : conn_threads_) {
            if (t.joinable()) t.join();
        }
        conn_threads_.clear();
    }

private:
    void accept_loop() {
        while (listen_fd_ >= 0) {
            pollfd pfd{};
            pfd.fd = listen_fd_;
            pfd.events = POLLIN;
            if (::poll(&pfd, 1, 200) <= 0) continue;
            const int c = ::accept(listen_fd_, nullptr, nullptr);
            if (c < 0) continue;
            conn_threads_.emplace_back([this, c] { handle_connection(c); });
        }
    }

    void handle_connection(int fd) {
        std::string req;
        char buf[2048];
        while (req.find("\r\n\r\n") == std::string::npos && req.size() < 32 * 1024) {
            const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
            if (n <= 0) break;
            req.append(buf, buf + n);
        }

        const bool is_head = req.rfind("HEAD", 0) == 0;
        // Range: bytes=A-B / bytes=A-（无 B = 到文件尾）。
        // 双边界都必须忠实：206 长度与请求区间不符会被客户端的内容
        // 变更防护拒绝（Range 撒谎检测），任务按失败收口
        bool has_range = false;
        std::size_t range_begin = 0;
        std::size_t range_end = std::string::npos;
        const std::string range_key = "Range: bytes=";
        const auto range_pos = req.find(range_key);
        if (range_pos != std::string::npos) {
            has_range = true;
            std::size_t i = range_pos + range_key.size();
            while (i < req.size() && req[i] >= '0' && req[i] <= '9') {
                range_begin = range_begin * 10 + static_cast<std::size_t>(req[i] - '0');
                ++i;
            }
            if (i < req.size() && req[i] == '-') {
                ++i;
                if (req[i] >= '0' && req[i] <= '9') {
                    range_end = 0;
                    while (i < req.size() && req[i] >= '0' && req[i] <= '9') {
                        range_end = range_end * 10 +
                                    static_cast<std::size_t>(req[i] - '0');
                        ++i;
                    }
                }
            }
        }

        const std::string common =
            "Accept-Ranges: bytes\r\nETag: \"falcon-v2-e2e\"\r\nConnection: close\r\n";
        if (is_head) {
            const std::string head =
                "HTTP/1.1 200 OK\r\nContent-Length: " +
                std::to_string(payload_.size()) + "\r\n" + common + "\r\n";
            send_all(fd, head.data(), head.size());
            ::close(fd);
            return;
        }

        if (has_range && range_begin >= payload_.size()) {
            const std::string resp =
                "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Length: 0\r\n" +
                common + "\r\n";
            send_all(fd, resp.data(), resp.size());
            ::close(fd);
            return;
        }

        std::string status_head;
        const char* data = payload_.data();
        std::size_t size = payload_.size();
        if (has_range) {
            const std::size_t end =
                range_end == std::string::npos
                    ? payload_.size() - 1
                    : std::min(range_end, payload_.size() - 1);
            status_head =
                "HTTP/1.1 206 Partial Content\r\nContent-Length: " +
                std::to_string(end - range_begin + 1) +
                "\r\nContent-Range: bytes " + std::to_string(range_begin) + "-" +
                std::to_string(end) + "/" + std::to_string(payload_.size()) +
                "\r\n" + common + "\r\n";
            data += range_begin;
            size = end - range_begin + 1;
        } else {
            status_head =
                "HTTP/1.1 200 OK\r\nContent-Length: " +
                std::to_string(payload_.size()) + "\r\n" + common + "\r\n";
        }

        if (!send_all(fd, status_head.data(), status_head.size())) {
            ::close(fd);
            return;
        }
        // 分块投递：慢速模式下块间留出暂停/轮询窗口
        const std::size_t chunk = 64 * 1024;
        std::size_t off = 0;
        while (off < size) {
            const std::size_t n = std::min(chunk, size - off);
            if (!send_all(fd, data + off, n)) break;
            off += n;
            if (chunk_delay_ms_ > 0) {
                std::this_thread::sleep_for(
                    std::chrono::milliseconds(chunk_delay_ms_));
            }
        }
        ::close(fd);
    }

    static bool send_all(int fd, const char* data, std::size_t size) {
        std::size_t off = 0;
        while (off < size) {
#ifdef __APPLE__
            const int flags = 0;
#else
            const int flags = MSG_NOSIGNAL;
#endif
            const ssize_t n = ::send(fd, data + off, size - off, flags);
            if (n <= 0) return false;
            off += static_cast<std::size_t>(n);
        }
        return true;
    }

    std::string path_;
    std::string payload_;
    int chunk_delay_ms_;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    std::string url_;
    std::thread accept_thread_;
    std::vector<std::thread> conn_threads_;
};

// ===========================================================================
// Tests
// ===========================================================================

} // namespace

class MainIntegrationTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (!daemon_binary_available()) {
            GTEST_SKIP() << "falcon-daemon binary not available";
        }
    }
};

namespace {


} // namespace
