/**
 * @file builtin_execution_108c_test.cpp
 * @brief DLC-108c: extend protocol registration check to real execution - for every enabled builtin handler
 * run a minimal local native session and verify generation, cancel and single terminal;
 * a missing required backend or non-null-only factory must not pass.
 */

#include <falcon/download_task.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/event_dispatcher.hpp>
#include <falcon/protocol_handler_extension.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/task_manager.hpp>
#include <falcon/transfer_session.hpp>

#include "scripted_http_server.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

using falcon::DownloadOptions;
using falcon::TaskStatus;

std::string b64_108c(const std::string& in) {
    static constexpr char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 3 <= in.size(); i += 3) {
        const unsigned a = static_cast<unsigned char>(in[i]);
        const unsigned b = static_cast<unsigned char>(in[i + 1]);
        const unsigned c = static_cast<unsigned char>(in[i + 2]);
        out += tbl[a >> 2];
        out += tbl[((a & 3) << 4) | (b >> 4)];
        out += tbl[((b & 15) << 2) | (c >> 6)];
        out += tbl[c & 63];
    }
    const size_t rem = in.size() - i;
    if (rem == 1) {
        const unsigned a = static_cast<unsigned char>(in[i]);
        out += tbl[a >> 2];
        out += tbl[(a & 3) << 4];
        out += "==";
    } else if (rem == 2) {
        const unsigned a = static_cast<unsigned char>(in[i]);
        const unsigned b = static_cast<unsigned char>(in[i + 1]);
        out += tbl[a >> 2];
        out += tbl[((a & 3) << 4) | (b >> 4)];
        out += tbl[(b & 15) << 2];
        out += '=';
    }
    return out;
}

std::string read_file_108c(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

std::string make_dir_108c(const std::string& tag) {
    static std::atomic<unsigned> counter{0};
    const auto dir = std::filesystem::temp_directory_path() /
        ("falcon-108c-" + tag + "-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
         std::to_string(counter.fetch_add(1)));
    std::filesystem::create_directories(dir);
    return dir.string();
}


#ifdef _WIN32
using socket_fd_108c = SOCKET;
constexpr socket_fd_108c kInvalidSocket108c = INVALID_SOCKET;
inline void close_fd_108c(socket_fd_108c fd) { if (fd != kInvalidSocket108c) ::closesocket(fd); }
#else
using socket_fd_108c = int;
constexpr socket_fd_108c kInvalidSocket108c = -1;
inline void close_fd_108c(socket_fd_108c fd) { if (fd >= 0) ::close(fd); }
#endif

void winsock_once_108c() {
#ifdef _WIN32
    static bool started = []() { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d) == 0; }();
    (void)started;
#endif
}

bool send_all_108c(socket_fd_108c fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
#ifdef _WIN32
        int n = ::send(fd, data.data() + off, static_cast<int>(data.size() - off), 0);
#else
        int n = ::send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
#endif
        if (n <= 0) return false;
        off += static_cast<size_t>(n);
    }
    return true;
}

bool recv_line_108c(socket_fd_108c fd, std::string& line) {
    line.clear();
    char c = 0;
    while (true) {
#ifdef _WIN32
        int n = ::recv(fd, &c, 1, 0);
#else
        int n = ::recv(fd, &c, 1, 0);
#endif
        if (n <= 0) return false;
        if (c == '\n') return true;
        if (c != '\r') line.push_back(c);
        if (line.size() > 4096) return false;
    }
}

std::string upper_108c(std::string s) {
    for (auto& c : s) if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    return s;
}

// minimal cross-platform loopback passive FTP server (USER/PASS/PASV/SIZE/REST/RETR) with slow-chunk cancel anchor.
class MiniFtpServer108c {
public:
    MiniFtpServer108c() : shared_(std::make_shared<State>()) {
        winsock_once_108c();
        shared_->listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(0);
        if (shared_->listen_fd == kInvalidSocket108c ||
            ::bind(shared_->listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(shared_->listen_fd, 8) != 0) {
            close_fd_108c(shared_->listen_fd);
            return;
        }
#ifdef _WIN32
        int len = sizeof(addr);
#else
        socklen_t len = sizeof(addr);
#endif
        if (::getsockname(shared_->listen_fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
            close_fd_108c(shared_->listen_fd);
            return;
        }
        port_ = ntohs(addr.sin_port);
        accept_thread_ = std::thread([st = shared_]() { accept_loop(st); });
    }
    ~MiniFtpServer108c() { stop(); }

    void set_file(const std::string& name, const std::string& body, int chunk_delay_ms = 0) {
        std::lock_guard<std::mutex> lock(shared_->mu);
        shared_->filename = name;
        shared_->body = body;
        shared_->chunk_delay_ms = chunk_delay_ms;
        shared_->retr_count.store(0);
    }
    int port() const { return port_; }
    int retr_count() const { return shared_->retr_count.load(); }
    bool ok() const { return port_ != 0; }

    void stop() {
        if (stopped_) return;
        stopped_ = true;
        shared_->stop.store(true);
        close_fd_108c(shared_->listen_fd);
        shared_->listen_fd = kInvalidSocket108c;
        if (accept_thread_.joinable()) accept_thread_.join();
        std::vector<std::thread> threads;
        {
            std::lock_guard<std::mutex> lock(shared_->mu);
            threads.swap(shared_->workers);
        }
        for (auto& t : threads) if (t.joinable()) t.join();
    }

private:
    struct State {
        std::mutex mu;
        socket_fd_108c listen_fd{kInvalidSocket108c};
        std::atomic<bool> stop{false};
        std::string filename{"/ftp108c.bin"};
        std::string body;
        int chunk_delay_ms = 0;
        std::atomic<int> retr_count{0};
        std::vector<std::thread> workers;
    };

    static socket_fd_108c open_passive_socket(int& out_port) {
        socket_fd_108c fd = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(0);
        if (fd == kInvalidSocket108c ||
            ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            ::listen(fd, 4) != 0) {
            close_fd_108c(fd);
            return kInvalidSocket108c;
        }
#ifdef _WIN32
        int len = sizeof(addr);
#else
        socklen_t len = sizeof(addr);
#endif
        ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
        out_port = ntohs(addr.sin_port);
        return fd;
    }

    static socket_fd_108c accept_timeout(socket_fd_108c listener, int timeout_ms) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(listener, &fds);
        timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
        // nfds must be listener + 1: select(0, ...) never inspects our fd_set
        // and returns immediately on Linux, so the passive data connection was
        // never accepted and the server replied 426 Data timeout.
        if (::select(static_cast<int>(listener + 1), &fds, nullptr, nullptr, &tv) <= 0)
            return kInvalidSocket108c;
        return ::accept(listener, nullptr, nullptr);
    }

    static void handle_client(std::shared_ptr<State> st, socket_fd_108c ctrl) {
#ifdef _WIN32
        DWORD tv = 15000;
        ::setsockopt(ctrl, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
        timeval tv{15, 0};
        ::setsockopt(ctrl, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
        send_all_108c(ctrl, "220 MiniFTP108c ready\r\n");
        socket_fd_108c pasv_listener = kInvalidSocket108c;
        long long rest_offset = 0;
        std::string line;
        while (!st->stop.load() && recv_line_108c(ctrl, line)) {
            const std::string verb = upper_108c(line.substr(0, line.find(' ')));
            if (verb == "USER") send_all_108c(ctrl, "331 Password required\r\n");
            else if (verb == "PASS") send_all_108c(ctrl, "230 Logged in\r\n");
            else if (verb == "SYST") send_all_108c(ctrl, "215 UNIX Type: L8\r\n");
            else if (verb == "FEAT") send_all_108c(ctrl, "211-Features\r\n SIZE\r\n REST STREAM\r\n211 End\r\n");
            else if (verb == "OPTS" || verb == "TYPE" || verb == "CWD" || verb == "XCWD") send_all_108c(ctrl, "200 OK\r\n");
            else if (verb == "PWD" || verb == "XPWD") send_all_108c(ctrl, "257 \"/\" is current\r\n");
            else if (verb == "MDTM") send_all_108c(ctrl, "213 20260101000000\r\n");
            else if (verb == "REST") {
                try { rest_offset = std::stoll(line.substr(5)); } catch (...) { rest_offset = 0; }
                send_all_108c(ctrl, "350 Restart position accepted\r\n");
            } else if (verb == "SIZE") {
                std::lock_guard<std::mutex> lock(st->mu);
                send_all_108c(ctrl, "213 " + std::to_string(st->body.size()) + "\r\n");
            } else if (verb == "PASV") {
                if (pasv_listener != kInvalidSocket108c) close_fd_108c(pasv_listener);
                int pport = 0;
                pasv_listener = open_passive_socket(pport);
                if (pasv_listener == kInvalidSocket108c) {
                    send_all_108c(ctrl, "425 Cannot open passive socket\r\n");
                    continue;
                }
                const std::string msg = "227 Entering Passive Mode (127,0,0,1," +
                    std::to_string(pport / 256) + "," + std::to_string(pport % 256) + ")\r\n";
                send_all_108c(ctrl, msg);
            } else if (verb == "RETR") {
                if (pasv_listener == kInvalidSocket108c) {
                    send_all_108c(ctrl, "425 Use PASV first\r\n");
                    continue;
                }
                send_all_108c(ctrl, "150 Opening data connection\r\n");
                socket_fd_108c data = accept_timeout(pasv_listener, 8000);
                close_fd_108c(pasv_listener);
                pasv_listener = kInvalidSocket108c;
                if (data == kInvalidSocket108c) {
                    send_all_108c(ctrl, "426 Data timeout\r\n");
                    continue;
                }
                ++st->retr_count;
                std::string body;
                int delay = 0;
                {
                    std::lock_guard<std::mutex> lock(st->mu);
                    body = st->body;
                    delay = st->chunk_delay_ms;
                }
                bool sent_ok = true;
                for (size_t pos = static_cast<size_t>(rest_offset < 0 ? 0 : rest_offset);
                     pos < body.size() && !st->stop.load(); ) {
                    const size_t n = (std::min)(body.size() - pos, size_t{2048});
                    if (!send_all_108c(data, body.substr(pos, n))) { sent_ok = false; break; }
                    pos += n;
                    if (delay > 0) std::this_thread::sleep_for(std::chrono::milliseconds(delay));
                }
                close_fd_108c(data);
                rest_offset = 0;
                if (sent_ok && !st->stop.load()) send_all_108c(ctrl, "226 Transfer complete\r\n");
                else send_all_108c(ctrl, "426 Aborted\r\n");
            } else if (verb == "QUIT") {
                send_all_108c(ctrl, "221 Bye\r\n");
                break;
            } else {
                send_all_108c(ctrl, "502 Command not implemented\r\n");
            }
        }
        if (pasv_listener != kInvalidSocket108c) close_fd_108c(pasv_listener);
        close_fd_108c(ctrl);
    }

    static void accept_loop(std::shared_ptr<State> st) {
        std::vector<std::thread>& workers = st->workers;
        while (!st->stop.load()) {
            socket_fd_108c c = accept_timeout(st->listen_fd, 100);
            if (c == kInvalidSocket108c) continue;
            std::lock_guard<std::mutex> lock(st->mu);
            st->workers.emplace_back([st, c]() { handle_client(st, c); });
        }
    }

    std::shared_ptr<State> shared_;
    int port_ = 0;
    std::thread accept_thread_;
    std::vector<std::thread> workers_;
    bool stopped_ = false;
};

int closed_loopback_port_108c() {
#ifdef _WIN32
    SOCKET fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in addr{};
#else
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr {};
#endif
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(0);
#ifdef _WIN32
    if (fd == INVALID_SOCKET) return 1;
    int len = sizeof(addr);
    const int bound = ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    int port = 1;
    if (bound == 0 && ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) == 0) {
        port = ntohs(addr.sin_port);
    }
    ::closesocket(fd);
#else
    int port = 1;
    socklen_t len = sizeof(addr);
    if (fd >= 0 && ::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0 &&
        ::getsockname(fd, reinterpret_cast<struct sockaddr*>(&addr), &len) == 0) {
        port = ntohs(addr.sin_port);
    }
    if (fd >= 0) ::close(fd);
#endif
    return port;
}

class TransitionLog108c final : public falcon::IEventListener {
public:
    void on_status_changed(falcon::TaskId, TaskStatus, TaskStatus to) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (terminal_seen_) {
            ++after_terminal_;
        }
        if (to == TaskStatus::Completed || to == TaskStatus::Failed ||
            to == TaskStatus::Cancelled) {
            terminal_seen_ = true;
        }
        transitions_.emplace_back(to);
    }

    int terminal_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        int n = 0;
        for (const auto& t : transitions_) {
            if (t == TaskStatus::Completed || t == TaskStatus::Failed ||
                t == TaskStatus::Cancelled) ++n;
        }
        return n;
    }

    bool clean_after_terminal() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return after_terminal_ == 0;
    }

private:
    mutable std::mutex mutex_;
    bool terminal_seen_ = false;
    int after_terminal_ = 0;
    std::vector<TaskStatus> transitions_;
};

struct TaskRun108c {
    std::string dir;
    std::string out;
    std::shared_ptr<falcon::DownloadTask> task;
    std::unique_ptr<TransitionLog108c> log;
    std::unique_ptr<falcon::EventDispatcher> dispatcher;
    std::unique_ptr<falcon::TaskManager> manager;
    bool stopped = false;

    ~TaskRun108c() {
        if (manager) manager->stop();
        if (dispatcher) dispatcher->stop(true);
        if (dispatcher && log) dispatcher->remove_listener(log.get());
        std::error_code ec;
        if (!dir.empty()) std::filesystem::remove_all(dir, ec);
    }
};

std::unique_ptr<falcon::ProtocolRegistry> make_builtin_registry_108c() {
    auto r = std::make_unique<falcon::ProtocolRegistry>();
    falcon::register_builtin_protocol_handlers(*r);
    for (const auto& name : r->supported_protocols()) {
        if (auto* h = r->get_handler(name)) {
            if (auto* ext = dynamic_cast<falcon::IProtocolHandlerExtension*>(h)) {
                ext->set_protocol_registry(r.get());
            }
        }
    }
    return r;
}

std::unique_ptr<TaskRun108c> start_managed_task(falcon::ProtocolRegistry& registry,
                                                const std::string& url,
                                                const DownloadOptions& base_options,
                                                const std::string& tag) {
    auto run = std::make_unique<TaskRun108c>();
    run->dir = make_dir_108c(tag);
    run->out = (std::filesystem::path(run->dir) / "out.bin").string();
    run->log = std::make_unique<TransitionLog108c>();

    falcon::EventDispatcherConfig dcfg;
    dcfg.enable_async_dispatch = false;
    run->dispatcher = std::make_unique<falcon::EventDispatcher>(dcfg);
    run->dispatcher->add_listener(run->log.get());
    run->dispatcher->start();

    falcon::TaskManagerConfig cfg;
    cfg.node_id = "exec-108c-" + tag;
    cfg.cleanup_interval = std::chrono::seconds{0};
    run->manager = std::make_unique<falcon::TaskManager>(cfg, run->dispatcher.get());
    run->manager->set_protocol_registry(&registry);
    run->manager->start();

    static std::atomic<falcon::TaskId> next_id{10800000};
    const falcon::TaskId id = next_id.fetch_add(1);
    DownloadOptions opts = base_options;
    opts.output_directory = run->dir;
    run->task = std::make_shared<falcon::DownloadTask>(id, url, opts);
    run->task->set_output_path(run->out);
    run->manager->add_task(run->task);
    if (!run->manager->start_task(id)) {
        run->manager->stop();
        run->dispatcher->stop(true);
        run->dispatcher->remove_listener(run->log.get());
        return nullptr;
    }
    return run;
}

void stop_managed_task(TaskRun108c& run) {
    if (run.stopped) return;
    run.stopped = true;
    if (run.manager) run.manager->stop();
    if (run.dispatcher) {
        run.dispatcher->stop(true);
        if (run.log) run.dispatcher->remove_listener(run.log.get());
    }
    std::error_code ec;
    std::filesystem::remove_all(run.dir, ec);
}

DownloadOptions base_options_108c(int timeout_s = 4, int max_retries = 0) {
    DownloadOptions opts;
    opts.max_connections = 1;
    opts.resume_enabled = false;
    opts.timeout_seconds = timeout_s;
    opts.max_retries = max_retries;
    return opts;
}

bool check_single_terminal_clean(TaskRun108c& run) {
    EXPECT_EQ(run.log->terminal_count(), 1) << "终态迁移必须恰好一次";
    EXPECT_TRUE(run.log->clean_after_terminal()) << "首个终态后不得再有状态迁移";
    const TaskStatus st = run.task->status();
    EXPECT_TRUE(st == TaskStatus::Completed || st == TaskStatus::Failed ||
                st == TaskStatus::Cancelled);
    return run.log->terminal_count() == 1 && run.log->clean_after_terminal();
}

// recording session: non-null factory but run() never emits terminal (unless cancelled), for negative self-test.
class NeverTerminalSession108c final : public falcon::TransferSession {
public:
    explicit NeverTerminalSession108c(falcon::TransferSessionParameters params)
        : params_(std::move(params)) {}
    const falcon::TransferSessionParameters& parameters() const noexcept override {
        return params_;
    }
    void run(falcon::TransferEventEmitter& events,
             falcon::TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override {
        (void)events;
        (void)writes;
        while (!cancelled()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
private:
    falcon::TransferSessionParameters params_;
};

}  // namespace

// Every enabled builtin handler has native factory route; direct session creation verifies generation binding; missing backend throws without swallowing or fallback.
TEST(BuiltinExecution108cTest, EveryEnabledHandlerNativeFactoryBindsGeneration) {
    auto registry_owner = make_builtin_registry_108c();
    falcon::ProtocolRegistry& registry = *registry_owner;
    const auto protocols = registry.supported_protocols();
    ASSERT_FALSE(protocols.empty());

    for (const auto& name : protocols) {
        SCOPED_TRACE(name);
        auto* handler = registry.get_handler(name);
        ASSERT_NE(handler, nullptr);
        ASSERT_NE(dynamic_cast<falcon::ITransferSessionProvider*>(handler), nullptr);

        std::string probe_url;
        if (name == "http") probe_url = "http://127.0.0.1:9/exec108c.bin";
        else if (name == "ftp") probe_url = "ftp://127.0.0.1:9/f108.bin";
        else if (name == "sftp") probe_url = "sftp://127.0.0.1:9/s108.bin";
        else if (name == "webdav") probe_url = "dav://127.0.0.1:9/d108.bin";
        else if (name == "ed2k") probe_url = "ed2k://|file|p108.bin|1024|0123456789abcdef0123456789abcdef|/";
        else if (name == "bittorrent") probe_url = "magnet:?xt=urn:btih:0123456789012345678901234567890123456789";
        else if (name == "thunder") probe_url = "thunder://" + b64_108c("AAhttp://127.0.0.1:9/p.binZZ");
        else if (name == "qqdl") probe_url = "qqdl://" + b64_108c("http://127.0.0.1:9/p.bin");
        else if (name == "flashget") probe_url = "flashget://" + b64_108c("[FLASHGET]http://127.0.0.1:9/p.bin[FLASHGET]");
        else if (name == "hls") probe_url = "http://127.0.0.1:9/probe108.m3u8";
        else if (name == "dash") probe_url = "http://127.0.0.1:9/probe108.mpd";
        else if (name == "metalink") probe_url = "http://127.0.0.1:9/probe108.meta4";
        else probe_url = name + "://probe108";

        ASSERT_TRUE(registry.has_native_protocol_for_url(probe_url, name))
            << "启用处理器缺少原生工厂路由: " << name;
        falcon::TransferSessionParameters params;
        params.task = falcon::TaskKey{"gen-108c", 108};
        params.generation = 108;
        params.url = probe_url;
        params.options.max_retries = 0;
#ifndef FALCON_USE_LIBTORRENT
        if (name == "bittorrent") {
            // DLC-104h capability contract for the libtorrent-disabled build:
            // the factory must throw UnsupportedProtocolException explicitly
            // and never fall back to the legacy download path. An enabled
            // handler reporting unavailability this way is a valid build
            // configuration, not a fake pass.
            EXPECT_THROW(registry.create_native_session(probe_url, params, name),
                         falcon::UnsupportedProtocolException)
                << "BT factory without libtorrent backend must report explicit unavailability: " << name;
            continue;
        }
#endif
        std::unique_ptr<falcon::TransferSession> session;
        ASSERT_NO_THROW(session = registry.create_native_session(probe_url, params, name))
            << "启用处理器缺少可用后端会话（缺约定后端不得算通过）: " << name;
        ASSERT_NE(session, nullptr) << "原生工厂返回空会话: " << name;
        EXPECT_EQ(session->parameters().generation, 108u);
        EXPECT_EQ(session->parameters().task, params.task);
    }
}

// for protocols that can complete on loopback: run real minimal local session to completion, generation matches and single terminal.
TEST(BuiltinExecution108cTest, LoopbackCompletionSessionsRunRealTransferWithSingleTerminal) {
    auto registry_owner = make_builtin_registry_108c();
    falcon::ProtocolRegistry& registry = *registry_owner;
    const auto enabled = registry.supported_protocols();

    falcon::testscripts::ScriptedHttpServer http;
    http.start();
    const std::string payload(8192, 'X');
    auto make_body = [](const std::string& body, bool range) {
        falcon::testscripts::FakeResponse r;
        r.status = 200;
        r.status_text = "OK";
        r.body = body;
        r.support_range = range;
        return r;
    };
    http.set_response("/plain108c.bin", make_body(payload, true));
    http.set_response("/wrapped108c.bin", make_body(payload, true));
    http.set_response("/mirror108c.bin", make_body(payload, true));
    http.set_response("/dav108c.bin", make_body(payload, true));
    const std::string hls_seg(512, 'S');
    http.set_response("/seg108c.ts", make_body(hls_seg, true));
    http.set_response("/list108c.m3u8",
                      make_body("#EXTM3U\n#EXTINF:1,seg\n/seg108c.ts\n#EXT-X-ENDLIST\n", false));
    const std::string ml_xml =
        "<?xml version=\"1.0\"?>"
        "<metalink xmlns=\"urn:ietf:params:xml:ns:metalink\">"
        "<file name=\"ml108c.bin\"><size>" + std::to_string(payload.size()) + "</size>"
        "<url>" + http.url("/mirror108c.bin") + "</url>"
        "</file></metalink>";
    http.set_response("/doc108c.meta4", make_body(ml_xml, false));

    MiniFtpServer108c ftp;
    const bool ftp_enabled = std::find(enabled.begin(), enabled.end(), "ftp") != enabled.end();
    if (ftp_enabled) {
        ftp.set_file("/ftp108c.bin", payload);
    }
    ASSERT_TRUE(!ftp_enabled || ftp.ok()) << "ftp mini server failed to start";

    const std::string wrapped_url = http.url("/wrapped108c.bin");
    for (const auto& name : enabled) {
        SCOPED_TRACE("complete-or-execution-check: " + name);
        DownloadOptions opts = base_options_108c(10, 1);
        std::string url;
        std::string expected;
        bool expect_completed = false;

        if (name == "http") {
            url = http.url("/plain108c.bin");
            expected = payload;
            expect_completed = true;
        } else if (name == "thunder") {
            url = "thunder://" + b64_108c("AA" + wrapped_url + "ZZ");
            expected = payload;
            expect_completed = true;
        } else if (name == "qqdl") {
            url = "qqdl://" + b64_108c(wrapped_url);
            expected = payload;
            expect_completed = true;
        } else if (name == "flashget") {
            url = "flashget://" + b64_108c("[FLASHGET]" + wrapped_url + "[FLASHGET]");
            expected = payload;
            expect_completed = true;
        } else if (name == "metalink") {
            url = http.url("/doc108c.meta4");
            expected = payload;
            expect_completed = true;
        } else if (name == "hls") {
            url = http.url("/list108c.m3u8");
            expected = hls_seg;
            expect_completed = true;
        } else if (name == "webdav") {
            url = "dav://127.0.0.1:" + std::to_string(http.port()) + "/dav108c.bin";
            expected = payload;
            expect_completed = true;
        } else if (name == "ftp" && ftp_enabled) {
            url = "ftp://127.0.0.1:" + std::to_string(ftp.port()) + "/ftp108c.bin";
            expected = payload;
            expect_completed = true;
        } else {
            // remaining protocols covered by minimal local failure/cancel session tests below
            continue;
        }

        auto run = start_managed_task(registry, url, opts, name);
        ASSERT_NE(run, nullptr) << "start_task 被拒绝: " << name;
        const bool done = run->task->wait_for(std::chrono::seconds(30));
        EXPECT_TRUE(done) << name << " 最小本地会话 30s 未完成（假工厂/卡死）：" << run->task->error_message();
        ASSERT_EQ(run->task->status(), TaskStatus::Completed)
            << name << " 状态非 Completed: " << run->task->error_message();
        check_single_terminal_clean(*run);
        EXPECT_EQ(read_file_108c(run->out), expected) << name << " 成品字节不匹配";
        stop_managed_task(*run);
    }

    ftp.stop();
    http.stop();
}

// real local failure/cancel sessions: dash bad manifest fetched over HTTP fails, sftp/ed2k unreachable closed loopback port,
// bittorrent magnet cancel and mid-download cancel on slow HTTP response - all require single terminal and zero completions.
TEST(BuiltinExecution108cTest, LocalFailureAndCancelSessionsSingleTerminalNoFakeCompletion) {
    auto registry_owner = make_builtin_registry_108c();
    falcon::ProtocolRegistry& registry = *registry_owner;
    const auto enabled = registry.supported_protocols();

    falcon::testscripts::ScriptedHttpServer http;
    http.start();
    falcon::testscripts::FakeResponse bad_mpd;
    bad_mpd.status = 200;
    bad_mpd.status_text = "OK";
    bad_mpd.body = "<not-valid-mpd";
    http.set_response("/bad108c.mpd", bad_mpd);

    falcon::testscripts::FakeResponse slow;
    slow.status = 200;
    slow.status_text = "OK";
    slow.body = std::string(65536, 'Q');
    slow.defer_body_ms = 4000;
    http.set_response("/slow108c.bin", slow);

    int checked = 0;
    for (const auto& name : enabled) {
        SCOPED_TRACE("failure-or-cancel: " + name);
        if (name == "dash") {
            auto run = start_managed_task(registry, http.url("/bad108c.mpd"),
                                          base_options_108c(8, 0), "dash");
            ASSERT_NE(run, nullptr);
            ASSERT_TRUE(run->task->wait_for(std::chrono::seconds(25)))
                << "DASH 坏清单会话未在超时内收口";
            EXPECT_EQ(run->task->status(), TaskStatus::Failed);
            check_single_terminal_clean(*run);
            stop_managed_task(*run);
            ++checked;
        } else if (name == "sftp") {
            const std::string url = "sftp://127.0.0.1:" +
                std::to_string(closed_loopback_port_108c()) + "/none108c.bin";
            auto run = start_managed_task(registry, url, base_options_108c(3, 0), "sftp");
            ASSERT_NE(run, nullptr);
            const bool done = run->task->wait_for(std::chrono::seconds(20));
            if (!done) run->manager->cancel_task(run->task->id());
            ASSERT_TRUE(run->task->wait_for(std::chrono::seconds(10)));
            EXPECT_NE(run->task->status(), TaskStatus::Completed);
            check_single_terminal_clean(*run);
            stop_managed_task(*run);
            ++checked;
        } else if (name == "ed2k") {
            const std::string url = "ed2k://|server|127.0.0.1:" +
                std::to_string(closed_loopback_port_108c()) + "|/";
            auto run = start_managed_task(registry, url, base_options_108c(3, 0), "ed2k");
            ASSERT_NE(run, nullptr);
            const bool done = run->task->wait_for(std::chrono::seconds(5));
            if (!done) run->manager->cancel_task(run->task->id());
            ASSERT_TRUE(run->task->wait_for(std::chrono::seconds(20)))
                << "ED2K 会话取消后未收口";
            EXPECT_NE(run->task->status(), TaskStatus::Completed);
            check_single_terminal_clean(*run);
            stop_managed_task(*run);
            ++checked;
        } else if (name == "bittorrent") {
            const std::string url =
                "magnet:?xt=urn:btih:0123456789012345678901234567890123456789&tr=http://127.0.0.1:" +
                std::to_string(closed_loopback_port_108c()) + "/announce";
            auto run = start_managed_task(registry, url, base_options_108c(5, 0), "bt");
            ASSERT_NE(run, nullptr);
#ifdef FALCON_USE_LIBTORRENT
            for (int i = 0; i < 100 && run->task->status() == TaskStatus::Pending; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            run->manager->cancel_task(run->task->id());
            ASSERT_TRUE(run->task->wait_for(std::chrono::seconds(20)))
                << "BT session did not settle after cancel";
            EXPECT_EQ(run->task->status(), TaskStatus::Cancelled)
                << "BT cancel status is not Cancelled: " << run->task->error_message();
#else
            // libtorrent-disabled build (DLC-104h): the native factory throws
            // at session creation, so the task fails fast with the backend
            // reason — there is no live session for a cancel to act on.
            ASSERT_TRUE(run->task->wait_for(std::chrono::seconds(20)))
                << "BT task without libtorrent backend did not fail within the timeout";
            EXPECT_EQ(run->task->status(), TaskStatus::Failed)
                << "Backend-less BT task must be Failed, never a fake completion: " << run->task->error_message();
            EXPECT_NE(run->task->error_message().find("libtorrent"), std::string::npos)
                << "Failure reason must name the missing libtorrent backend: " << run->task->error_message();
#endif
            check_single_terminal_clean(*run);
            stop_managed_task(*run);
            ++checked;
        } else if (name == "http") {
            auto run = start_managed_task(registry, http.url("/slow108c.bin"),
                                          base_options_108c(10, 0), "http-cancel");
            ASSERT_NE(run, nullptr);
            for (int i = 0; i < 100 && run->task->status() == TaskStatus::Pending; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            run->manager->cancel_task(run->task->id());
            ASSERT_TRUE(run->task->wait_for(std::chrono::seconds(15)));
            EXPECT_EQ(run->task->status(), TaskStatus::Cancelled);
            check_single_terminal_clean(*run);
            stop_managed_task(*run);
            ++checked;
        }
    }
    EXPECT_GT(checked, 0);

    // ensure every enabled protocol is covered (8 in completion group + 5 in failure/cancel group, overlap http)
    int expected_covered = 0;
    for (const auto& name : enabled) {
        const bool in_complete = (name == "http" || name == "thunder" || name == "qqdl" ||
                                  name == "flashget" || name == "metalink" || name == "hls" ||
                                  name == "webdav" || name == "ftp");
        const bool in_fc = (name == "dash" || name == "sftp" || name == "ed2k" ||
                            name == "bittorrent" || name == "http");
        EXPECT_TRUE(in_complete || in_fc) << "启用处理器未被最小会话测试覆盖: " << name;
        if (in_complete || in_fc) ++expected_covered;
    }
    EXPECT_EQ(expected_covered, static_cast<int>(enabled.size()));
    http.stop();
}

// Negative case 1: missing-backend native factory throws -> task Failed with single terminal, never legacy fallback or fake completion.
TEST(BuiltinExecution108cTest, MissingBackendFactoryFailsTaskWithoutLegacyFallback) {
    falcon::ProtocolRegistry registry;
    falcon::NativeProtocolRegistration entry;
    entry.protocol_name = "stubmissing108c";
    entry.supported_schemes = {"stubmiss108c"};
    entry.can_handle = [](const std::string& url) {
        return url.rfind("stubmiss108c://", 0) == 0;
    };
    entry.create_session = [](const falcon::TransferSessionParameters&) -> std::unique_ptr<falcon::TransferSession> {
        throw falcon::UnsupportedProtocolException("108c missing libfoo backend");
    };
    registry.register_session_factory(std::move(entry));

    auto run = start_managed_task(registry, "stubmiss108c://local/a.bin",
                                  base_options_108c(2, 0), "missing-backend");
    ASSERT_NE(run, nullptr);
    ASSERT_TRUE(run->task->wait_for(std::chrono::seconds(10)))
        << "缺后端任务不得无限挂起或只返回非空工厂";
    EXPECT_EQ(run->task->status(), TaskStatus::Failed);
    EXPECT_NE(run->task->error_message().find("108c missing libfoo backend"), std::string::npos)
        << run->task->error_message();
    check_single_terminal_clean(*run);
    EXPECT_FALSE(std::filesystem::exists(run->out));
    stop_managed_task(*run);
}

// Negative case 2: factory returns non-null session that never executes/emits terminal -> fails execution check (no terminal, no output),
// and only exits after cancel, proving this test never mistakes a non-null factory for passing.
TEST(BuiltinExecution108cTest, NonNullFactoryWithoutTerminalDoesNotPassExecutionCheck) {
    falcon::ProtocolRegistry registry;
    falcon::NativeProtocolRegistration entry;
    entry.protocol_name = "stubnoop108c";
    entry.supported_schemes = {"stubnoop108c"};
    entry.can_handle = [](const std::string& url) {
        return url.rfind("stubnoop108c://", 0) == 0;
    };
    entry.create_session = [](const falcon::TransferSessionParameters& p) -> std::unique_ptr<falcon::TransferSession> {
        return std::make_unique<NeverTerminalSession108c>(p);
    };
    registry.register_session_factory(std::move(entry));

    auto run = start_managed_task(registry, "stubnoop108c://local/a.bin",
                                  base_options_108c(2, 0), "noop-factory");
    ASSERT_NE(run, nullptr);
    // non-null session created, but completion-with-single-terminal check does not hold
    EXPECT_FALSE(run->task->wait_for(std::chrono::seconds(1)))
        << "永不发终态的假会话不应通过完成/终态判据";
    EXPECT_EQ(run->log->terminal_count(), 0);
    EXPECT_NE(run->task->status(), TaskStatus::Completed);
    EXPECT_FALSE(std::filesystem::exists(run->out));

    run->manager->cancel_task(run->task->id());
    ASSERT_TRUE(run->task->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(run->task->status(), TaskStatus::Cancelled);
    check_single_terminal_clean(*run);
    stop_managed_task(*run);
}
