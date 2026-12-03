// ============================================================================
// relay 转发面真二进制 e2e（DDC-003 验收①③，POSIX-only）
//
// 三进程单机：falcon-swarmd（--relay 转发面）+ swarm_relay_peer（B 端被动
// 节点）+ 测试进程（A 端主动节点）。
//
//   验收① 强制阻断直连（block_direct = NAT drop 测试缝）→ 测试消息经
//          relay 密文交换；relay 进程内存（/proc/<pid>/maps+mem 全可读区
//          扫描）与日志均无明文（服务端零知识）。
//   验收③ 解除阻断 → 探活恢复自动切回直连（双端 using_relay=false）；
//          relay 会话空闲超时被服务端回收（relayStatus: active=0 +
//          idle_reclaims≥1）。
//
// 验收②（密钥错误/未签名请求拒收）由回环腿 swarm_relay_loopback_test.cpp
// 钉死（裸 WS 独立组帧的确定性剧本），此处不重复。
// ============================================================================

#include "client/swarm_device_channel.hpp"
#include "client/swarm_relay_client.hpp"
#include "swarm_rdv_harness.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#ifdef _WIN32
#error "This test is POSIX-only (guarded by CMake NOT WIN32)"
#endif

using namespace falcon::swarm;
using falcon::swarm::test::SwarmTestNode;
using falcon::swarm::test::register_node_two_steps;
using falcon::swarm::test::wait_until;

namespace {

// ---- 子进程管理（swarm_e2e_test.cpp 同形，通用化 exec 路径）----------------

struct Proc {
    pid_t pid = -1;
    int out_fd = -1;
    int err_fd = -1;
    bool exited = false;
    int exit_status = 0;
    std::string out;
    std::string err;
};

bool proc_start_exec(Proc& p, const char* path,
                     const std::vector<std::string>& args) {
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
        for (int fd : {out_pipe[0], out_pipe[1], err_pipe[0], err_pipe[1]}) {
            ::close(fd);
        }
        return false;
    }
    if (pid == 0) {
        ::close(out_pipe[0]);
        ::close(err_pipe[0]);
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        if (out_pipe[1] > STDERR_FILENO) ::close(out_pipe[1]);
        if (err_pipe[1] > STDERR_FILENO) ::close(err_pipe[1]);
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(path));
        for (const auto& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        ::execv(path, argv.data());
        ::_exit(127);
    }
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    p.pid = pid;
    p.out_fd = out_pipe[0];
    p.err_fd = err_pipe[0];
    ::fcntl(p.out_fd, F_SETFL, ::fcntl(p.out_fd, F_GETFL) | O_NONBLOCK);
    ::fcntl(p.err_fd, F_SETFL, ::fcntl(p.err_fd, F_GETFL) | O_NONBLOCK);
    return true;
}

void drain_fd(int fd, std::string& into, bool& eof) {
    char buf[1024];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n > 0) {
            into.append(buf, static_cast<std::size_t>(n));
            continue;
        }
        if (n == 0) eof = true;
        break;
    }
}

void poll_drain(Proc& p, int timeout_ms) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    bool out_eof = false;
    bool err_eof = false;
    while (!out_eof || !err_eof) {
        int remain = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now())
                .count());
        if (remain <= 0) return;
        pollfd fds[2];
        int nfds = 0;
        int out_idx = -1;
        int err_idx = -1;
        if (!out_eof) {
            fds[nfds].fd = p.out_fd;
            fds[nfds].events = POLLIN;
            out_idx = nfds++;
        }
        if (!err_eof) {
            fds[nfds].fd = p.err_fd;
            fds[nfds].events = POLLIN;
            err_idx = nfds++;
        }
        const int r = ::poll(fds, static_cast<nfds_t>(nfds), remain);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            return;
        }
        if (out_idx >= 0 && (fds[out_idx].revents & (POLLIN | POLLHUP)) != 0) {
            drain_fd(p.out_fd, p.out, out_eof);
        }
        if (err_idx >= 0 && (fds[err_idx].revents & (POLLIN | POLLHUP)) != 0) {
            drain_fd(p.err_fd, p.err, err_eof);
        }
    }
}

// SIGTERM 优雅收尾为主（gcda 铁律），SIGKILL 仅兜底
void proc_terminate(Proc& p) {
    if (!p.exited && p.pid > 0) {
        ::kill(p.pid, SIGTERM);
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(10000);
        while (p.pid > 0 && !p.exited &&
               std::chrono::steady_clock::now() < deadline) {
            int status = 0;
            if (::waitpid(p.pid, &status, WNOHANG) == p.pid) {
                p.exited = true;
                p.exit_status = status;
            } else {
                poll_drain(p, 50);
            }
        }
        if (!p.exited) {
            ::kill(p.pid, SIGKILL);
            int status = 0;
            ::waitpid(p.pid, &status, 0);
            p.exited = true;
            p.exit_status = status;
        }
        poll_drain(p, 300);
    }
    if (p.out_fd >= 0) ::close(p.out_fd);
    if (p.err_fd >= 0) ::close(p.err_fd);
    p.out_fd = -1;
    p.err_fd = -1;
}

// ---- 端口辅助 --------------------------------------------------------------

std::uint16_t pick_free_tcp_port() {
    int listener = ::socket(AF_INET, SOCK_STREAM, 0);
    EXPECT_GE(listener, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    EXPECT_EQ(::bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)),
              0);
    EXPECT_EQ(::listen(listener, 1), 0);
    socklen_t len = sizeof(addr);
    EXPECT_EQ(::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &len),
              0);
    const std::uint16_t port = ntohs(addr.sin_port);
    ::close(listener);
    return port;
}

std::uint16_t pick_free_udp_port() {
    int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    EXPECT_GE(sock, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    EXPECT_EQ(::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)), 0);
    socklen_t len = sizeof(addr);
    EXPECT_EQ(::getsockname(sock, reinterpret_cast<sockaddr*>(&addr), &len), 0);
    const std::uint16_t port = ntohs(addr.sin_port);
    ::close(sock);
    return port;
}

// 注册 nonce 形状门：16 lowercase hex（relay 控制面 nonce 是 hex32，别混）
std::string reg_nonce() {
    return SwarmCrypto::bytes_to_hex(SwarmCrypto::random_bytes(8).data(), 8);
}

// ---- 进程内存明文扫描（验收①「relay 进程内存无明文」）----------------------
// 读 /proc/<pid>/mem 全部可读区找 needle；mem 打不开按「可能含」处理
// （宁严勿松——扫描失败不得当清白证明）。
bool process_memory_contains(pid_t pid, const std::string& needle) {
    const std::string maps_path =
        "/proc/" + std::to_string(pid) + "/maps";
    std::ifstream maps(maps_path);
    if (!maps) return true;
    const std::string mem_path = "/proc/" + std::to_string(pid) + "/mem";
    const int mem_fd = ::open(mem_path.c_str(), O_RDONLY);
    if (mem_fd < 0) return true;
    bool found = false;
    std::string line;
    while (std::getline(maps, line) && !found) {
        const auto dash = line.find('-');
        const auto space = dash == std::string::npos
                               ? std::string::npos
                               : line.find(' ', dash);
        if (space == std::string::npos || space + 1 >= line.size()) continue;
        if (line[space + 1] != 'r') continue;  // 只扫可读区
        try {
            const unsigned long long start =
                std::stoull(line.substr(0, dash), nullptr, 16);
            const unsigned long long end = std::stoull(
                line.substr(dash + 1, space - dash - 1), nullptr, 16);
            if (end <= start || end - start > (256ULL << 20)) continue;
            std::vector<char> buf(static_cast<std::size_t>(end - start));
            std::size_t got = 0;
            while (got < buf.size()) {
                const ssize_t n = ::pread(
                    mem_fd, buf.data() + got, buf.size() - got,
                    static_cast<off_t>(start) + static_cast<off_t>(got));
                if (n <= 0) break;
                got += static_cast<std::size_t>(n);
            }
            if (got >= needle.size()) {
                found = std::search(buf.begin(),
                                    buf.begin() + static_cast<long>(got),
                                    needle.begin(),
                                    needle.end()) !=
                        buf.begin() + static_cast<long>(got);
            }
        } catch (...) {
            continue;  // 形状怪异的 maps 行跳过
        }
    }
    ::close(mem_fd);
    return found;
}

}  // namespace

// ===========================================================================
// 剧本本体
// ===========================================================================

TEST(SwarmRelayE2E, RelayPathWhenDirectBlockedAndSwitchbackOnRecovery) {
    const std::uint16_t tcp_port = pick_free_tcp_port();
    const std::uint16_t b_udp_port = pick_free_udp_port();
    const std::string token = "relay-e2e-tok";

    // ---- 起 swarmd（--relay + 2s 空闲回收 + 100ms 清扫）----
    Proc swarmd;
    ASSERT_TRUE(proc_start_exec(swarmd, FALCON_SWARMD_BIN,
                                {"--no-conf",
                                 "--swarm-host", "127.0.0.1",
                                 "--swarm-port", std::to_string(tcp_port),
                                 "--server-token", token,
                                 "--relay",
                                 "--relay-idle-timeout-s", "2",
                                 "--relay-offer-ttl-s", "5",
                                 "--sweep-interval-ms", "100"}));
    // ---- A 端身份先行（B 的 accept 策略需要 A 的真实节点指纹）----
    SwarmTestNode node_a;

    // ---- 起 B 端辅助进程 ----
    Proc peer;
    ASSERT_TRUE(proc_start_exec(peer, FALCON_SWARM_RELAY_PEER_BIN,
                                {"--host", "127.0.0.1",
                                 "--port", std::to_string(tcp_port),
                                 "--token", token,
                                 "--peer-node-id", node_a.node_id(),
                                 "--direct-port", std::to_string(b_udp_port)}));

    // 清理保障（ASSERT 失败也全收口；finish 幂等，析构兜底重入）
    struct Guard {
        Proc& s;
        Proc& b;
        bool done = false;
        void finish() {
            if (done) return;
            done = true;
            proc_terminate(b);
            proc_terminate(s);
        }
        ~Guard() { finish(); }
    } guard{swarmd, peer};

    // swarmd 就绪（listening 行）+ B 就绪（NODE 行）
    ASSERT_TRUE(wait_until([&] {
        poll_drain(swarmd, 20);
        poll_drain(peer, 20);
        return swarmd.out.find("listening on") != std::string::npos;
    }, 5000)) << "swarmd out: " << swarmd.out << swarmd.err;
    ASSERT_TRUE(wait_until([&] {
        poll_drain(peer, 20);
        return peer.out.find("NODE ") != std::string::npos;
    }, 5000)) << "peer out: " << peer.out << peer.err;
    const std::string b_line = peer.out.substr(peer.out.find("NODE ") + 5);
    const std::string b_node_id = b_line.substr(0, b_line.find('\n'));
    ASSERT_EQ(b_node_id.size(), 32u);

    // ---- A 端（测试进程内）：注册 + relay 客户端 + 通道 ----
    auto reg = register_node_two_steps(tcp_port, node_a, reg_nonce(), token);
    ASSERT_TRUE(reg.ok) << "register a: " << reg.error_message;

    SwarmRelayClient::Config rcfg;
    rcfg.host = "127.0.0.1";
    rcfg.port = tcp_port;
    rcfg.bearer_token = token;
    rcfg.private_seed = node_a.seed();
    rcfg.public_key_der = node_a.pubkey_der();
    rcfg.connect_timeout = std::chrono::milliseconds(3000);
    rcfg.ident_timeout = std::chrono::milliseconds(3000);
    rcfg.open_timeout = std::chrono::milliseconds(3000);
    rcfg.ping_interval = std::chrono::milliseconds(1000);
    SwarmRelayClient relay_a(rcfg);
    ASSERT_TRUE(relay_a.start());

    SwarmDeviceChannel::Config ccfg;
    ccfg.peer_node_id = b_node_id;
    ccfg.initiate = true;
    ccfg.direct_host = "127.0.0.1";
    ccfg.direct_port = b_udp_port;
    ccfg.probe_interval = std::chrono::milliseconds(150);
    ccfg.probe_timeout = std::chrono::milliseconds(80);
    ccfg.fail_threshold = 2;
    SwarmDeviceChannel channel_a(relay_a, ccfg);

    std::mutex rx_m;
    std::condition_variable rx_cv;
    std::vector<std::string> rx;
    channel_a.set_message_handler([&](const std::string& plaintext) {
        std::lock_guard<std::mutex> lock(rx_m);
        rx.push_back(plaintext);
        rx_cv.notify_all();
    });
    ASSERT_TRUE(channel_a.start());

    // ---- 验收①：强制阻断直连（NAT drop），消息必须经 relay 到达 ----
    channel_a.block_direct();

    // 明文标记在 fork 之后生成（防 fork 复制堆把标记提前带进子进程）
    const std::string marker =
        "FALCON-RELAY-E2E-" +
        SwarmCrypto::bytes_to_hex(SwarmCrypto::random_bytes(8).data(), 8);

    poll_drain(swarmd, 100);
    poll_drain(peer, 100);
    ASSERT_TRUE(channel_a.send(marker))
        << "send via relay failed; sid=" << channel_a.active_sid()
        << "\ntarget=" << ccfg.peer_node_id << " a_id=" << node_a.node_id()
        << "\npeer out: " << peer.out << "\npeer err: " << peer.err
        << "\nswarmd out: " << swarmd.out << "\nswarmd err: " << swarmd.err;
    bool got_echo = false;
    {
        std::unique_lock<std::mutex> lock(rx_m);
        got_echo = rx_cv.wait_for(lock, std::chrono::seconds(5), [&] {
            return std::find(rx.begin(), rx.end(), "echo:" + marker) != rx.end();
        });
    }
    EXPECT_TRUE(got_echo) << "echo via relay not received";
    // 探活连续失败 → 通道声明 relay 形态
    EXPECT_TRUE(wait_until([&] { return channel_a.using_relay(); }, 2000));
    EXPECT_TRUE(channel_a.active_sid().empty() == false);

    // relay 状态面：会话在转发（active=1，字节计数涨）
    auto st = test::http_rpc_call(tcp_port, kRelayMethodStatus,
                                  nlohmann::json::object(), 1, token);
    EXPECT_TRUE(st.ok) << "relayStatus: " << st.error_message;
    if (st.ok) {
        EXPECT_EQ(st.result["active"].get<int>(), 1);
        EXPECT_GE(st.result["bytes_a2b"].get<std::uint64_t>(),
                  marker.size() + 16u);
    }

    // 零知识：relay 进程内存 + 日志无明文（会话确已在转发后扫描）
    poll_drain(swarmd, 200);
    EXPECT_FALSE(process_memory_contains(swarmd.pid, marker))
        << "plaintext marker found in falcon-swarmd memory";
    EXPECT_EQ(swarmd.out.find(marker), std::string::npos);
    EXPECT_EQ(swarmd.err.find(marker), std::string::npos);

    // ---- 验收③：直连恢复 → 自动切回；relay 会话空闲被回收 ----
    channel_a.unblock_direct();
    EXPECT_TRUE(wait_until([&] { return channel_a.direct_up(); }, 5000))
        << "direct probe never recovered after unblock"
        << "; peer alive=" << (::kill(peer.pid, 0) == 0)
        << "\nswarmd out: " << (poll_drain(swarmd, 100), swarmd.out)
        << "\npeer out: " << (poll_drain(peer, 100), peer.out)
        << peer.err;
    EXPECT_TRUE(wait_until([&] { return !channel_a.using_relay(); }, 2000));

    const std::string marker2 =
        "FALCON-RELAY-E2E-" +
        SwarmCrypto::bytes_to_hex(SwarmCrypto::random_bytes(8).data(), 8);
    EXPECT_TRUE(channel_a.send(marker2));
    {
        std::unique_lock<std::mutex> lock(rx_m);
        EXPECT_TRUE(rx_cv.wait_for(lock, std::chrono::seconds(5), [&] {
            return std::find(rx.begin(), rx.end(), "echo:" + marker2) !=
                   rx.end();
        }));
    }

    // 空闲超时（2s）+ 清扫（100ms）→ relay 会话回收，双端收 CLOSE "idle"
    ASSERT_TRUE(wait_until([&] {
        auto s = test::http_rpc_call(tcp_port, kRelayMethodStatus,
                                     nlohmann::json::object(), 2, token);
        return s.ok && s.result["active"].get<int>() == 0 &&
               s.result["idle_reclaims"].get<std::uint64_t>() >= 1;
    }, 8000)) << "idle reclaim never observed";

    channel_a.stop();
    relay_a.stop();
    guard.finish();
    // 停机收尾形态：SIGTERM 优雅退出（gcda）
    EXPECT_TRUE(swarmd.exited);
    SUCCEED();
}
