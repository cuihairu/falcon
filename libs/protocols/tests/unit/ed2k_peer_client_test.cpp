//! 显式 eD2K peer 源的最小下载闭环（ED2K-002）：in-process 假 peer 逐段
//! 驱动握手/排队/块传输（含排队等槽超时与对端早断的失败面）；真 amuled
//! 节点走查经环境变量门控（CI 无节点时跳过，本机验收时打开）。

#include "ed2k_peer_client.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using falcon::protocols::Ed2kPeerClientConfig;
using falcon::protocols::Ed2kPeerDownloadResult;
using falcon::protocols::ed2k_download_from_peer;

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

/// 假 peer 服务器：单连接，按模式驱动协议面
class FakePeer {
public:
    enum class Mode { kServe, kStallQueue, kCloseAfterHello };

    FakePeer(Mode mode, const std::array<uint8_t, 16>& file_hash,
             std::vector<uint8_t> file)
        : mode_(mode), file_hash_(file_hash), file_(std::move(file)) {
        listen_fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ready_ = ::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr),
                        sizeof(addr)) == 0 &&
                 ::listen(listen_fd_, 1) == 0;
        if (ready_) {
            socklen_t len = sizeof(addr);
            ::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr),
                          &len);
            port_ = ntohs(addr.sin_port);
            thread_ = std::thread([this] { serve(); });
        }
    }
    ~FakePeer() {
        ::close(listen_fd_);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    bool ready() const { return ready_; }
    uint16_t port() const { return port_; }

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
        const int conn = ::accept(listen_fd_, nullptr, nullptr);
        if (conn < 0) {
            return;
        }
        bool hello_seen = false;
        while (true) {
            uint8_t opcode = 0;
            std::vector<uint8_t> payload;
            if (!read_packet(conn, opcode, payload)) {
                ::close(conn);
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
                    break;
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
                    ::close(conn);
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
                    break;
                }
                Enc avail;
                avail.bytes(file_hash_.data(), 16);
                avail.u8(16);
                const uint8_t uh[16] = {};
                avail.bytes(uh, 16);
                avail.u32(1);
                if (!send_packet(conn, 0x58, avail.data())) {
                    break;
                }
            } else if (opcode == 0x51) {
                // HashSetAnswer：裸 hash + u32 count=1 + 文件哈希本体
                Enc set;
                set.bytes(file_hash_.data(), 16);
                set.u32(1);
                set.bytes(file_hash_.data(), 16);
                if (!send_packet(conn, 0x52, set.data())) {
                    break;
                }
            } else if (opcode == 0x54) {
                Enc rank;
                rank.u16(mode_ == Mode::kStallQueue ? 7 : 1);
                if (!send_packet(conn, 0x5C, rank.data())) {
                    break;
                }
                if (mode_ == Mode::kStallQueue) {
                    continue;  // 只报名次，永不给槽
                }
                if (!send_packet(conn, 0x55, {})) {
                    break;
                }
            } else if (opcode == 0x47 && !file_.empty()) {
                // RequestParts：裸 hash(16) + 3 起点 + 3 终点（分组线形制，
                // 同真 aMule 的读序）；逐区间拆两包 SendingPart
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
                for (int i = 0; i < 3; ++i) {
                    if (ends[i] <= starts[i]) {
                        continue;  // 空区间
                    }
                    const uint32_t mid = starts[i] + (ends[i] - starts[i]) / 2;
                    if (!send_sending_part(conn, starts[i], mid)) {
                        break;
                    }
                    if (!send_sending_part(conn, mid, ends[i])) {
                        break;
                    }
                }
            }
        }
        ::close(conn);
    }

    /// 发一段 [start, end)（真形制：16B 哈希 + 尾后区间 + 数据）
    bool send_sending_part(int conn, uint32_t start, uint32_t end) const {
        Enc part;
        part.bytes(file_hash_.data(), file_hash_.size());
        part.u32(start);
        part.u32(end);
        part.bytes(file_.data() + start, end - start);
        return send_packet(conn, 0x46, part.data());
    }

    Mode mode_;
    std::array<uint8_t, 16> file_hash_{};
    std::vector<uint8_t> file_;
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

/// 全量落盘 sink（内存向量；越界即失败）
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

TEST(Ed2kPeerClientTest, DownloadsWholeFileFromFakePeer)
{
    const auto payload = pattern_payload(300000);
    std::array<uint8_t, 16> hash{};
    for (size_t i = 0; i < hash.size(); ++i) {
        hash[i] = static_cast<uint8_t>(0x10 + i);
    }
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
    EXPECT_EQ(1u, result.queue_rank_seen);
    EXPECT_EQ("falcon-fake-peer", result.peer_name);
    EXPECT_EQ(payload, sink.out) << "payload bytes diverged";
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

/// 真 amuled 节点走查（环境变量门控；CI 无节点 → SKIP）：
///   FALCON_ED2K_LIVE_PEER="host port hash_hex size"
///   FALCON_ED2K_LIVE_SRC=<源文件路径，可选取证字节比对>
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
    EXPECT_EQ(static_cast<uint64_t>(size), result.bytes_received);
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

} // namespace
