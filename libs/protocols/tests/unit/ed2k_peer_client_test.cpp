//! 显式 eD2K peer 源下载闭环（ED2K-002/003）与服务器按哈希查源
//!（ED2K-004）：in-process 假 peer 逐段驱动握手/排队/块传输/分块校验
//!（含损坏块重取与预算耗尽、排队等槽超时、对端早断、哈希集错集拒绝）；
//! 假服务器逐段驱动登录/IdChange/查源/FoundSources 应答（含拒登、早断、
//! 错哈希应答、低 id 源丢弃、压缩与混淆应答拒绝），并覆盖无源链接经
//! 服务器发现节点完成下载的插件级闭环；MD4 向量与本机 openssl dgst -md4
//!（legacy provider）实测值一致（RFC 1320 A.5 同值）；真 amuled 节点
//! 走查经环境变量门控（CI 无节点时跳过，本机验收时打开）。

#include "ed2k_peer_client.hpp"
#include "ed2k_kad_client.hpp"
#include "ed2k_server_client.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "md4.hpp"

#include "ed2k_plugin.hpp"

#include <falcon/download_task.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/protocol_registry.hpp>

namespace {

using falcon::protocols::ED2KHandler;
using falcon::protocols::Ed2kPeerClientConfig;
using falcon::protocols::Ed2kPeerDownloadResult;
using falcon::protocols::ed2k_download_from_peer;
using falcon::protocols::ed2k::Ed2kServerClientConfig;
using falcon::protocols::ed2k::Ed2kServerQueryResult;
using falcon::protocols::ed2k::Ed2kKadClientConfig;
using falcon::protocols::ed2k::Ed2kKadQueryResult;
using falcon::protocols::ed2k::Md4;
using falcon::protocols::ed2k::ed2k_find_sources;
using falcon::protocols::ed2k::ed2k_kad_find_sources;
using falcon::protocols::ed2k::ed2k_kad_node_list;
using falcon::protocols::ed2k::ed2k_server_list;
using falcon::protocols::ed2k::ed2k_set_kad_node_list;
using falcon::protocols::ed2k::ed2k_set_server_list;
using falcon::protocols::ed2k::md4;
using falcon::DownloadOptions;
using falcon::DownloadTask;
using falcon::TaskStatus;

/// aMule Constants.h PARTSIZE（实现内 kPartSize 同值）；多分片测试以
/// 此为分块边界
constexpr uint64_t kTestPartSize = 9728000;

/// 小端编码器（与被测实现同形制）
class Enc {
public:
    void u8(uint8_t v) { b_.push_back(v); }
    void u16(uint16_t v) {
        b_.push_back(static_cast<uint8_t>(v & 0xFF));
        b_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            b_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
        }
    }
    void bytes(const void* data, size_t len) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        b_.insert(b_.end(), p, p + len);
    }
    void string_tag(uint8_t name, const std::string& value) {
        u8(0x02);
        u16(1);
        u8(name);
        u16(static_cast<uint16_t>(value.size()));
        bytes(value.data(), value.size());
    }
    const std::vector<uint8_t>& data() const { return b_; }

private:
    std::vector<uint8_t> b_;
};

/// 假 peer 服务器：顺序接受多连接（损坏块重取要换新连接），按模式
/// 驱动协议面；block_hashes 非空时按真形制应答哈希集（u16 块数 +
/// 块哈希序列），否则回遗留单条目形制（单分片客户端不发 0x51）
class FakePeer {
public:
    enum class Mode { kServe, kStallQueue, kCloseAfterHello,
                      kCloseAfterBlock0 };

    FakePeer(Mode mode, const std::array<uint8_t, 16>& file_hash,
             std::vector<uint8_t> file,
             std::vector<std::array<uint8_t, 16>> block_hashes = {},
             unsigned corrupt_block0_connections = 0,
             int hashset_count_override = -1)
        : mode_(mode),
          file_hash_(file_hash),
          file_(std::move(file)),
          block_hashes_(std::move(block_hashes)),
          corrupt_block0_connections_(corrupt_block0_connections),
          hashset_count_override_(hashset_count_override) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ready_ = ::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr),
                        sizeof(addr)) == 0 &&
                 ::listen(listen_fd_, 4) == 0;
        if (ready_) {
            socklen_t len = sizeof(addr);
            ::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr),
                          &len);
            port_ = ntohs(addr.sin_port);
            thread_ = std::thread([this] { serve(); });
        }
    }
    ~FakePeer() {
        stop_ = true;
        ::close(listen_fd_);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    bool ready() const { return ready_; }
    uint16_t port() const { return port_; }
    unsigned connections_served() const { return conn_index_.load(); }
    void release_queue() noexcept { queue_released_.store(true); }

    /// 已交付区间（线程在析构 join 后读取；续传测试据此断言「块 0 从未
    /// 被重新请求」）
    const std::vector<std::pair<uint32_t, uint32_t>>& ranges_served()
        const {
        return ranges_served_;
    }

private:
    /// 收一包（0xE3/0xC5 包封；返回 false = 对端关/错）
    static bool read_packet(int fd, uint8_t& opcode,
                            std::vector<uint8_t>& payload) {
        uint8_t proto = 0;
        if (!read_full(fd, &proto, 1)) {
            return false;
        }
        uint32_t len = 0;
        if (proto == 0xC5) {
            uint8_t b[2];
            if (!read_full(fd, b, 2)) {
                return false;
            }
            len = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8);
        } else {
            uint8_t b[4];
            if (!read_full(fd, b, 4)) {
                return false;
            }
            len = static_cast<uint32_t>(b[0]) |
                  (static_cast<uint32_t>(b[1]) << 8) |
                  (static_cast<uint32_t>(b[2]) << 16) |
                  (static_cast<uint32_t>(b[3]) << 24);
        }
        if (!read_full(fd, &opcode, 1)) {
            return false;
        }
        // 长度字段含操作码本身（与真实 eD2K 对端同规）
        if (len == 0) {
            return false;
        }
        payload.assign(len - 1, 0);
        return len == 1 || read_full(fd, payload.data(), len - 1);
    }

    static bool read_full(int fd, void* buf, size_t want) {
        auto* p = static_cast<uint8_t*>(buf);
        size_t got = 0;
        while (got < want) {
            const ssize_t n = ::recv(fd, p + got, want - got, 0);
            if (n <= 0) {
                return false;
            }
            got += static_cast<size_t>(n);
        }
        return true;
    }

    static bool send_packet(int fd, uint8_t opcode,
                            const std::vector<uint8_t>& payload) {
        Enc head;
        head.u8(0xE3);
        head.u32(static_cast<uint32_t>(payload.size()) + 1);
        std::vector<uint8_t> frame = head.data();
        frame.push_back(opcode);
        frame.insert(frame.end(), payload.begin(), payload.end());
        size_t sent = 0;
        while (sent < frame.size()) {
            const ssize_t n =
                ::send(fd, frame.data() + sent, frame.size() - sent, 0);
            if (n <= 0) {
                return false;
            }
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    void serve() {
        // 顺序接受连接（重取会话 = 新连接）。poll 控时轮询而不是阻塞
        // accept：另一线程 close(listen_fd_) 不会唤醒阻塞中的 accept
        //（fd 关闭不打断他线程在途调用），join 会永久挂死
        while (!stop_) {
            ::pollfd pfd{listen_fd_, POLLIN, 0};
            if (::poll(&pfd, 1, 100) <= 0) {
                continue;
            }
            const int conn = ::accept(listen_fd_, nullptr, nullptr);
            if (conn < 0) {
                return;
            }
            const unsigned index = conn_index_++;
            handle_connection(conn, index);
            ::close(conn);
        }
    }

    void handle_connection(int conn, unsigned index) {
        bool hello_seen = false;
        while (true) {
            uint8_t opcode = 0;
            std::vector<uint8_t> payload;
            if (!read_packet(conn, opcode, payload)) {
                return;
            }
            if (opcode == 0x01 && !hello_seen) {
                // HelloAnswer：hash + id + port + 1 个 CT_Name 标签
                Enc ans;
                ans.u8(16);
                const uint8_t ph[16] = {};
                ans.bytes(ph, 16);
                ans.u32(0x7F000001u);
                ans.u16(4662);
                ans.u32(1);
                ans.string_tag(0x01, "falcon-fake-peer");
                if (!send_packet(conn, 0x18, ans.data())) {
                    return;
                }
                // eMuleInfo（0xC5 0x91）：版本 + 协议版本 + 0 标签
                //（u16 长度含操作码）
                Enc info;
                info.u8(0x40);
                info.u8(0x01);
                info.u32(0);
                std::vector<uint8_t> frame = info.data();
                frame.insert(frame.begin(), {0xC5, 0x07, 0x00, 0x91});
                size_t sent = 0;
                while (sent < frame.size()) {
                    const ssize_t n =
                        ::send(conn, frame.data() + sent, frame.size() - sent,
                               0);
                    if (n <= 0) {
                        return;
                    }
                    sent += static_cast<size_t>(n);
                }
                hello_seen = true;
                if (mode_ == Mode::kCloseAfterHello) {
                    return;
                }
            } else if (opcode == 0x58) {
                // 0x59 名字应答 + 0x58 可用性应答（载荷被被测端忽略）；
                // 哈希一律裸 16 字节（无 u8 前缀，同真 aMule 形制）
                Enc name;
                name.bytes(file_hash_.data(), 16);
                name.u32(1);
                name.string_tag(0x01, "payload.bin");
                if (!send_packet(conn, 0x59, name.data())) {
                    return;
                }
                Enc avail;
                avail.bytes(file_hash_.data(), 16);
                avail.u8(16);
                const uint8_t uh[16] = {};
                avail.bytes(uh, 16);
                avail.u32(1);
                if (!send_packet(conn, 0x58, avail.data())) {
                    return;
                }
            } else if (opcode == 0x51) {
                if (block_hashes_.empty()) {
                    // 遗留形制：裸 hash + u32 count=1 + 文件哈希本体
                    Enc set;
                    set.bytes(file_hash_.data(), 16);
                    set.u32(1);
                    set.bytes(file_hash_.data(), 16);
                    if (!send_packet(conn, 0x52, set.data())) {
                        return;
                    }
                } else {
                    // 真形制（aMule 系）：裸文件哈希 + u16 块数 + 块哈希。
                    // count 覆盖面用于错集测试：条目按 count 补齐（垃圾
                    // 填充），保证 count 与载荷自洽，让被测端走到
                    // 「条目数 vs 分块数」的形制判别而不是计数校验
                    Enc set;
                    set.bytes(file_hash_.data(), 16);
                    const size_t count =
                        hashset_count_override_ >= 0
                            ? static_cast<size_t>(hashset_count_override_)
                            : block_hashes_.size();
                    set.u16(static_cast<uint16_t>(count));
                    for (size_t i = 0; i < count; ++i) {
                        if (i < block_hashes_.size()) {
                            set.bytes(block_hashes_[i].data(), 16);
                        } else {
                            const uint8_t junk[16] = {};
                            set.bytes(junk, 16);
                        }
                    }
                    if (!send_packet(conn, 0x52, set.data())) {
                        return;
                    }
                }
            } else if (opcode == 0x54) {
                Enc rank;
                rank.u16(mode_ == Mode::kStallQueue ? 7 : 1);
                if (!send_packet(conn, 0x5C, rank.data())) {
                    return;
                }
                if (mode_ == Mode::kStallQueue && !queue_released_.load()) {
                    continue;  // 静默排队；接收侧必须能及时观察 pause/cancel
                }
                if (!send_packet(conn, 0x55, {})) {
                    return;
                }
            } else if (opcode == 0x47 && !file_.empty()) {
                // RequestParts：裸 hash(16) + 3 起点 + 3 终点（分组线形制，
                // 同真 aMule 的读序）；逐区间拆两包 SendingPart。
                // 前 corrupt_block0_connections_ 个连接把块 0 区间的数据
                // 打坏一个字节（客户端应判块坏并换连接重取）
                if (payload.size() < 16 + 24) {
                    continue;
                }
                uint32_t starts[3] = {};
                uint32_t ends[3] = {};
                for (int i = 0; i < 3; ++i) {
                    for (size_t k = 0; k < 4; ++k) {
                        starts[i] |= static_cast<uint32_t>(
                                         payload[16 + 4 * i + k])
                                     << static_cast<uint8_t>(8 * k);
                        ends[i] |= static_cast<uint32_t>(
                                       payload[28 + 4 * i + k])
                                   << static_cast<uint8_t>(8 * k);
                    }
                }
                const bool corrupt =
                    index < corrupt_block0_connections_ &&
                    starts[0] < kTestPartSize;
                for (int i = 0; i < 3; ++i) {
                    if (ends[i] <= starts[i]) {
                        continue;  // 空区间
                    }
                    const uint32_t mid = starts[i] + (ends[i] - starts[i]) / 2;
                    if (!send_sending_part(conn, starts[i], mid, corrupt)) {
                        return;
                    }
                    if (!send_sending_part(conn, mid, ends[i], corrupt)) {
                        return;
                    }
                    ranges_served_.push_back({starts[i], ends[i]});
                }
                // 续传走查（ED2K-007）：块 0 完整交付（请求区间触到块 0
                // 末尾边界）即断连，制造「已验块 0 + 块 1 中断」的残局
                if (mode_ == Mode::kCloseAfterBlock0 &&
                    (ends[0] >= kTestPartSize || ends[1] >= kTestPartSize ||
                     ends[2] >= kTestPartSize)) {
                    return;
                }
            }
        }
    }

    /// 发一段 [start, end)（真形制：16B 哈希 + 尾后区间 + 数据）；
    /// corrupt 时把数据末字节翻转（不动 file_ 本体）
    bool send_sending_part(int conn, uint32_t start, uint32_t end,
                           bool corrupt) const {
        Enc part;
        part.bytes(file_hash_.data(), file_hash_.size());
        part.u32(start);
        part.u32(end);
        if (corrupt) {
            std::vector<uint8_t> slice(file_.begin() + start,
                                       file_.begin() + end);
            slice.back() = static_cast<uint8_t>(slice.back() ^ 0xFF);
            part.bytes(slice.data(), slice.size());
        } else {
            part.bytes(file_.data() + start, end - start);
        }
        return send_packet(conn, 0x46, part.data());
    }

    Mode mode_;
    std::vector<std::pair<uint32_t, uint32_t>> ranges_served_;
    std::array<uint8_t, 16> file_hash_{};
    std::vector<uint8_t> file_;
    std::vector<std::array<uint8_t, 16>> block_hashes_;
    unsigned corrupt_block0_connections_ = 0;
    int hashset_count_override_ = -1;
    std::atomic<unsigned> conn_index_{0};
    std::atomic<bool> queue_released_{false};
    bool stop_ = false;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    bool ready_ = false;
    std::thread thread_;
};

/// 300KB 确定性图样载荷
std::vector<uint8_t> pattern_payload(size_t size) {
    std::vector<uint8_t> v(size);
    for (size_t i = 0; i < size; ++i) {
        v[i] = static_cast<uint8_t>((i * 31 + (i >> 9) * 7) & 0xFF);
    }
    return v;
}

/// 第二种确定性图样（分块 1 内容，与分块 0 图样可区分）
std::vector<uint8_t> pattern_b(size_t size) {
    std::vector<uint8_t> v(size);
    for (size_t i = 0; i < size; ++i) {
        v[i] = static_cast<uint8_t>((i * 17 + 5 + (i >> 7) * 3) & 0xFF);
    }
    return v;
}

/// eD2K 多分片文件哈希 = md4(concat(块哈希))
std::array<uint8_t, 16> hash_of_hashes(
    const std::vector<std::array<uint8_t, 16>>& blocks) {
    std::vector<uint8_t> joined;
    joined.reserve(blocks.size() * 16);
    for (const auto& block : blocks) {
        joined.insert(joined.end(), block.begin(), block.end());
    }
    return md4(joined);
}

std::string to_hex(const std::array<uint8_t, 16>& hash) {
    static const char* kDigits = "0123456789abcdef";
    std::string out(32, '0');
    for (size_t i = 0; i < 16; ++i) {
        out[2 * i] = kDigits[hash[i] >> 4];
        out[2 * i + 1] = kDigits[hash[i] & 0x0F];
    }
    return out;
}

/// 测试侧小端读（断言被测端登录/查源帧的线形制）
uint16_t le_u16(const std::vector<uint8_t>& v, size_t off) {
    return static_cast<uint16_t>(
        v[off] | (static_cast<uint16_t>(v[off + 1]) << 8));
}

uint32_t le_u32(const std::vector<uint8_t>& v, size_t off) {
    return static_cast<uint32_t>(v[off]) |
           (static_cast<uint32_t>(v[off + 1]) << 8) |
           (static_cast<uint32_t>(v[off + 2]) << 16) |
           (static_cast<uint32_t>(v[off + 3]) << 24);
}

/// 假 eD2K 服务器（ED2K-004）：单连接会话——收登录（捕获线载荷供测试
/// 断言形制）→ 按模式回 IdChange（拒登 = id 0）+ ServerStatus → 收
/// GetSources（捕获）→ FoundSources 应答（kServe 在真源后附加一条低 id
/// 条目，被测端必须丢弃计数）→ 关连接（kNoSources 挂住连接等客户端
/// 窗口自己耗尽）。捕获面以互斥量保护：客户端返回可能早于服务器线程
/// 收尾，裸读会与写侧无同步。
class FakeServer {
public:
    enum class Mode {
        kServe,              ///< 正常应答源后关连接
        kRejectLogin,        ///< IdChange id=0（服务器拒登即断）
        kCloseAfterLogin,    ///< 收到登录即断开（登录回路无 IdChange）
        kWrongHashThenClose, ///< 以别的文件哈希应答一次后断开
        kNoSources,          ///< FoundSources count=0 后保持连接
        kDuplicateAnswer,    ///< 同一应答连发两次（分包/重发语义）
        kCompressedAnswer,   ///< 0x33 压缩应答（本端未广告 zlib）
        kObfuscatedAnswer,   ///< 0x44 混淆应答（本端未协商）
    };

    FakeServer(Mode mode, const std::array<uint8_t, 16>& file_hash,
               std::vector<std::string> sources,
               uint32_t assigned_id = 0x40000001u)
        : mode_(mode),
          file_hash_(file_hash),
          sources_(std::move(sources)),
          assigned_id_(assigned_id) {
        wrong_hash_ = file_hash_;
        wrong_hash_[0] = static_cast<uint8_t>(wrong_hash_[0] ^ 0xFF);
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ready_ = ::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr),
                        sizeof(addr)) == 0 &&
                 ::listen(listen_fd_, 4) == 0;
        if (ready_) {
            socklen_t len = sizeof(addr);
            ::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr),
                          &len);
            port_ = ntohs(addr.sin_port);
            thread_ = std::thread([this] { serve(); });
        }
    }
    ~FakeServer() {
        stop_ = true;
        ::close(listen_fd_);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    bool ready() const { return ready_; }
    uint16_t port() const { return port_; }
    unsigned connections_served() const { return conn_index_.load(); }

    /// 登录帧载荷（OP_LOGINREQUEST 操作码之后的全部字节）
    std::vector<uint8_t> login_payload() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return login_payload_;
    }

    /// GetSources 帧载荷
    std::vector<uint8_t> getsources_payload() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return getsources_payload_;
    }

private:
    /// 收一包（0xE3 包封；返回 false = 对端关/错）
    static bool read_packet(int fd, uint8_t& opcode,
                            std::vector<uint8_t>& payload) {
        uint8_t proto = 0;
        if (!read_full(fd, &proto, 1) || proto != 0xE3) {
            return false;
        }
        uint8_t b[4];
        if (!read_full(fd, b, 4)) {
            return false;
        }
        const uint32_t len = static_cast<uint32_t>(b[0]) |
                             (static_cast<uint32_t>(b[1]) << 8) |
                             (static_cast<uint32_t>(b[2]) << 16) |
                             (static_cast<uint32_t>(b[3]) << 24);
        if (!read_full(fd, &opcode, 1) || len == 0) {
            return false;
        }
        payload.assign(len - 1, 0);
        return len == 1 || read_full(fd, payload.data(), len - 1);
    }

    static bool read_full(int fd, void* buf, size_t want) {
        auto* p = static_cast<uint8_t*>(buf);
        size_t got = 0;
        while (got < want) {
            const ssize_t n = ::recv(fd, p + got, want - got, 0);
            if (n <= 0) {
                return false;
            }
            got += static_cast<size_t>(n);
        }
        return true;
    }

    static bool send_packet(int fd, uint8_t opcode,
                            const std::vector<uint8_t>& payload) {
        Enc head;
        head.u8(0xE3);
        head.u32(static_cast<uint32_t>(payload.size()) + 1);
        std::vector<uint8_t> frame = head.data();
        frame.push_back(opcode);
        frame.insert(frame.end(), payload.begin(), payload.end());
        size_t sent = 0;
        while (sent < frame.size()) {
            const ssize_t n =
                ::send(fd, frame.data() + sent, frame.size() - sent, 0);
            if (n <= 0) {
                return false;
            }
            sent += static_cast<size_t>(n);
        }
        return true;
    }

    void serve() {
        // 同 FakePeer：poll 控时轮询而非阻塞 accept（fd 关闭不打断
        // 他线程在途调用，阻塞 accept 会让 join 永久挂死）
        while (!stop_) {
            ::pollfd pfd{listen_fd_, POLLIN, 0};
            if (::poll(&pfd, 1, 100) <= 0) {
                continue;
            }
            const int conn = ::accept(listen_fd_, nullptr, nullptr);
            if (conn < 0) {
                return;
            }
            conn_index_.fetch_add(1);
            handle_connection(conn);
            ::close(conn);
        }
    }

    void handle_connection(int conn) {
        uint8_t opcode = 0;
        std::vector<uint8_t> payload;
        if (!read_packet(conn, opcode, payload)) {
            return;
        }
        if (opcode != 0x01) {
            return;  // 服务器会话首帧必是登录
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            login_payload_ = payload;
        }
        if (mode_ == Mode::kCloseAfterLogin) {
            return;
        }
        if (mode_ == Mode::kRejectLogin) {
            // aMule：id 0 = 放弃高 id 回调验证，拒登即断
            Enc id;
            id.u32(0);
            send_packet(conn, 0x40, id.data());
            return;
        }
        {
            Enc id;
            id.u32(assigned_id_);
            if (!send_packet(conn, 0x40, id.data())) {
                return;
            }
            // ServerStatus：<users u32><files u32>（登录回路顺路信息帧）
            Enc status;
            status.u32(kStatusUsers);
            status.u32(kStatusFiles);
            if (!send_packet(conn, 0x34, status.data())) {
                return;
            }
        }
        if (!read_packet(conn, opcode, payload)) {
            return;
        }
        if (opcode != 0x19) {
            return;  // GetSources 帧之后才谈应答
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            getsources_payload_ = payload;
        }
        if (mode_ == Mode::kCompressedAnswer) {
            send_packet(conn, 0x33, sources_payload(wrong_hash_, sources_));
            return;
        }
        if (mode_ == Mode::kObfuscatedAnswer) {
            send_packet(conn, 0x44, sources_payload(wrong_hash_, sources_));
            return;
        }
        if (mode_ == Mode::kWrongHashThenClose) {
            // 答非所问后断开：被测端应报「close before answering」，
            // 不能把别的文件的源当成本文件的收口
            send_packet(conn, 0x42, sources_payload(wrong_hash_, sources_));
            return;
        }
        send_packet(conn, 0x42, sources_payload(file_hash_, sources_));
        if (mode_ == Mode::kDuplicateAnswer) {
            send_packet(conn, 0x42, sources_payload(file_hash_, sources_));
        }
        if (mode_ == Mode::kServe || mode_ == Mode::kDuplicateAnswer) {
            return;  // 答毕关连接：客户端按已答源收口
        }
        // kNoSources：count=0 应答后挂住连接，等客户端窗口耗尽自己走
        while (read_packet(conn, opcode, payload)) {
        }
    }

    /// FoundSources 载荷：hash16 + u8 count + {u32 id, u16 port}*；
    /// 仅 kServe 在末尾附加一条低 id 条目（0x00C00001 < 16777216），
    /// 被测端必须丢弃计数而不是当可直连源
    std::vector<uint8_t> sources_payload(
        const std::array<uint8_t, 16>& hash,
        const std::vector<std::string>& sources) const {
        Enc enc;
        enc.bytes(hash.data(), hash.size());
        const bool with_low_id = mode_ == Mode::kServe;
        enc.u8(static_cast<uint8_t>(sources.size() + (with_low_id ? 1 : 0)));
        for (const auto& source : sources) {
            const auto sep = source.rfind(':');
            enc.u32(dotted_to_wire(source.substr(0, sep)));
            enc.u16(static_cast<uint16_t>(std::stoul(source.substr(sep + 1))));
        }
        if (with_low_id) {
            enc.u32(0x00C00001u);
            enc.u16(9999);
        }
        return enc.data();
    }

    /// 点分 IP → 线上 u32（LE 编码后字节序 = 点分序：127.0.0.1 =
    /// 0x0100007F，与被测端 ipv4_to_dotted 互逆）
    static uint32_t dotted_to_wire(const std::string& host) {
        unsigned a = 0, b = 0, c = 0, d = 0;
        std::sscanf(host.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d);
        return static_cast<uint32_t>(a) | (static_cast<uint32_t>(b) << 8) |
               (static_cast<uint32_t>(c) << 16) |
               (static_cast<uint32_t>(d) << 24);
    }

    static constexpr uint32_t kStatusUsers = 1234;
    static constexpr uint32_t kStatusFiles = 5678;

    Mode mode_;
    std::array<uint8_t, 16> file_hash_{};
    std::array<uint8_t, 16> wrong_hash_{};
    std::vector<std::string> sources_;
    uint32_t assigned_id_ = 0;
    std::atomic<unsigned> conn_index_{0};
    mutable std::mutex mutex_;
    std::vector<uint8_t> login_payload_;
    std::vector<uint8_t> getsources_payload_;
    bool stop_ = false;
    int listen_fd_ = -1;
    uint16_t port_ = 0;
    bool ready_ = false;
    std::thread thread_;
};

/// 全量落盘 sink（内存向量；按 offset 定位写，损坏块重取即重写同段）
struct VectorSink {
    std::vector<uint8_t> out;
    bool fail = false;
    bool write(uint64_t offset, const uint8_t* data, size_t len) {
        if (fail) {
            return false;
        }
        if (offset + len > out.size()) {
            return false;
        }
        std::memcpy(out.data() + offset, data, len);
        return true;
    }
};

/* ---- MD4 本体（ED2K-003 校验面的地基） ---- */

TEST(Ed2kMd4Test, KnownVectorsMatchRfc1320)
{
    // 向量与本机 `openssl dgst -md4 -provider legacy` 实测一致
    //（RFC 1320 A.5 同值）
    EXPECT_EQ("31d6cfe0d16ae931b73c59d7e0c089c0",
              to_hex(md4(nullptr, 0)));
    const uint8_t a = 'a';
    EXPECT_EQ("bde52cb31de33e46245e05fbdbd6fb24", to_hex(md4(&a, 1)));
    EXPECT_EQ("a448017aaf21d8525fc10ae87aa6729d",
              to_hex(md4(reinterpret_cast<const uint8_t*>("abc"), 3)));
    EXPECT_EQ("d9130a8164549fe818874806e1c7014b",
              to_hex(md4(reinterpret_cast<const uint8_t*>("message digest"),
                         14)));
}

TEST(Ed2kMd4Test, StreamingMatchesOneShotAcrossBoundaries)
{
    // 流式与一次性同实现不同路径：跨块（64B 整倍）与填充两块形制都要合拢
    const std::vector<uint8_t> data = pattern_payload(300000);
    const auto whole = md4(data);
    for (const size_t chunk :
         {size_t{1}, size_t{3}, size_t{63}, size_t{64}, size_t{55},
          size_t{56}, size_t{57}, size_t{127}, size_t{128}, size_t{4096}}) {
        Md4 ctx;
        for (size_t off = 0; off < data.size(); off += chunk) {
            const size_t take =
                std::min(chunk, data.size() - off);
            ctx.update(data.data() + off, take);
        }
        EXPECT_EQ(to_hex(whole), to_hex(ctx.finish()))
            << "chunk " << chunk << " diverged";
    }
}

/* ---- peer 会话：传输 + 分块校验 ---- */

TEST(Ed2kPeerClientTest, DownloadsWholeFileFromFakePeer)
{
    const auto payload = pattern_payload(300000);
    // 真哈希：单分片文件校验基线即文件哈希，客户端收齐会内部比对
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());

    Ed2kPeerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.slot_wait_timeout = std::chrono::milliseconds(5000);

    VectorSink sink;
    sink.out.resize(payload.size());
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", peer.port(), hash, payload.size(),
        [&sink](uint64_t off, const uint8_t* d, size_t n) {
            return sink.write(off, d, n);
        });
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(payload.size(), result.bytes_received);
    EXPECT_EQ(0u, result.corrupted_blocks_refetched);
    EXPECT_EQ(1u, result.queue_rank_seen);
    EXPECT_EQ("falcon-fake-peer", result.peer_name);
    EXPECT_EQ(payload, sink.out) << "payload bytes diverged";
}

TEST(Ed2kPeerClientTest, CorruptBlockRefetchedOnFreshConnection)
{
    // 两分片文件（9728000 + 524288）：首个连接把分块 0 数据打坏，
    // 客户端应判块坏、换新连接重取整块并复验通过
    auto block0 = pattern_payload(static_cast<size_t>(kTestPartSize));
    auto block1 = pattern_b(524288);
    std::vector<std::array<uint8_t, 16>> block_hashes = {md4(block0),
                                                         md4(block1)};
    const auto file_hash = hash_of_hashes(block_hashes);
    std::vector<uint8_t> file = block0;
    file.insert(file.end(), block1.begin(), block1.end());

    FakePeer peer(FakePeer::Mode::kServe, file_hash, file, block_hashes,
                  /*corrupt_block0_connections=*/1);
    ASSERT_TRUE(peer.ready());

    Ed2kPeerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.slot_wait_timeout = std::chrono::milliseconds(5000);

    VectorSink sink;
    sink.out.resize(file.size());
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", peer.port(), file_hash, file.size(),
        [&sink](uint64_t off, const uint8_t* d, size_t n) {
            return sink.write(off, d, n);
        }, {}, nullptr, config);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_EQ(1u, result.corrupted_blocks_refetched);
    // 线上字节 = 全文件 + 重取的整块 0
    EXPECT_EQ(file.size() + kTestPartSize, result.bytes_received);
    EXPECT_EQ(2u, peer.connections_served());
    EXPECT_EQ(file, sink.out) << "payload bytes diverged after refetch";
}

TEST(Ed2kPeerClientTest, CorruptBlockBeyondRetryBudgetFails)
{
    // 每个连接都把分块 0 打坏：预算（默认 2）耗尽后整体失败并带块号
    auto block0 = pattern_payload(static_cast<size_t>(kTestPartSize));
    auto block1 = pattern_b(524288);
    std::vector<std::array<uint8_t, 16>> block_hashes = {md4(block0),
                                                         md4(block1)};
    const auto file_hash = hash_of_hashes(block_hashes);
    std::vector<uint8_t> file = block0;
    file.insert(file.end(), block1.begin(), block1.end());

    FakePeer peer(FakePeer::Mode::kServe, file_hash, file, block_hashes,
                  /*corrupt_block0_connections=*/99);
    ASSERT_TRUE(peer.ready());

    Ed2kPeerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.slot_wait_timeout = std::chrono::milliseconds(5000);

    VectorSink sink;
    sink.out.resize(file.size());
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", peer.port(), file_hash, file.size(),
        [&sink](uint64_t off, const uint8_t* d, size_t n) {
            return sink.write(off, d, n);
        }, {}, nullptr, config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos, result.error.find("block 0"))
        << result.error;
    EXPECT_NE(std::string::npos, result.error.find("retries exhausted"))
        << result.error;
    EXPECT_EQ(2u, result.corrupted_blocks_refetched);
    // 全文件 + 两次整块重取
    EXPECT_EQ(file.size() + 2 * kTestPartSize, result.bytes_received);
    EXPECT_EQ(3u, peer.connections_served());
}

TEST(Ed2kPeerClientTest, HashsetEntryCountMismatchRejected)
{
    // 哈希集条目数对不上分块数（且首条目非文件哈希）→ 拒收报错
    auto block0 = pattern_payload(static_cast<size_t>(kTestPartSize));
    auto block1 = pattern_b(524288);
    std::vector<std::array<uint8_t, 16>> block_hashes = {md4(block0),
                                                         md4(block1)};
    const auto file_hash = hash_of_hashes(block_hashes);
    std::vector<uint8_t> file = block0;
    file.insert(file.end(), block1.begin(), block1.end());

    FakePeer peer(FakePeer::Mode::kServe, file_hash, file, block_hashes,
                  0, /*hashset_count_override=*/5);
    ASSERT_TRUE(peer.ready());

    Ed2kPeerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.slot_wait_timeout = std::chrono::milliseconds(5000);

    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", peer.port(), file_hash, file.size(),
        [](uint64_t, const uint8_t*, size_t) { return true; }, {}, nullptr,
        config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos, result.error.find("inconsistent with part"))
        << result.error;
}

TEST(Ed2kPeerClientTest, QueueStallTimesOutWithRankRecorded)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x42);
    FakePeer peer(FakePeer::Mode::kStallQueue, hash, {});
    ASSERT_TRUE(peer.ready());

    Ed2kPeerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.slot_wait_timeout = std::chrono::milliseconds(600);

    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", peer.port(), hash, 1024,
        [](uint64_t, const uint8_t*, size_t) { return true; }, {}, nullptr,
        config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos, result.error.find("slot not granted"))
        << result.error;
    EXPECT_EQ(7u, result.queue_rank_seen);
}

TEST(Ed2kPeerClientTest, PeerClosingAfterHelloIsHandshakeError)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x11);
    FakePeer peer(FakePeer::Mode::kCloseAfterHello, hash, {});
    ASSERT_TRUE(peer.ready());

    Ed2kPeerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.slot_wait_timeout = std::chrono::milliseconds(3000);

    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", peer.port(), hash, 1024,
        [](uint64_t, const uint8_t*, size_t) { return true; }, {}, nullptr,
        config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos, result.error.find("closed")) << result.error;
}

TEST(Ed2kPeerClientTest, FileSizeBoundsRejectedBeforeConnect)
{
    std::array<uint8_t, 16> hash{};
    const Ed2kPeerDownloadResult zero = ed2k_download_from_peer(
        "127.0.0.1", 1, hash, 0,
        [](uint64_t, const uint8_t*, size_t) { return true; });
    EXPECT_FALSE(zero.ok);
    EXPECT_NE(std::string::npos, zero.error.find("size out of classic"));

    const Ed2kPeerDownloadResult huge = ed2k_download_from_peer(
        "127.0.0.1", 1, hash, 0x100000000ull,
        [](uint64_t, const uint8_t*, size_t) { return true; });
    EXPECT_FALSE(huge.ok);
    EXPECT_NE(std::string::npos, huge.error.find("size out of classic"));
}

/* ---- 服务器查源会话（ED2K-004）---- */

TEST(Ed2kServerClientTest, LoginShapeAndSourceAnswer)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    FakeServer server(FakeServer::Mode::kServe, hash,
                      {"127.0.0.1:4662", "10.0.0.7:5001"});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.client_port = 41234;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.sources_wait = std::chrono::milliseconds(800);

    const Ed2kServerQueryResult result = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, payload.size(), config);
    ASSERT_TRUE(result.ok) << result.error;
    // 高 id 源按应答序收全；附加的低 id 条目被丢弃计数
    ASSERT_EQ(2u, result.sources.size());
    EXPECT_EQ("127.0.0.1:4662", result.sources[0]);
    EXPECT_EQ("10.0.0.7:5001", result.sources[1]);
    EXPECT_EQ(1u, result.low_id_dropped);
    EXPECT_EQ(0x40000001u, result.assigned_id);
    EXPECT_EQ(1234u, result.server_users);
    EXPECT_EQ(5678u, result.server_files);
    EXPECT_EQ(1u, server.connections_served());

    // 登录帧形制：hash16 + u32 id(0) + u16 端口 + u32 标签数(4) +
    // name/version/server-flags/emule-version 四标签（数值名标签 =
    // u8 类型 + u16(1) + u8 名 id + 值；共 16+4+2+4+12+8+8+8 = 62）
    const std::vector<uint8_t> login = server.login_payload();
    ASSERT_EQ(62u, login.size());
    bool hash_has_bits = false;
    for (size_t i = 0; i < 16; ++i) {
        hash_has_bits = hash_has_bits || login[i] != 0;
    }
    EXPECT_TRUE(hash_has_bits) << "user hash is all zero";
    EXPECT_EQ(0u, le_u32(login, 16));      // 登录时尚无客户端 id
    EXPECT_EQ(41234u, le_u16(login, 20));  // 自报本端端口
    EXPECT_EQ(4u, le_u32(login, 22));      // 标签数
    size_t off = 26;
    EXPECT_EQ(0x02, login[off]);  // CT_Name 字符串标签
    EXPECT_EQ(1u, le_u16(login, off + 1));
    EXPECT_EQ(0x01, login[off + 3]);
    EXPECT_EQ(6u, le_u16(login, off + 4));  // "Falcon"
    EXPECT_EQ(0, std::memcmp(&login[off + 6], "Falcon", 6));
    off += 12;
    EXPECT_EQ(0x03, login[off]);  // CT_VERSION = 0x3C
    EXPECT_EQ(1u, le_u16(login, off + 1));
    EXPECT_EQ(0x11, login[off + 3]);
    EXPECT_EQ(0x3Cu, le_u32(login, off + 4));
    off += 8;
    EXPECT_EQ(0x03, login[off]);  // CT_SERVER_FLAGS u32 标签
    EXPECT_EQ(1u, le_u16(login, off + 1));
    EXPECT_EQ(0x20, login[off + 3]);
    EXPECT_EQ(0x0118u, le_u32(login, off + 4));
    off += 8;
    EXPECT_EQ(0x03, login[off]);  // CT_EMULE_VERSION u32 标签
    EXPECT_EQ(1u, le_u16(login, off + 1));
    EXPECT_EQ(0xFB, login[off + 3]);
    EXPECT_EQ(60u << 10, le_u32(login, off + 4));
    off += 8;
    EXPECT_EQ(login.size(), off);

    // 查源帧形制：hash16 + u32 文件大小
    const std::vector<uint8_t> query = server.getsources_payload();
    ASSERT_EQ(20u, query.size());
    EXPECT_EQ(0, std::memcmp(query.data(), hash.data(), 16));
    EXPECT_EQ(payload.size(), le_u32(query, 16));
}

TEST(Ed2kServerClientTest, DuplicateAnswerEntriesDeduplicated)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x5A);
    FakeServer server(FakeServer::Mode::kDuplicateAnswer, hash,
                      {"127.0.0.1:4662", "10.0.0.7:5001"});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.sources_wait = std::chrono::milliseconds(800);

    const Ed2kServerQueryResult result = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, 1024, config);
    ASSERT_TRUE(result.ok) << result.error;
    // 两次同答去重后仍 2 条（服务器分包重发语义不得翻倍）
    ASSERT_EQ(2u, result.sources.size());
    EXPECT_EQ("127.0.0.1:4662", result.sources[0]);
    EXPECT_EQ("10.0.0.7:5001", result.sources[1]);
    EXPECT_EQ(0u, result.low_id_dropped);
}

TEST(Ed2kServerClientTest, ZeroIdChangeIsLoginRejection)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x21);
    FakeServer server(FakeServer::Mode::kRejectLogin, hash, {});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.sources_wait = std::chrono::milliseconds(800);

    const Ed2kServerQueryResult result = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, 1024, config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos, result.error.find("rejected login"))
        << result.error;
}

TEST(Ed2kServerClientTest, CloseWithoutIdChangeIsLoginFailure)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x22);
    FakeServer server(FakeServer::Mode::kCloseAfterLogin, hash, {});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.sources_wait = std::chrono::milliseconds(800);

    const Ed2kServerQueryResult result = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, 1024, config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos,
              result.error.find("connection closed by server"))
        << result.error;
}

TEST(Ed2kServerClientTest, WrongHashAnswerThenCloseIsNoAnswerError)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x23);
    FakeServer server(FakeServer::Mode::kWrongHashThenClose, hash,
                      {"127.0.0.1:4662"});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.sources_wait = std::chrono::milliseconds(800);

    const Ed2kServerQueryResult result = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, 1024, config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos,
              result.error.find("before answering sources"))
        << result.error;
}

TEST(Ed2kServerClientTest, ZeroCountAnswerYieldsOkWithoutSources)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x24);
    FakeServer server(FakeServer::Mode::kNoSources, hash, {});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.sources_wait = std::chrono::milliseconds(600);

    const Ed2kServerQueryResult result = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, 1024, config);
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_TRUE(result.sources.empty());
    EXPECT_EQ(0u, result.low_id_dropped);
}

TEST(Ed2kServerClientTest, CompressedAnswerRejectedWithoutZlib)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x25);
    FakeServer server(FakeServer::Mode::kCompressedAnswer, hash,
                      {"127.0.0.1:4662"});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.sources_wait = std::chrono::milliseconds(800);

    const Ed2kServerQueryResult result = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, 1024, config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos, result.error.find("compressed"))
        << result.error;
}

TEST(Ed2kServerClientTest, ObfuscatedAnswerRejected)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x26);
    FakeServer server(FakeServer::Mode::kObfuscatedAnswer, hash,
                      {"127.0.0.1:4662"});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(3000);
    config.sources_wait = std::chrono::milliseconds(800);

    const Ed2kServerQueryResult result = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, 1024, config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos, result.error.find("obfuscated"))
        << result.error;
}

TEST(Ed2kServerClientTest, SizeAndPortBoundsRejectedBeforeConnect)
{
    std::array<uint8_t, 16> hash{};
    const Ed2kServerQueryResult zero =
        ed2k_find_sources("127.0.0.1", 4661, hash, 0);
    EXPECT_FALSE(zero.ok);
    EXPECT_NE(std::string::npos, zero.error.find("size out of classic"))
        << zero.error;

    const Ed2kServerQueryResult huge =
        ed2k_find_sources("127.0.0.1", 4661, hash, 0x100000000ull);
    EXPECT_FALSE(huge.ok);
    EXPECT_NE(std::string::npos, huge.error.find("size out of classic"))
        << huge.error;

    const Ed2kServerQueryResult bad_port =
        ed2k_find_sources("127.0.0.1", 0, hash, 1024);
    EXPECT_FALSE(bad_port.ok);
    EXPECT_NE(std::string::npos, bad_port.error.find("bad server port"))
        << bad_port.error;
}

TEST(Ed2kServerClientTest, UnreachableServerReportsConnectFailure)
{
    std::array<uint8_t, 16> hash{};
    hash.fill(0x27);
    Ed2kServerClientConfig config;
    config.connect_timeout = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(500);

    const Ed2kServerQueryResult result =
        ed2k_find_sources("127.0.0.1", 1, hash, 1024, config);
    EXPECT_FALSE(result.ok);
    EXPECT_NE(std::string::npos, result.error.find("connect failed"))
        << result.error;
}

TEST(Ed2kServerClientTest, ServerListRoundtrip)
{
    EXPECT_TRUE(ed2k_server_list().empty());
    ed2k_set_server_list({"127.0.0.1:4661", "10.1.2.3:4661"});
    const auto list = ed2k_server_list();
    ASSERT_EQ(2u, list.size());
    EXPECT_EQ("127.0.0.1:4661", list[0]);
    EXPECT_EQ("10.1.2.3:4661", list[1]);
    ed2k_set_server_list({});
    EXPECT_TRUE(ed2k_server_list().empty());
}

/// 真 amuled 节点走查（环境变量门控；CI 无节点 → SKIP）：
///   FALCON_ED2K_LIVE_PEER="host port hash_hex size"
///   FALCON_ED2K_LIVE_OUT=<输出路径，可选>
///   FALCON_ED2K_LIVE_SRC=<源文件路径，可选取证字节比对>
/// 多分片文件（size > PARTSIZE）会走哈希集交换 + 分块校验面
TEST(Ed2kPeerClientTest, LiveAmuledPeerDownload)
{
    const char* spec = std::getenv("FALCON_ED2K_LIVE_PEER");
    if (spec == nullptr) {
        GTEST_SKIP() << "no live eD2K peer configured";
    }
    std::string host;
    int port = 0;
    std::string hash_hex;
    long long size = 0;
    {
        std::istringstream is(spec);
        if (!(is >> host >> port >> hash_hex >> size) ||
            hash_hex.size() != 32) {
            GTEST_SKIP() << "bad FALCON_ED2K_LIVE_PEER spec";
        }
    }
    std::array<uint8_t, 16> hash{};
    for (size_t i = 0; i < hash.size(); ++i) {
        hash[i] = static_cast<uint8_t>(
            std::stoul(hash_hex.substr(i * 2, 2), nullptr, 16));
    }

    Ed2kPeerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(10000);
    config.slot_wait_timeout = std::chrono::milliseconds(60000);

    const char* out_path = std::getenv("FALCON_ED2K_LIVE_OUT");
    const std::string out =
        out_path != nullptr ? out_path : "/tmp/falcon-ed2k-live.out";
    std::ofstream file(out, std::ios::binary | std::ios::trunc);

    int progress_events = 0;
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        host, static_cast<uint16_t>(port), hash,
        static_cast<uint64_t>(size),
        [&](uint64_t offset, const uint8_t* data, size_t len) {
            file.seekp(static_cast<std::streamoff>(offset));
            file.write(reinterpret_cast<const char*>(data),
                       static_cast<std::streamsize>(len));
            return file.good();
        },
        [&](uint64_t, uint64_t) { ++progress_events; }, nullptr, config);
    file.close();
    ASSERT_TRUE(result.ok) << result.error;
    EXPECT_GT(progress_events, 0);

    const char* src_path = std::getenv("FALCON_ED2K_LIVE_SRC");
    if (src_path != nullptr) {
        std::ifstream src(src_path, std::ios::binary);
        std::vector<char> want(static_cast<size_t>(size));
        src.read(want.data(), size);
        std::ifstream got(out, std::ios::binary);
        std::vector<char> have(static_cast<size_t>(size));
        got.read(have.data(), size);
        ASSERT_EQ(0, std::memcmp(want.data(), have.data(),
                                 static_cast<size_t>(size)))
            << "downloaded bytes diverge from shared source";
    }
}

/* ---- 插件级闭环：无源链接经服务器发现节点完成下载（ED2K-004）---- */

/// 进程级服务器表用后即清（表跨测试存活：残留会把其他用例的
/// 「无服务器」分支变成连死端口）
struct ServerListGuard {
    ~ServerListGuard() { ed2k_set_server_list({}); }
};

/// 轮询等任务终态（ED2KHandler::download 在自己的线程驱动）
bool wait_terminal(const DownloadTask& task,
                   std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto status = task.status();
        if (status == TaskStatus::Completed || status == TaskStatus::Failed) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

TEST(Ed2kServerDiscoveryChainTest, NoSourceLinkCompletesViaServerDiscovery)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());
    // 服务器应答里混一条低 id 条目：发现面必须丢它、只把高 id 真源
    // 交给下载面
    FakeServer server(FakeServer::Mode::kServe, hash,
                      {"127.0.0.1:" + std::to_string(peer.port())});
    ASSERT_TRUE(server.ready());

    ServerListGuard guard;
    ed2k_set_server_list({"127.0.0.1:" + std::to_string(server.port())});

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    auto task =
        std::make_shared<DownloadTask>(9100001u, link, DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-chain-" + std::to_string(::getpid()) + ".out";
    task->set_output_path(out);

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(30000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    std::ifstream file(out, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(payload.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()))
        << "output file size mismatch";
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()))
        << "downloaded bytes diverged";
    std::remove(out.c_str());
}

TEST(Ed2kTransferSessionTest, ExplicitPeerFileRunsThroughTaskManagerSession)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    std::remove((output + ".falcon.tmp").c_str());
    std::remove((output + ".falcon.ed2k").c_str());

    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" +
        std::to_string(peer.port()) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    std::remove(output.c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

TEST(Ed2kTransferSessionTest, TaskManagerSessionResumesVerifiedBlock)
{
    auto payload = pattern_payload(static_cast<size_t>(kTestPartSize) + 400000);
    std::vector<std::array<uint8_t, 16>> blocks;
    blocks.push_back(md4(std::vector<uint8_t>(
        payload.begin(),
        payload.begin() + static_cast<std::ptrdiff_t>(kTestPartSize))));
    blocks.push_back(md4(std::vector<uint8_t>(
        payload.begin() + static_cast<std::ptrdiff_t>(kTestPartSize),
        payload.end())));
    const auto hash = hash_of_hashes(blocks);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload, blocks);
    ASSERT_TRUE(peer.ready());

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-resume-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    const std::string partial = output + ".falcon.tmp";
    const std::string sidecar = output + ".falcon.ed2k";
    std::remove(output.c_str());
    std::remove(partial.c_str());
    std::remove(sidecar.c_str());
    {
        std::ofstream file(partial, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(file);
        file.write(reinterpret_cast<const char*>(payload.data()),
                   static_cast<std::streamsize>(kTestPartSize));
        ASSERT_TRUE(file.good());
    }
    {
        std::ofstream state(sidecar, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(state);
        state << "falcon-ed2k-resume v1\nhash " << to_hex(hash)
              << "\nsize " << payload.size() << "\npart "
              << kTestPartSize << "\nverified 0\n";
        ASSERT_TRUE(state.good());
    }

    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" +
        std::to_string(peer.port()) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    ASSERT_FALSE(peer.ranges_served().empty());
    for (const auto& [start, end] : peer.ranges_served()) {
        (void)end;
        EXPECT_GE(start, kTestPartSize) << "verified block was requested again";
    }
    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    EXPECT_FALSE(std::filesystem::exists(sidecar));
    std::remove(output.c_str());
    std::remove(partial.c_str());
}

TEST(Ed2kTransferSessionTest, CancellationDoesNotPublishPartialOutput)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kStallQueue, hash, payload);
    ASSERT_TRUE(peer.ready());

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-cancel-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" +
        std::to_string(peer.port()) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    const auto connect_deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(10);
    while (peer.connections_served() == 0 &&
           std::chrono::steady_clock::now() < connect_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_GT(peer.connections_served(), 0u);
    ASSERT_TRUE(engine.cancel_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(TaskStatus::Cancelled, task->status());
    EXPECT_FALSE(std::filesystem::exists(output));
    std::remove((output + ".falcon.tmp").c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

TEST(Ed2kTransferSessionTest, PauseClosesSessionAndResumeContinuesToVerifiedOutput)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kStallQueue, hash, payload);
    ASSERT_TRUE(peer.ready());

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-pause-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" +
        std::to_string(peer.port()) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    const auto connect_deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(10);
    while (peer.connections_served() == 0 &&
           std::chrono::steady_clock::now() < connect_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_GT(peer.connections_served(), 0u);
    ASSERT_TRUE(engine.pause_task(task->id()));
    const auto pause_deadline = std::chrono::steady_clock::now() +
                                std::chrono::seconds(10);
    while (task->status() != TaskStatus::Paused &&
           std::chrono::steady_clock::now() < pause_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_EQ(TaskStatus::Paused, task->status()) << task->error_message();
    EXPECT_FALSE(std::filesystem::exists(output));

    peer.release_queue();
    ASSERT_TRUE(engine.resume_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    std::remove(output.c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

TEST(Ed2kTransferSessionTest, NoSourceLinkDiscoversPeerThroughServer)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());
    FakeServer server(FakeServer::Mode::kServe, hash,
                      {"127.0.0.1:" + std::to_string(peer.port())});
    ASSERT_TRUE(server.ready());

    ServerListGuard guard;
    ed2k_set_server_list(
        {"127.0.0.1:" + std::to_string(server.port())});
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-discovery-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());

    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    EXPECT_GT(server.connections_served(), 0u);
    ASSERT_FALSE(peer.ranges_served().empty());

    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    std::remove(output.c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

/* ==================== Kad 查源客户端（ED2K-005） ==================== */

/// Kad 线编码器：Kad 标签形制（u8 类型 + u16 名长 + 名 + 值）与
/// 128 位 id 的 SetValueBE 块序（块 0 = 末 4 字节大端序）与服务器标签
/// 编号（UINT8=0x09/UINT64=0x0B）均不同，独立编码
class KadEnc {
public:
    void u8(uint8_t v) { b_.push_back(v); }
    void u16(uint16_t v) {
        b_.push_back(static_cast<uint8_t>(v & 0xFF));
        b_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            b_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
        }
    }
    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            b_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
        }
    }
    void bytes(const void* data, size_t len) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        b_.insert(b_.end(), p, p + len);
    }
    /// MD4 → Kad 128 位 id（aMule CUInt128::SetValueBE：块 c =
    /// 大端序(hash[12-4c..])，WriteUInt128 再按块小端落线）
    void kad_u128(const std::array<uint8_t, 16>& hash) {
        for (int c = 0; c < 4; ++c) {
            const int off = 12 - 4 * c;
            const uint32_t word =
                (static_cast<uint32_t>(hash[off]) << 24) |
                (static_cast<uint32_t>(hash[off + 1]) << 16) |
                (static_cast<uint32_t>(hash[off + 2]) << 8) |
                static_cast<uint32_t>(hash[off + 3]);
            u32(word);
        }
    }
    /// Kad 标签：u8 类型 + u16 名长(1) + 名 id + 值
    void kad_tag_u8(uint8_t name, uint8_t v) {
        u8(0x09);
        u16(1);
        u8(name);
        u8(v);
    }
    void kad_tag_u16(uint8_t name, uint16_t v) {
        u8(0x08);
        u16(1);
        u8(name);
        u16(v);
    }
    void kad_tag_u32(uint8_t name, uint32_t v) {
        u8(0x03);
        u16(1);
        u8(name);
        u32(v);
    }
    void kad_tag_u64(uint8_t name, uint64_t v) {
        u8(0x0B);
        u16(1);
        u8(name);
        u64(v);
    }
    void kad_tag_str(uint8_t name, const std::string& v) {
        u8(0x02);
        u16(1);
        u8(name);
        u16(static_cast<uint16_t>(v.size()));
        bytes(v.data(), v.size());
    }
    const std::vector<uint8_t>& data() const { return b_; }

private:
    std::vector<uint8_t> b_;
};


/// 假 Kad 节点（ED2K-005）：单 socket UDP 环回替身——收引导（回
/// BootstrapRes：本替身 id/端口/版本 8 + 1 联系人）、收问候（回
/// HelloRes）→ 收源搜索（捕获线载荷；按模式回 SearchRes）。捕获面
/// 互斥量保护（同 FakeServer 惯例：客户端返回可能早于替身线程收尾）
uint32_t dotted_to_u32(const std::string& ip) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    std::sscanf(ip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d);
    return a | (b << 8) | (c << 16) | (d << 24);
}

class FakeKadNode {
public:
    enum class Mode {
        kServe,          ///< 正常应答（单条 type 1 直连源）
        kNoSources,      ///< SearchRes count=0（应答但无源）
        kFirewalledSource, ///< 源 type 3（buddy 中转，被测端须丢弃计数）
        kWrongTarget,    ///< 以别的目标哈希应答（被测端须过滤）
        kTagVariants,    ///< 混合标签类型（string/u64/u8 端口）应答
        kDead,           ///< 一概不应答（引导超时报错）
    };

    FakeKadNode(Mode mode, const std::array<uint8_t, 16>& file_hash,
                const std::string& source_ip, uint16_t source_tcp_port,
                uint16_t source_udp_port = 4672)
        : mode_(mode),
          file_hash_(file_hash),
          source_ip_(source_ip),
          source_tcp_port_(source_tcp_port),
          source_udp_port_(source_udp_port) {
        self_id_ = {0xA1, 0x62, 0x03, 0xF4, 0xE5, 0xD6, 0xC7, 0xB8,
                    0x09, 0x1A, 0x2B, 0x3C, 0x4D, 0x5E, 0x6F, 0x70};
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ready_ = ::bind(fd_, reinterpret_cast<sockaddr*>(&addr),
                        sizeof(addr)) == 0;
        if (ready_) {
            socklen_t len = sizeof(addr);
            ::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len);
            port_ = ntohs(addr.sin_port);
            thread_ = std::thread([this] { serve(); });
        }
    }
    ~FakeKadNode() {
        stop_ = true;
        ::close(fd_);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    bool ready() const { return ready_; }
    uint16_t port() const { return port_; }
    const std::array<uint8_t, 16>& self_id() const { return self_id_; }

    /// 问候帧载荷（捕获面互斥量可变：客户端返回可能早于替身线程收尾）
    std::vector<uint8_t> hello_payload() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return hello_payload_;
    }
    std::vector<uint8_t> search_payload() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return search_payload_;
    }

private:
    static void frame(std::vector<uint8_t>& out, uint8_t opcode,
                      const std::vector<uint8_t>& payload) {
        out.push_back(0xE4);
        out.push_back(opcode);
        out.insert(out.end(), payload.begin(), payload.end());
    }

    /// 应答节点自身的联系人条目（引导响应表内容）
    void append_contact(KadEnc& e) const {
        e.bytes(self_id_.data(), self_id_.size());
        e.u32(0x0100007Fu);  // 127.0.0.1（u32 点序）
        e.u16(port_);
        e.u16(port_);
        e.u8(0x08);
    }

    void serve() {
        uint8_t buf[2048];
        while (!stop_) {
            pollfd pfd{};
            pfd.fd = fd_;
            pfd.events = POLLIN;
            const int rc = ::poll(&pfd, 1, 100);
            if (rc <= 0 || !(pfd.revents & POLLIN)) {
                continue;
            }
            sockaddr_in from{};
            socklen_t flen = sizeof(from);
            const ssize_t n = ::recvfrom(fd_, buf, sizeof(buf), 0,
                                         reinterpret_cast<sockaddr*>(&from),
                                         &flen);
            if (n < 2 || buf[0] != 0xE4) {
                continue;
            }
            client_ = from;
            client_len_ = flen;
            const uint8_t opcode = buf[1];
            const uint8_t* payload = buf + 2;
            const size_t plen = static_cast<size_t>(n) - 2;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (opcode == 0x11) {  // HELLO_REQ
                    hello_payload_.assign(payload, payload + plen);
                } else if (opcode == 0x34) {  // SEARCH_SOURCE_REQ
                    search_payload_.assign(payload, payload + plen);
                }
            }
            switch (opcode) {
                case 0x01:  // BOOTSTRAP_REQ → RES
                    if (mode_ == Mode::kDead) {
                        break;
                    }
                    reply_bootstrap();
                    break;
                case 0x11:  // HELLO_REQ → RES
                    if (mode_ == Mode::kDead) {
                        break;
                    }
                    reply_hello();
                    break;
                case 0x34:  // SEARCH_SOURCE_REQ → RES
                    reply_search();
                    break;
                default:
                    break;
            }
        }
    }

    void send_frame(const std::vector<uint8_t>& f) {
        ::sendto(fd_, f.data(), f.size(), 0,
                 reinterpret_cast<const sockaddr*>(&client_), client_len_);
    }

    void reply_bootstrap() {
        KadEnc e;
        e.bytes(self_id_.data(), self_id_.size());
        e.u16(port_);   // 本替身 TCP 端口（占位）
        e.u8(0x08);     // 应答节点 kad 版本
        e.u16(1);       // 联系人个数
        append_contact(e);
        std::vector<uint8_t> f;
        frame(f, 0x09, e.data());
        send_frame(f);
    }

    void reply_hello() {
        KadEnc e;
        e.bytes(self_id_.data(), self_id_.size());
        e.u16(port_);
        e.u8(0x08);
        e.u8(0);  // 无标签
        std::vector<uint8_t> f;
        frame(f, 0x19, e.data());
        send_frame(f);
    }

    void reply_search() {
        if (mode_ == Mode::kDead) {
            return;
        }
        KadEnc e;
        e.bytes(self_id_.data(), self_id_.size());  // 应答节点 KadID
        if (mode_ == Mode::kWrongTarget) {
            std::array<uint8_t, 16> other = file_hash_;
            other[0] = static_cast<uint8_t>(other[0] ^ 0xFF);
            e.kad_u128(other);
        } else {
            e.kad_u128(file_hash_);
        }
        if (mode_ == Mode::kNoSources) {
            e.u16(0);
        } else {
            e.u16(1);
            // 源 id（发布端 client hash；被测端按 IP/端口直连不读内容）
            e.bytes(self_id_.data(), self_id_.size());
            const uint32_t source_ip_wire = dotted_to_u32(source_ip_);
            if (mode_ == Mode::kFirewalledSource) {
                e.u8(5);  // SOURCETYPE/SOURCEIP/SOURCEPORT/SERVERIP/
                          // SERVERPORT
                e.kad_tag_u8(0xFF, 3);  // type 3 = buddy 中转
                e.kad_tag_u32(0xFE, source_ip_wire);
                e.kad_tag_u16(0xFD, source_tcp_port_);
                e.kad_tag_u32(0xFB, source_ip_wire);
                e.kad_tag_u16(0xFA, 9999);
            } else if (mode_ == Mode::kTagVariants) {
                e.u8(5);
                e.kad_tag_str(0x01, "payload.bin");  // FILENAME 噪声标签
                e.kad_tag_u64(0x02, 300000);         // FILESIZE u64 变体
                e.kad_tag_u8(0xFF, 1);               // SOURCETYPE
                e.kad_tag_u32(0xFE, source_ip_wire); // SOURCEIP
                e.kad_tag_u8(0xFD, 200);             // SOURCEPORT u8 变体
            } else {
                e.u8(4);
                e.kad_tag_u8(0xFF, 1);
                e.kad_tag_u32(0xFE, source_ip_wire);
                e.kad_tag_u16(0xFD, source_tcp_port_);
                e.kad_tag_u16(0xFC, source_udp_port_);
            }
        }
        std::vector<uint8_t> f;
        frame(f, 0x3B, e.data());
        send_frame(f);
    }

    Mode mode_;
    std::array<uint8_t, 16> file_hash_;
    std::array<uint8_t, 16> self_id_{};
    std::string source_ip_;
    uint16_t source_tcp_port_;
    uint16_t source_udp_port_;
    int fd_ = -1;
    uint16_t port_ = 0;
    bool ready_ = false;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    mutable std::mutex mutex_;
    std::vector<uint8_t> hello_payload_;
    std::vector<uint8_t> search_payload_;
    sockaddr_in client_{};
    socklen_t client_len_ = 0;
};


TEST(Ed2kTransferSessionTest, NoSourceLinkDiscoversPeerThroughKad)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());
    FakeKadNode node(FakeKadNode::Mode::kServe, hash, "127.0.0.1",
                     peer.port());
    ASSERT_TRUE(node.ready());
    struct LocalKadGuard {
        ~LocalKadGuard() { ed2k_set_kad_node_list({}); }
    } guard;
    ed2k_set_kad_node_list({"127.0.0.1:" + std::to_string(node.port())});

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-kad-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    ASSERT_FALSE(peer.ranges_served().empty());

    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    std::remove(output.c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

TEST(Ed2kTransferSessionTest, NoDiscoveryNodesFailsWithoutPublishingOutput)
{
    struct DiscoveryListsGuard {
        ~DiscoveryListsGuard() {
            ed2k_set_server_list({});
            ed2k_set_kad_node_list({});
        }
    } guard;
    ed2k_set_server_list({});
    ed2k_set_kad_node_list({});

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-no-discovery-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    const std::string link =
        "ed2k://|file|missing.bin|300000|0123456789abcdef0123456789abcdef|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("neither an eD2K server nor a Kad node"));
    EXPECT_FALSE(std::filesystem::exists(output));
    std::remove((output + ".falcon.tmp").c_str());
}

TEST(Ed2kServerDiscoveryChainTest, NoSourceLinkWithoutServerFails)
{
    ServerListGuard guard;
    ed2k_set_server_list({});

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|gone.bin|1024|0123456789abcdef0123456789abcdef|/";
    auto task =
        std::make_shared<DownloadTask>(9100002u, link, DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-chain-fail-" + std::to_string(::getpid()) + ".out";
    task->set_output_path(out);

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(10000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("No source addresses available"))
        << task->error_message();
    std::remove(out.c_str());
}

/// 真节点会合走查（环境变量门控）：假服务器以真 amuled 节点地址应答
/// FoundSources，被测端从登录/查源一路走到真节点整档下载（真 eD2K 服务器
/// 公网存活面不稳，混合走查：应答面假、数据面真；假服务器由本测试自起
/// 环回实例，规格只描述节点侧）：
///   FALCON_ED2K_LIVE_SERVER="<hash_hex> <size> <peer_host> <peer_port>"
///   FALCON_ED2K_LIVE_OUT=<输出路径，可选>
///   FALCON_ED2K_LIVE_SRC=<源文件路径，可选取证字节比对>
TEST(Ed2kServerClientTest, LiveServerDiscoveryThenRealPeerDownload)
{
    const char* spec = std::getenv("FALCON_ED2K_LIVE_SERVER");
    if (spec == nullptr) {
        GTEST_SKIP() << "no live eD2K server configured";
    }
    std::string hash_hex;
    long long size = 0;
    std::string peer_host;
    int peer_port = 0;
    {
        std::istringstream is(spec);
        if (!(is >> hash_hex >> size >> peer_host >> peer_port) ||
            hash_hex.size() != 32) {
            GTEST_SKIP() << "bad FALCON_ED2K_LIVE_SERVER spec";
        }
    }
    std::array<uint8_t, 16> hash{};
    for (size_t i = 0; i < hash.size(); ++i) {
        hash[i] = static_cast<uint8_t>(
            std::stoul(hash_hex.substr(i * 2, 2), nullptr, 16));
    }

    FakeServer server(FakeServer::Mode::kServe, hash,
                      {peer_host + ":" + std::to_string(peer_port)});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(10000);
    config.sources_wait = std::chrono::milliseconds(5000);
    const Ed2kServerQueryResult found = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, static_cast<uint64_t>(size),
        config);
    ASSERT_TRUE(found.ok) << found.error;
    ASSERT_EQ(1u, found.sources.size());
    EXPECT_EQ(peer_host + ":" + std::to_string(peer_port), found.sources[0]);
    // kServe 应答附带的低 id 条目被丢弃计数（环回真源高 id 保留）
    EXPECT_EQ(1u, found.low_id_dropped);

    Ed2kPeerClientConfig peer_config;
    peer_config.io_timeout = std::chrono::milliseconds(10000);
    peer_config.slot_wait_timeout = std::chrono::milliseconds(60000);

    const char* out_path = std::getenv("FALCON_ED2K_LIVE_OUT");
    const std::string out =
        out_path != nullptr ? out_path : "/tmp/falcon-ed2k-live-srv.out";
    std::ofstream file(out, std::ios::binary | std::ios::trunc);
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        peer_host, static_cast<uint16_t>(peer_port), hash,
        static_cast<uint64_t>(size),
        [&](uint64_t offset, const uint8_t* data, size_t len) {
            file.seekp(static_cast<std::streamoff>(offset));
            file.write(reinterpret_cast<const char*>(data),
                       static_cast<std::streamsize>(len));
            return file.good();
        }, {}, nullptr, peer_config);
    file.close();
    ASSERT_TRUE(result.ok) << result.error;

    const char* src_path = std::getenv("FALCON_ED2K_LIVE_SRC");
    if (src_path != nullptr) {
        std::ifstream src(src_path, std::ios::binary);
        std::vector<char> want(static_cast<size_t>(size));
        src.read(want.data(), size);
        std::ifstream got(out, std::ios::binary);
        std::vector<char> have(static_cast<size_t>(size));
        got.read(have.data(), size);
        ASSERT_EQ(0, std::memcmp(want.data(), have.data(),
                                 static_cast<size_t>(size)))
            << "downloaded bytes diverge from shared source";
    }
}

/// 进程级 Kad 节点表清退（同 ServerListGuard 惯例）
struct KadListGuard {
    ~KadListGuard() { ed2k_set_kad_node_list({}); }
};

TEST(Ed2kKadClientTest, BootstrapHelloSearchWireShapesAndSourceAnswer)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kServe, hash, "127.0.0.1", 4662,
                     4672);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(1000);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    ASSERT_EQ(1u, found.sources.size());
    EXPECT_EQ("127.0.0.1:4662", found.sources[0]);
    EXPECT_EQ(1u, found.bootstrap_contacts);
    EXPECT_EQ(8u, found.responder_version);
    EXPECT_EQ(1u, found.raw_hits);
    EXPECT_EQ(0u, found.unusable_dropped);
    ASSERT_EQ(1u, found.source_details.size());
    EXPECT_EQ(1, found.source_details[0].type);
    EXPECT_EQ(4672, found.source_details[0].udp_port);

    // 问候线形制：u128 本端 id + u16 TCP 端口 + u8 版本(2，明文路径) +
    // u8 标签数(0)
    const std::vector<uint8_t> hello = node.hello_payload();
    ASSERT_EQ(20u, hello.size());
    EXPECT_EQ(4662, le_u16(hello, 16));
    EXPECT_EQ(0x02, hello[18]);
    EXPECT_EQ(0x00, hello[19]);

    // 查源线形制：u128 目标（SetValueBE 块序）+ u16 起始位 + u64 大小
    const std::vector<uint8_t> search = node.search_payload();
    ASSERT_EQ(26u, search.size());
    for (int c = 0; c < 4; ++c) {
        const int off = 12 - 4 * c;
        const uint32_t word =
            (static_cast<uint32_t>(hash[off]) << 24) |
            (static_cast<uint32_t>(hash[off + 1]) << 16) |
            (static_cast<uint32_t>(hash[off + 2]) << 8) |
            static_cast<uint32_t>(hash[off + 3]);
        EXPECT_EQ(word, le_u32(search, static_cast<size_t>(c) * 4))
            << "target word " << c;
    }
    EXPECT_EQ(0, le_u16(search, 16));
    uint64_t size_on_wire = 0;
    for (int i = 7; i >= 0; --i) {
        size_on_wire =
            (size_on_wire << 8) | search[static_cast<size_t>(18) + i];
    }
    EXPECT_EQ(payload.size(), size_on_wire);
}

TEST(Ed2kKadClientTest, FirewalledSourceDropped)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kFirewalledSource, hash, "127.0.0.1",
                     4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(800);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    EXPECT_TRUE(found.sources.empty());
    EXPECT_EQ(1u, found.raw_hits);
    EXPECT_EQ(1u, found.unusable_dropped);
}

TEST(Ed2kKadClientTest, WrongTargetEntryFiltered)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kWrongTarget, hash, "127.0.0.1",
                     4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(800);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    EXPECT_TRUE(found.sources.empty());
    EXPECT_EQ(0u, found.raw_hits) << "foreign-target entry must not count";
}

TEST(Ed2kKadClientTest, ZeroCountAnswerYieldsOkWithoutSources)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kNoSources, hash, "127.0.0.1", 4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(800);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    EXPECT_TRUE(found.sources.empty());
    EXPECT_EQ(0u, found.raw_hits);
}

TEST(Ed2kKadClientTest, SilentNodeReportsBootstrapFailure)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kDead, hash, "127.0.0.1", 4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(1500);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_FALSE(found.ok);
    EXPECT_NE(std::string::npos,
              found.error.find("did not answer bootstrap"))
        << found.error;
}

TEST(Ed2kKadClientTest, TagTypeVariantsParsed)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kTagVariants, hash, "127.0.0.1",
                     4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(800);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    ASSERT_EQ(1u, found.sources.size());
    // SOURCEPORT 以 u8 变体应答（varint 自动缩型），字符串/大整型噪声
    // 标签同表共存
    EXPECT_EQ("127.0.0.1:200", found.sources[0]);
    EXPECT_EQ(1, found.source_details[0].type);
}

TEST(Ed2kKadClientTest, KadListRoundtrip)
{
    ed2k_set_kad_node_list({"127.0.0.1:4672", "10.1.2.3:14672"});
    const auto nodes = ed2k_kad_node_list();
    ASSERT_EQ(2u, nodes.size());
    EXPECT_EQ("127.0.0.1:4672", nodes[0]);
    EXPECT_EQ("10.1.2.3:14672", nodes[1]);
    ed2k_set_kad_node_list({});
    EXPECT_TRUE(ed2k_kad_node_list().empty());
}

TEST(Ed2kKadDiscoveryChainTest, KadSourceLinkCompletesViaKadDiscovery)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());
    // Kad 应答里放一个 buddy 中转型源（须丢弃）+ 真源由 kServe 模式给
    // 出——这里复用 kServe 的单真源应答；发现面只把直连源交下载面
    FakeKadNode node(FakeKadNode::Mode::kServe, hash, "127.0.0.1",
                     peer.port());
    ASSERT_TRUE(node.ready());

    KadListGuard kad_guard;
    ed2k_set_kad_node_list({"127.0.0.1:" + std::to_string(node.port())});

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    auto task =
        std::make_shared<DownloadTask>(9101001u, link, DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-kad-chain-" + std::to_string(::getpid()) + ".out";
    task->set_output_path(out);

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(30000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    std::ifstream file(out, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(payload.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()))
        << "output file size mismatch";
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()))
        << "downloaded bytes diverged";
    std::remove(out.c_str());
}

TEST(Ed2kKadDiscoveryChainTest, KadNodeOnlyUnreachableFails)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kDead, hash, "127.0.0.1", 4662);
    ASSERT_TRUE(node.ready());

    KadListGuard kad_guard;
    ed2k_set_kad_node_list({"127.0.0.1:" + std::to_string(node.port())});

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|gone.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    auto task =
        std::make_shared<DownloadTask>(9101002u, link, DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-kad-chain-fail-" + std::to_string(::getpid()) +
        ".out";
    task->set_output_path(out);

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(10000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("found no sources"))
        << task->error_message();
    EXPECT_NE(std::string::npos,
              task->error_message().find("did not answer bootstrap"))
        << task->error_message();
    std::remove(out.c_str());
}

/// 真节点 Kad 走查（环境变量门控）：向真 amuled 节点 Kad UDP 端口引导
/// + 问候 + 按哈希查源（真 KAD 线两侧），发现的源接真节点整档下载：
///   FALCON_ED2K_LIVE_KAD="<hash_hex> <size> <kad_host> <kad_port>"
///   FALCON_ED2K_LIVE_OUT=<输出路径，可选>
///   FALCON_ED2K_LIVE_SRC=<源文件路径，可选取证字节比对>
TEST(Ed2kKadClientTest, LiveKadDiscoveryThenRealPeerDownload)
{
    const char* spec = std::getenv("FALCON_ED2K_LIVE_KAD");
    if (spec == nullptr) {
        GTEST_SKIP() << "no live Kad node configured";
    }
    std::string hash_hex;
    long long size = 0;
    std::string kad_host;
    int kad_port = 0;
    {
        std::istringstream is(spec);
        if (!(is >> hash_hex >> size >> kad_host >> kad_port) ||
            hash_hex.size() != 32) {
            GTEST_SKIP() << "bad FALCON_ED2K_LIVE_KAD spec";
        }
    }
    std::array<uint8_t, 16> hash{};
    for (size_t i = 0; i < hash.size(); ++i) {
        hash[i] = static_cast<uint8_t>(
            std::stoul(hash_hex.substr(i * 2, 2), nullptr, 16));
    }

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(4000);
    config.sources_wait = std::chrono::milliseconds(5000);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        kad_host, static_cast<uint16_t>(kad_port), hash,
        static_cast<uint64_t>(size), config);
    ASSERT_TRUE(found.ok) << found.error;
    std::printf("kad discovery: %zu direct sources, raw hits %u, dropped "
                "%u, bootstrap contacts %u, kad version %u\n",
                found.sources.size(), found.raw_hits,
                found.unusable_dropped, found.bootstrap_contacts,
                found.responder_version);
    for (const auto& source : found.sources) {
        std::printf("  source: %s\n", source.c_str());
    }
    ASSERT_FALSE(found.sources.empty()) << "kad node returned no sources";

    const size_t colon = found.sources[0].rfind(':');
    ASSERT_NE(std::string::npos, colon);
    const std::string peer_host = found.sources[0].substr(0, colon);
    const int peer_port = std::stoi(found.sources[0].substr(colon + 1));

    Ed2kPeerClientConfig peer_config;
    peer_config.io_timeout = std::chrono::milliseconds(10000);
    peer_config.slot_wait_timeout = std::chrono::milliseconds(60000);

    const char* out_path = std::getenv("FALCON_ED2K_LIVE_OUT");
    const std::string out =
        out_path != nullptr ? out_path : "/tmp/falcon-ed2k-live-kad.out";
    std::ofstream file(out, std::ios::binary | std::ios::trunc);
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        peer_host, static_cast<uint16_t>(peer_port), hash,
        static_cast<uint64_t>(size),
        [&](uint64_t offset, const uint8_t* data, size_t len) {
            file.seekp(static_cast<std::streamoff>(offset));
            file.write(reinterpret_cast<const char*>(data),
                       static_cast<std::streamsize>(len));
            return file.good();
        }, {}, nullptr, peer_config);
    file.close();
    ASSERT_TRUE(result.ok) << result.error;

    const char* src_path = std::getenv("FALCON_ED2K_LIVE_SRC");
    if (src_path != nullptr) {
        std::ifstream src(src_path, std::ios::binary);
        std::vector<char> want(static_cast<size_t>(size));
        src.read(want.data(), size);
        std::ifstream got(out, std::ios::binary);
        std::vector<char> have(static_cast<size_t>(size));
        got.read(have.data(), size);
        ASSERT_EQ(0, std::memcmp(want.data(), have.data(),
                                 static_cast<size_t>(size)))
            << "downloaded bytes diverge from shared source";
    }
}

//==============================================================================
// ED2K-006：链接网页源（|s=http(s)://…|）委托下载 + 内容校验
//==============================================================================

/// 网页源替身处理器：被注册表路由后把载荷写落到影子任务输出路径并置
/// Completed（真 HTTP 处理器的最小行为面：download 同步、终态自驱动）
class FakeWebHandler final : public falcon::IProtocolHandler,
                             public falcon::ITransferSessionProvider {
public:
    explicit FakeWebHandler(std::vector<uint8_t> content,
                            bool serve_ok = true)
        : content_(std::move(content)), serve_ok_(serve_ok) {}

    std::string protocol_name() const override { return "http"; }

    std::vector<std::string> supported_schemes() const override {
        return {"http"};
    }

    bool can_handle(const std::string& url) const override {
        return url.rfind("http://", 0) == 0;
    }

    falcon::FileInfo get_file_info(const std::string& url,
                                   const DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "web.bin";
        info.total_size = content_.size();
        info.supports_resume = true;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task,
                  falcon::IEventListener*) override {
        ++calls;
        last_url = task->url();
        if (!serve_ok_) {
            task->set_status(TaskStatus::Failed);
            task->set_error("web source unreachable");
            return;
        }
        std::ofstream file(task->output_path(),
                           std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(content_.data()),
                   static_cast<std::streamsize>(content_.size()));
        file.close();
        if (!file) {
            task->set_status(TaskStatus::Failed);
            task->set_error("fake web write failed");
            return;
        }
        task->set_status(TaskStatus::Completed);
    }

    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& parameters) override {
        class Session final : public falcon::TransferSession {
        public:
            Session(falcon::TransferSessionParameters parameters,
                    FakeWebHandler& owner)
                : parameters_(std::move(parameters)), owner_(owner) {}

            const falcon::TransferSessionParameters& parameters() const noexcept override {
                return parameters_;
            }

            void run(falcon::TransferEventEmitter& events,
                     falcon::TransferWriteBarrier& writes,
                     const std::function<bool()>& cancelled) override {
                if (cancelled()) return;
                ++owner_.calls;
                owner_.last_url = parameters_.url;
                if (!owner_.serve_ok_) {
                    events.emit(falcon::TransferEventKind::Failed, 0, 0, 0,
                                "web source unreachable");
                    return;
                }
                std::ofstream file(parameters_.output_path,
                                   std::ios::binary | std::ios::trunc);
                const bool written = writes.write([&] {
                    file.write(reinterpret_cast<const char*>(owner_.content_.data()),
                               static_cast<std::streamsize>(owner_.content_.size()));
                    file.close();
                });
                if (!written || !file) {
                    events.emit(falcon::TransferEventKind::Failed, 0, 0, 0,
                                "fake web write failed");
                    return;
                }
                events.emit(falcon::TransferEventKind::Progress,
                            owner_.content_.size(), owner_.content_.size());
                events.emit(falcon::TransferEventKind::Completed,
                            owner_.content_.size(), owner_.content_.size());
            }

        private:
            falcon::TransferSessionParameters parameters_;
            FakeWebHandler& owner_;
        };
        return std::make_unique<Session>(parameters, *this);
    }

    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr) override {}

    bool supports_resume() const override { return true; }
    int priority() const override { return 10; }

    std::atomic<int> calls{0};
    std::string last_url;

private:
    std::vector<uint8_t> content_;
    bool serve_ok_;
};

/// 网页源链路公共件：链接带 |s=http://…| 字段 + 注册表挂替身处理器
struct WebSourceRig {
    falcon::ProtocolRegistry registry;
    ED2KHandler handler;
    FakeWebHandler* web = nullptr;

    WebSourceRig(std::vector<uint8_t> content, bool serve_ok = true) {
        auto owned = std::make_unique<FakeWebHandler>(std::move(content),
                                                      serve_ok);
        web = owned.get();
        registry.register_handler(std::move(owned));
        handler.set_protocol_registry(&registry);
    }

    static std::string link_for(const std::vector<uint8_t>& payload,
                                const std::string& extra_fields) {
        return "ed2k://|file|payload.bin|" + std::to_string(payload.size()) +
               "|" + to_hex(md4(payload)) + "|" + extra_fields + "|/";
    }
};

TEST(Ed2kWebSourceChainTest, WebSourceOnlyCompletesViaDelegation)
{
    const auto payload = pattern_payload(4096);
    WebSourceRig rig(payload);
    auto task = std::make_shared<DownloadTask>(
        9103001u,
        WebSourceRig::link_for(payload, "s=http://web.invalid/payload.bin"),
        DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-web-" + std::to_string(::getpid()) + ".out";
    task->set_output_path(out);

    rig.handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(15000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    EXPECT_EQ(1, rig.web->calls.load());
    EXPECT_EQ("http://web.invalid/payload.bin", rig.web->last_url);

    std::ifstream file(out, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(payload.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()))
        << "output file size mismatch";
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()))
        << "web source bytes diverged from link payload";
    std::remove(out.c_str());
}

TEST(Ed2kWebSourceChainTest, WebSourceByteCorruptionRejected)
{
    auto corrupt = pattern_payload(4096);
    const auto hash = md4(corrupt);
    corrupt[0] ^= 0xFF;  // 同大小、内容坏一个字节 → MD4 校验拦下

    WebSourceRig rig(corrupt);
    auto task = std::make_shared<DownloadTask>(
        9103002u,
        "ed2k://|file|payload.bin|4096|" + to_hex(hash) +
            "|s=http://web.invalid/payload.bin|/",
        DownloadOptions{});
    task->set_output_path("/tmp/falcon-ed2k-web-corrupt.out");

    rig.handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(15000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("MD4 mismatch"))
        << task->error_message();
    std::remove("/tmp/falcon-ed2k-web-corrupt.out");
}

TEST(Ed2kWebSourceChainTest, WebSourceSizeMismatchRejected)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    auto short_payload = payload;
    short_payload.resize(2048);  // 缺半截 → 字节数校验拦下

    WebSourceRig rig(short_payload);
    auto task = std::make_shared<DownloadTask>(
        9103003u,
        "ed2k://|file|payload.bin|4096|" + to_hex(hash) +
            "|s=http://web.invalid/payload.bin|/",
        DownloadOptions{});
    task->set_output_path("/tmp/falcon-ed2k-web-short.out");

    rig.handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(15000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("size mismatch"))
        << task->error_message();
    std::remove("/tmp/falcon-ed2k-web-short.out");
}

TEST(Ed2kWebSourceChainTest, WebSourceFallsBackAfterPeerFailure)
{
    const auto payload = pattern_payload(4096);
    WebSourceRig rig(payload);
    // sources,127.0.0.1:1：端口 1 恒拒连 → peer 源全败 → 网页源兜底完成
    auto task = std::make_shared<DownloadTask>(
        9103004u,
        WebSourceRig::link_for(payload,
                               "sources,127.0.0.1:1|s=http://web.invalid/"
                               "payload.bin"),
        DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-web-fallback-" + std::to_string(::getpid()) + ".out";
    task->set_output_path(out);

    rig.handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(20000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    EXPECT_EQ(1, rig.web->calls.load());
    std::remove(out.c_str());
}

TEST(Ed2kWebSourceChainTest, PeerSourceCompletesWithoutTouchingWebSource)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());

    WebSourceRig rig(payload);
    // peer 源可用：任务由 eD2K peer 传输完成，网页源一次都不被请求
    //（peer 地址只走 eD2K 传输，委托面不越界）
    auto task = std::make_shared<DownloadTask>(
        9103005u,
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
            to_hex(hash) + "|sources,127.0.0.1:" +
            std::to_string(peer.port()) + "|s=http://web.invalid/"
            "payload.bin|/",
        DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-peer-first-" + std::to_string(::getpid()) + ".out";
    task->set_output_path(out);

    rig.handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(20000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    EXPECT_EQ(0, rig.web->calls.load())
        << "web source must not be requested when peer source completes";
    std::remove(out.c_str());
}

TEST(Ed2kWebSourceChainTest, WebSourceWithoutRegistryFails)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    ED2KHandler handler;  // 不注入注册表：委托面无处可去，明确失败
    auto task = std::make_shared<DownloadTask>(
        9103006u,
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
            to_hex(hash) + "|s=http://web.invalid/payload.bin|/",
        DownloadOptions{});
    task->set_output_path("/tmp/falcon-ed2k-web-noreg.out");

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(15000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("protocol registry not set"))
        << task->error_message();
    std::remove("/tmp/falcon-ed2k-web-noreg.out");
}

TEST(Ed2kWebSourceChainTest, WebSourceWithoutHttpHandlerFails)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    falcon::ProtocolRegistry registry;  // 空注册表：路由不到 http 处理器
    ED2KHandler handler;
    handler.set_protocol_registry(&registry);
    auto task = std::make_shared<DownloadTask>(
        9103007u,
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
            to_hex(hash) + "|s=http://web.invalid/payload.bin|/",
        DownloadOptions{});
    task->set_output_path("/tmp/falcon-ed2k-web-nohandler.out");

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(15000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("no handler for"))
        << task->error_message();
    std::remove("/tmp/falcon-ed2k-web-nohandler.out");
}

//==============================================================================
// ED2K-007：下载进度持久化——重启后从已校验块续传
//==============================================================================

/// 两块测试文件：块 0 = kTestPartSize，块 1 = tail 字节；返回载荷与分
/// 块哈希集（与被测客户端的分块法同源）
static std::pair<std::vector<uint8_t>, std::vector<std::array<uint8_t, 16>>>
make_two_block_fixture(size_t tail) {
    auto payload =
        pattern_payload(static_cast<size_t>(kTestPartSize) + tail);
    std::vector<std::array<uint8_t, 16>> blocks;
    blocks.push_back(md4(std::vector<uint8_t>(
        payload.begin(),
        payload.begin() + static_cast<std::ptrdiff_t>(kTestPartSize))));
    blocks.push_back(md4(std::vector<uint8_t>(
        payload.begin() + static_cast<std::ptrdiff_t>(kTestPartSize),
        payload.end())));
    return {std::move(payload), std::move(blocks)};
}

TEST(Ed2kPeerResumeTest, PreverifiedBlocksAreNotRequested)
{
    auto [payload, blocks] = make_two_block_fixture(1000);
    const auto hash = hash_of_hashes(blocks);  // 多分片文件哈希 = 哈希之哈希
    FakePeer peer(FakePeer::Mode::kServe, hash, payload, blocks);
    ASSERT_TRUE(peer.ready());

    Ed2kPeerClientConfig config;
    config.preverified_blocks = {0};
    std::vector<uint32_t> verified_cb;
    config.on_block_verified = [&](uint32_t block) {
        verified_cb.push_back(block);
    };
    uint64_t sink_min = ~0ull;
    uint64_t sink_end = 0;
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", peer.port(), hash, payload.size(),
        [&](uint64_t offset, const uint8_t*, size_t len) {
            sink_min = std::min(sink_min, offset);
            sink_end = std::max(sink_end, offset + len);
            return true;
        },
        {}, nullptr, config);
    ASSERT_TRUE(result.ok) << result.error;
    // 块 0 从未上电视角：请求区间全部落在块 0 末尾之后
    ASSERT_FALSE(peer.ranges_served().empty());
    for (const auto& [start, end] : peer.ranges_served()) {
        EXPECT_GE(start, kTestPartSize) << "preverified block was requested";
    }
    // 落盘面只覆盖块 1：起点在块 0 末尾，终点到文件尾
    EXPECT_EQ(kTestPartSize, sink_min);
    EXPECT_EQ(payload.size(), sink_end);
    // 只有块 1 走了「收齐即验」；块 0 的已验信任来自调用方
    ASSERT_EQ(1u, verified_cb.size());
    EXPECT_EQ(1u, verified_cb[0]);
}

TEST(Ed2kPeerResumeTest, FullyPreverifiedCompletesWithoutPeerContact)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    // 单块文件整块预验：驱动循环无未验块 → 不发起任何连接（对端端口
    // 恒拒连也能成功）
    Ed2kPeerClientConfig config;
    config.preverified_blocks = {0, 7, 99};  // 越界条目宽松忽略
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", 1, hash, payload.size(),
        [](uint64_t, const uint8_t*, size_t) { return true; }, {}, nullptr,
        config);
    ASSERT_TRUE(result.ok) << result.error;
}

TEST(Ed2kResumeChainTest, InterruptedDownloadResumesFromVerifiedBlocks)
{
    auto [payload, blocks] = make_two_block_fixture(400000);
    const auto hash = hash_of_hashes(blocks);  // 多分片文件哈希 = 哈希之哈希

    const std::string out =
        "/tmp/falcon-ed2k-resume-" + std::to_string(::getpid()) + ".out";
    const std::string sidecar = out + ".falcon.ed2k";
    std::remove(out.c_str());
    std::remove(sidecar.c_str());

    // 会话 1（「重启」前）：块 0 完整交付即断连 → 任务失败，但块 0 已
    // 验且落盘、边车在
    {
        FakePeer peer1(FakePeer::Mode::kCloseAfterBlock0, hash, payload,
                       blocks);
        ASSERT_TRUE(peer1.ready());
        ED2KHandler handler;
        const std::string link =
            "ed2k://|file|payload.bin|" + std::to_string(payload.size()) +
            "|" + to_hex(hash) + "|sources,127.0.0.1:" +
            std::to_string(peer1.port()) + "|/";
        auto task = std::make_shared<DownloadTask>(9104001u, link,
                                                   DownloadOptions{});
        task->set_output_path(out);
        handler.download(task, nullptr);
        ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(60000)))
            << "task did not reach terminal state";
        ASSERT_EQ(TaskStatus::Failed, task->status())
            << "interrupted session must fail: " << task->error_message();

        std::ifstream side(sidecar, std::ios::binary);
        ASSERT_TRUE(side) << "resume sidecar missing after interrupted "
                             "session";
        const std::string content{std::istreambuf_iterator<char>(side),
                                  std::istreambuf_iterator<char>()};
        EXPECT_NE(std::string::npos, content.find("verified 0"))
            << "sidecar: " << content;
        EXPECT_EQ(std::string::npos, content.find("verified 0,1"))
            << "block 1 must not be claimed verified: " << content;
    }

    // 会话 2（「重启」后）：全新 handler 实例 + 全新 peer——进程重启的
    // 进程内等价物（续传状态全部在盘）。从已验块 0 续传收尾块 1
    {
        FakePeer peer2(FakePeer::Mode::kServe, hash, payload, blocks);
        ASSERT_TRUE(peer2.ready());
        ED2KHandler handler;
        const std::string link =
            "ed2k://|file|payload.bin|" + std::to_string(payload.size()) +
            "|" + to_hex(hash) + "|sources,127.0.0.1:" +
            std::to_string(peer2.port()) + "|/";
        auto task = std::make_shared<DownloadTask>(9104002u, link,
                                                   DownloadOptions{});
        task->set_output_path(out);
        handler.download(task, nullptr);
        ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(60000)))
            << "task did not reach terminal state";
        ASSERT_EQ(TaskStatus::Completed, task->status())
            << task->error_message();
        // 续传证明：块 0 区间从未被重新请求
        ASSERT_FALSE(peer2.ranges_served().empty());
        for (const auto& [start, end] : peer2.ranges_served()) {
            EXPECT_GE(start, kTestPartSize)
                << "preverified block was re-requested after restart";
        }
        // 全文件字节一致
        std::ifstream file(out, std::ios::binary);
        std::vector<char> have(payload.size());
        file.read(have.data(), static_cast<std::streamsize>(payload.size()));
        ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()))
            << "output file size mismatch";
        EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()))
            << "resumed bytes diverged from fixture";
        // 完成即清边车
        std::ifstream side(sidecar, std::ios::binary);
        EXPECT_FALSE(side.good()) << "sidecar must be removed on completion";
    }

    std::remove(out.c_str());
    std::remove(sidecar.c_str());
}

TEST(Ed2kResumeChainTest, ResumeStateMismatchStartsFresh)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());

    const std::string out =
        "/tmp/falcon-ed2k-resume-stale-" + std::to_string(::getpid()) +
        ".out";
    const std::string sidecar = out + ".falcon.ed2k";
    std::remove(out.c_str());
    std::remove(sidecar.c_str());
    // 异己边车（哈希对不上 = 旧任务残留）：整份作废，全新下载
    {
        std::ofstream side(sidecar, std::ios::binary | std::ios::trunc);
        side << "falcon-ed2k-resume v1\nhash "
             << "00000000000000000000000000000000"
             << "\nsize " << payload.size() << "\npart " << kTestPartSize
             << "\nverified 0\n";
        ASSERT_TRUE(side.good());
    }

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" + std::to_string(peer.port()) +
        "|/";
    auto task = std::make_shared<DownloadTask>(9104003u, link,
                                               DownloadOptions{});
    task->set_output_path(out);
    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(30000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Completed, task->status())
        << task->error_message();
    // 全新下载证明：块 0 区间被重新请求过
    bool block0_requested = false;
    for (const auto& [start, end] : peer.ranges_served()) {
        if (start < kTestPartSize) {
            block0_requested = true;
        }
    }
    EXPECT_TRUE(block0_requested) << "stale state must not suppress "
                                     "block 0 requests";
    std::ifstream side(sidecar, std::ios::binary);
    EXPECT_FALSE(side.good()) << "sidecar must be removed on completion";

    std::remove(out.c_str());
    std::remove(sidecar.c_str());
}

} // namespace
