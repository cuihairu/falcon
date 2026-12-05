/**
 * @file ed2k_peer_client.cpp
 * @brief eD2K peer 下载会话实现（握手/排队/块传输/分块校验，ED2K-002/003）
 *
 * 平台面：POSIX TCP socket（Linux/macOS）；Windows 走 winsock2，差异
 * 仅在初始化与句柄关闭（同 peer_punch.cpp 门控惯例）。
 *
 * 校验面（ED2K-003）：对端哈希集经「md4(concat(块哈希)) == 文件哈希」
 * 互相钉死后，分块数据流式 MD4 增量喂入、块收齐即比；坏了记块号，
 * 驱动层换新连接重取该块（预算受 max_verify_retries 约束）。
 *
 * @author Falcon Team
 * @date 2026-12-06
 */

#include "ed2k_peer_client.hpp"

#include "md4.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace falcon {
namespace protocols {

namespace {

/* ---- eD2K 线常量 ---- */

constexpr uint8_t kProtoEdonkey = 0xE3;   ///< eDonkey 包封
constexpr uint8_t kProtoEmule = 0xC5;     ///< eMule 扩展包封（u16 长度）

constexpr uint8_t kOpHello = 0x01;
constexpr uint8_t kOpHelloAnswer = 0x18;
/// eMule 系 MiscInfo 应答（0x4C）：部分实现（Debian aMule 2.3.3 实测）以
/// 它代替 HelloAnswer 应答 hello，载荷无 hashsize 前缀
constexpr uint8_t kOpMiscInfo = 0x4C;

/// eD2K 分片大小（aMule Constants.h PARTSIZE）；≤ 此值为单分片文件，
/// 哈希集即文件哈希本体，无需 0x51/0x52 交换
constexpr uint64_t kPartSize = 9728000;
constexpr uint8_t kOpFileRequest = 0x58;
constexpr uint8_t kOpHashSetRequest = 0x51;
constexpr uint8_t kOpHashSetAnswer = 0x52;
constexpr uint8_t kOpRequestParts = 0x47;
constexpr uint8_t kOpSendingPart = 0x46;
constexpr uint8_t kOpEndOfDownload = 0x56;
constexpr uint8_t kOpStartUploadReq = 0x54;
constexpr uint8_t kOpAcceptUploadReq = 0x55;
constexpr uint8_t kOpQueueRank = 0x5C;

constexpr uint8_t kTagName = 0x01;    ///< CT_Name（字符串标签）
constexpr uint8_t kTagVersion = 0x11; ///< CT_Version（u32 标签）
constexpr uint8_t kTagPort = 0x0F;    ///< CT_Port（u32 标签）
constexpr uint8_t kTagTypeString = 0x02;
constexpr uint8_t kTagTypeUint32 = 0x03;

/// 经典协议 32 位偏移；3 区间请求每区间上限（eMule 系上传分包粒度）
constexpr uint64_t kMaxRangeBytes = 180000;
/// 单包上限（SendingPart ≤ 3×180KB 载荷；hashset 大文件可到 MB 级）
constexpr uint32_t kMaxPacketBytes = 4u * 1024 * 1024;

/// 阶段化协议错误（error 字符串前缀区分握手/排队/传输）
class protocol_error : public std::runtime_error {
public:
    explicit protocol_error(const std::string& what)
        : std::runtime_error(what) {}
};

/* ---- 小端字节序读写 ---- */

class ByteWriter {
public:
    void u8(uint8_t v) { buf_.push_back(v); }
    void u16(uint16_t v) {
        buf_.push_back(static_cast<uint8_t>(v & 0xFF));
        buf_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            buf_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
        }
    }
    void bytes(const void* data, size_t len) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        buf_.insert(buf_.end(), p, p + len);
    }
    /// 标签：类型 + u16 名长 + 名 + 值
    void string_tag(uint8_t name, const std::string& value) {
        u8(kTagTypeString);
        u16(1);
        u8(name);
        u16(static_cast<uint16_t>(value.size()));
        bytes(value.data(), value.size());
    }
    void uint32_tag(uint8_t name, uint32_t value) {
        u8(kTagTypeUint32);
        u16(1);
        u8(name);
        u32(value);
    }
    const std::vector<uint8_t>& data() const { return buf_; }

private:
    std::vector<uint8_t> buf_;
};

/// 越界即抛的载荷读（截断/越界一律协议错误，不做部分解读）
class ByteReader {
public:
    ByteReader(const uint8_t* data, size_t len) : data_(data), len_(len) {}

    uint8_t u8() {
        if (pos_ + 1 > len_) {
            throw protocol_error("payload truncated (u8)");
        }
        return data_[pos_++];
    }
    uint16_t u16() {
        if (pos_ + 2 > len_) {
            throw protocol_error("payload truncated (u16)");
        }
        const uint16_t v =
            static_cast<uint16_t>(data_[pos_]) |
            static_cast<uint16_t>(static_cast<uint16_t>(data_[pos_ + 1])
                                  << 8);
        pos_ += 2;
        return v;
    }
    uint32_t u32() {
        if (pos_ + 4 > len_) {
            throw protocol_error("payload truncated (u32)");
        }
        uint32_t v = 0;
        for (int i = 3; i >= 0; --i) {
            v = (v << 8) | data_[pos_ + static_cast<size_t>(i)];
        }
        pos_ += 4;
        return v;
    }
    void hash(std::array<uint8_t, 16>& out) {
        if (pos_ + out.size() > len_) {
            throw protocol_error("payload truncated (hash)");
        }
        std::memcpy(out.data(), data_ + pos_, out.size());
        pos_ += out.size();
    }
    void raw(size_t len) {
        if (pos_ + len > len_) {
            throw protocol_error("payload truncated (raw)");
        }
        pos_ += len;
    }
    /// u8 长度前缀 + 定长字节（eD2K hash/字符串前缀形制）
    void len_prefixed_bytes(size_t expect, const char* what) {
        const size_t n = u8();
        if (n != expect) {
            throw protocol_error(std::string("bad length prefix for ") + what);
        }
        raw(expect);
    }
    /// 逐一读标签（名字/值布局各异，此处只挑 CT_Name 供诊断，其余跳过）
    void tags(size_t count, std::string& peer_name_out) {
        for (size_t i = 0; i < count; ++i) {
            const uint8_t type = u8();
            const uint16_t name_len = u16();
            if (name_len > 0 && pos_ + name_len > len_) {
                throw protocol_error("payload truncated (tag name)");
            }
            std::string name(reinterpret_cast<const char*>(data_ + pos_),
                             name_len);
            raw(name_len);
            switch (type) {
                case kTagTypeString: {
                    if (pos_ + 2 > len_) {
                        throw protocol_error("payload truncated (tag str)");
                    }
                    const uint16_t vlen = u16();
                    if (pos_ + vlen > len_) {
                        throw protocol_error("payload truncated (tag str)");
                    }
                    if (name.size() == 1 &&
                        static_cast<uint8_t>(name[0]) == kTagName &&
                        peer_name_out.empty()) {
                        peer_name_out.assign(
                            reinterpret_cast<const char*>(data_ + pos_), vlen);
                    }
                    raw(vlen);
                    break;
                }
                case kTagTypeUint32:
                    u32();
                    break;
                case 0x05:  // u16
                    u16();
                    break;
                case 0x01:  // hash
                    raw(16);
                    break;
                case 0x08:  // u64
                    u32();
                    u32();
                    break;
                case 0x09:  // blob（u16 长 + 字节）
                case 0x0A: {
                    const uint16_t blen = u16();
                    raw(blen);
                    break;
                }
                default:
                    // 未知类型标签无法定长跳过：按对端实现截断处理
                    throw protocol_error("unknown tag type " +
                                         std::to_string(type));
            }
        }
    }

private:
    const uint8_t* data_;
    size_t len_;
    size_t pos_ = 0;
};

/* ---- 平台 socket RAII ---- */

class SocketHandle {
public:
    SocketHandle() {
#ifdef _WIN32
        sock_ = INVALID_SOCKET;
#else
        sock_ = -1;
#endif
    }
    ~SocketHandle() { close(); }
    SocketHandle(const SocketHandle&) = delete;
    SocketHandle& operator=(const SocketHandle&) = delete;

#ifdef _WIN32
    using Raw = SOCKET;
    static constexpr Raw kInvalid = INVALID_SOCKET;
#else
    using Raw = int;
    static constexpr Raw kInvalid = -1;
#endif

    bool valid() const { return sock_ != kInvalid; }
    Raw raw() const { return sock_; }
    void reset(Raw s) {
        close();
        sock_ = s;
    }

    void close() {
        if (sock_ != kInvalid) {
#ifdef _WIN32
            ::closesocket(sock_);
#else
            ::close(sock_);
#endif
            sock_ = kInvalid;
        }
    }

private:
    Raw sock_;
};

/// 进程级 winsock 初始化（Windows 下一次性；POSIX 无操作）
struct WsaOnce {
    WsaOnce() {
#ifdef _WIN32
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
#endif
    }
};

int64_t ms_until(const std::chrono::steady_clock::time_point& deadline) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return 0;
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now)
        .count();
}

/// 非阻塞 connect + select 到 deadline；SO_ERROR 判成
int connect_with_timeout(const std::string& host, uint16_t port,
                         std::chrono::milliseconds timeout,
                         SocketHandle& out) {
    static WsaOnce wsa_once;
    (void)wsa_once;

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* list = nullptr;
    const int rc = ::getaddrinfo(host.c_str(),
                                 std::to_string(port).c_str(), &hints, &list);
    if (rc != 0 || list == nullptr) {
        return -1;
    }

    int fd = -1;
    for (addrinfo* ai = list; ai != nullptr; ai = ai->ai_next) {
        fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
        // 非阻塞 connect，select 等可写
        const int fl = ::fcntl(fd, F_GETFL, 0);
        ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        if (::connect(fd, ai->ai_addr, ai->ai_addrlen) != 0) {
            if (errno != EINPROGRESS) {
                ::close(fd);
                fd = -1;
                continue;
            }
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(static_cast<unsigned>(fd), &wfds);
            timeval tv{};
            tv.tv_sec = static_cast<long>(timeout.count() / 1000);
            tv.tv_usec = static_cast<long>((timeout.count() % 1000) * 1000);
            if (::select(fd + 1, nullptr, &wfds, nullptr, &tv) <= 0) {
                ::close(fd);
                fd = -1;
                continue;
            }
            int soerr = 0;
            socklen_t slen = sizeof(soerr);
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR,
                             reinterpret_cast<char*>(&soerr), &slen) != 0 ||
                soerr != 0) {
                ::close(fd);
                fd = -1;
                continue;
            }
        }
        // 恢复阻塞（后续读写用 select 控时）
        ::fcntl(fd, F_SETFL, fl);
        break;
    }
    ::freeaddrinfo(list);
    if (fd < 0) {
        return -1;
    }
    out.reset(fd);
    return 0;
}

/// select 控时的阻塞 recv（读满 want 或对端关闭/超时）
/// 返回：读到字节数；0 = 对端有序关闭；-1 = 超时；-2 = 错误
int64_t recv_full(const SocketHandle& sock, uint8_t* buf, size_t want,
                  std::chrono::steady_clock::time_point deadline) {
    size_t got = 0;
    while (got < want) {
        const int64_t remain = ms_until(deadline);
        if (remain <= 0) {
            return -1;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(static_cast<unsigned>(sock.raw()), &rfds);
        timeval tv{};
        tv.tv_sec = static_cast<long>(remain / 1000);
        tv.tv_usec = static_cast<long>((remain % 1000) * 1000);
        const int rc = ::select(static_cast<int>(sock.raw()) + 1, &rfds,
                                nullptr, nullptr, &tv);
        if (rc == 0) {
            return -1;
        }
        if (rc < 0) {
            return errno == EINTR ? -1 : -2;
        }
        const ssize_t n =
            ::recv(sock.raw(), reinterpret_cast<char*>(buf + got),
                   want - got, 0);
        if (n == 0) {
            return static_cast<int64_t>(got);
        }
        if (n < 0) {
            return errno == EINTR ? -1 : -2;
        }
        got += static_cast<size_t>(n);
    }
    return static_cast<int64_t>(got);
}

/// select 控时的阻塞 send（写满全部）
bool send_all(const SocketHandle& sock, const uint8_t* buf, size_t len,
              std::chrono::milliseconds timeout) {
    size_t sent = 0;
    while (sent < len) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(static_cast<unsigned>(sock.raw()), &wfds);
        timeval tv{};
        tv.tv_sec = static_cast<long>(timeout.count() / 1000);
        tv.tv_usec = static_cast<long>((timeout.count() % 1000) * 1000);
        if (::select(static_cast<int>(sock.raw()) + 1, nullptr, &wfds, nullptr,
                     &tv) <= 0) {
            return false;
        }
        const ssize_t n =
            ::send(sock.raw(), reinterpret_cast<const char*>(buf + sent),
                   len - sent, 0);
        if (n <= 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

struct Packet {
    uint8_t proto = kProtoEdonkey;
    uint8_t opcode = 0;
    std::vector<uint8_t> payload;
};

bool send_ed2k_packet(const SocketHandle& sock, uint8_t opcode,
                      const std::vector<uint8_t>& payload,
                      std::chrono::milliseconds timeout) {
    ByteWriter head;
    head.u8(kProtoEdonkey);
    // 长度字段含操作码本身（aMule CPacket 按 packetlength-1 还原载荷；
    // 少 1 字节会被对端读成截断包 → 解析越界 → 静默断连）
    head.u32(static_cast<uint32_t>(payload.size()) + 1);
    head.u8(opcode);
    if (!send_all(sock, head.data().data(), head.data().size(), timeout)) {
        return false;
    }
    if (payload.empty()) {
        return true;
    }
    return send_all(sock, payload.data(), payload.size(), timeout);
}

/// 收一包（自动区分 0xE3/0xC5 包封；闭包返回 ok=false）
/// 返回 0 = 包就绪；-1 = 超时；-2 = 对端关闭/错误
int recv_packet(const SocketHandle& sock, Packet& out,
                std::chrono::steady_clock::time_point deadline) {
    uint8_t head[5] = {};
    const int64_t n = recv_full(sock, head, 1, deadline);
    if (n <= 0) {
        return n == 0 ? -2 : -1;
    }
    out.proto = head[0];
    uint32_t length = 0;
    if (out.proto == kProtoEmule) {
        const int64_t r = recv_full(sock, head, 2, deadline);
        if (r < 2) {
            return r < 0 ? -1 : -2;
        }
        ByteReader rd(head, 2);
        length = rd.u16();
    } else if (out.proto == kProtoEdonkey) {
        const int64_t r = recv_full(sock, head, 4, deadline);
        if (r < 4) {
            return r < 0 ? -1 : -2;
        }
        ByteReader rd(head, 4);
        length = rd.u32();
    } else {
        throw protocol_error("unknown packet protocol 0x" +
                             std::to_string(out.proto));
    }
    // 两种包封的长度字段都含操作码本身（载荷 = length - 1，同 aMule CPacket）
    if (length == 0) {
        throw protocol_error("packet length 0 (must cover opcode)");
    }
    if (length > kMaxPacketBytes) {
        throw protocol_error("packet too large: " + std::to_string(length));
    }
    const int64_t r = recv_full(sock, head, 1, deadline);
    if (r <= 0) {
        return r < 0 ? -1 : -2;
    }
    out.opcode = head[0];
    const uint32_t body_len = length - 1;
    out.payload.assign(body_len, 0);
    if (body_len > 0) {
        const int64_t body =
            recv_full(sock, out.payload.data(), body_len, deadline);
        if (body < static_cast<int64_t>(body_len)) {
            return body < 0 ? -1 : -2;
        }
    }
    return 0;
}

/* ---- 会话帧 ---- */

ByteWriter hello_payload(const Ed2kPeerClientConfig& config) {
    ByteWriter w;
    std::array<uint8_t, 16> hash = config.user_hash;
    if (hash == std::array<uint8_t, 16>{}) {
        // 每会话随机化：user hash 是对端眼里的客户端身份，固定哈希的
        // 重复走查会撞上 aMule 残留的已传块记录（AddReqBlock 对
        // DoneBlocks 里的重复区间静默去重 → 请求被丢、收不到数据）
        std::random_device device;
        for (auto& byte : hash) {
            byte = static_cast<uint8_t>(device() & 0xFFu);
        }
    }
    w.u8(16);
    w.bytes(hash.data(), hash.size());
    w.u32(0x0100007Fu);  // 127.0.0.1 形制的本端 id（本单不被对端回连假设）
    w.u16(config.client_port);
    w.u32(3);  // name / version / port
    w.string_tag(kTagName, config.client_name);
    w.uint32_tag(kTagVersion, 0x3Cu);  // eDonkey 兼容版本（eMule 系 60）
    w.uint32_tag(kTagPort, config.client_port);
    // 尾部服务器字段（aMule ProcessHelloTypePacket 在标签循环后必读，
    // 缺席即解析越界 → 静默断连）：未连服务器时报 0
    w.u32(0);
    w.u16(0);
    return w;
}

ByteWriter hash_request_payload(const std::array<uint8_t, 16>& file_hash) {
    ByteWriter w;
    // 文件哈希在请求载荷里是裸 16 字节（u8 前缀只存在于 hello 的
    // hashsize 字段；带前缀会被对端读错哈希 → 当作未知文件断连）
    w.bytes(file_hash.data(), file_hash.size());
    return w;
}

/* ---- 单会话 ---- */

/// 单会话产出：fatal=传输/取消等不可续错误（整体中止，不再重取）；
/// corrupt_blocks=完整收到但 MD4 不符的分块（驱动换连接重取）
struct SessionOutcome {
    bool fatal = false;
    std::string error;
    std::vector<size_t> corrupt_blocks;
    uint64_t bytes_received = 0;
    uint32_t queue_rank_seen = 0;
    std::string peer_name;
};

/// 单连接会话：握手 → FileRequest → 哈希集（多分片，经 md4(concat)
/// 与文件哈希互钉）→ 排队等槽 → 按 need 计划逐块传输并分块校验。
/// 校验通过的块置 verified[b]=true；fatal 时 verified 只反映已比过的块。
SessionOutcome run_peer_session(
    const std::string& host, uint16_t port,
    const std::array<uint8_t, 16>& file_hash, uint64_t file_size,
    const std::vector<bool>& need,
    const std::function<bool(uint64_t, const uint8_t*, size_t)>& sink,
    const std::function<void(uint64_t, uint64_t)>& progress,
    uint64_t progress_base, const std::atomic<bool>* cancel_flag,
    const Ed2kPeerClientConfig& config, std::vector<bool>& verified) {
    SessionOutcome outcome;
    const size_t block_count = verified.size();

    SocketHandle sock;
    if (connect_with_timeout(host, port, config.connect_timeout, sock) != 0) {
        outcome.fatal = true;
        outcome.error = "connect failed: " + host + ":" + std::to_string(port);
        return outcome;
    }

    try {
        /* 1) 握手：Hello → HelloAnswer → eMuleInfo（对端以此判握手完成） */
        send_ed2k_packet(sock, kOpHello, hello_payload(config).data(),
                         config.io_timeout);

        std::chrono::steady_clock::time_point io_deadline =
            std::chrono::steady_clock::now() + config.io_timeout;
        bool hello_answered = false;
        while (!hello_answered) {
            if (cancel_flag != nullptr && cancel_flag->load()) {
                outcome.fatal = true;
                outcome.error = "cancelled during handshake";
                return outcome;
            }
            Packet pkt;
            const int rc = recv_packet(sock, pkt, io_deadline);
            if (rc == -1) {
                outcome.fatal = true;
                outcome.error = "handshake: peer did not answer hello in time";
                return outcome;
            }
            if (rc != 0) {
                outcome.fatal = true;
                outcome.error = "handshake: connection closed by peer";
                return outcome;
            }
            if (pkt.opcode == kOpHelloAnswer) {
                ByteReader rd(pkt.payload.data(), pkt.payload.size());
                rd.len_prefixed_bytes(16, "peer hash");
                rd.u32();  // 对端 id
                rd.u16();  // 对端端口
                const uint32_t tag_count = rd.u32();
                rd.tags(tag_count, outcome.peer_name);
                hello_answered = true;
            } else if (pkt.opcode == kOpMiscInfo &&
                       pkt.payload.size() >= 26) {
                // MiscInfo 形制：hash(16) 直接开头（无 hashsize 前缀），
                // 其后 id/port/tags 与 HelloAnswer 同序
                ByteReader rd(pkt.payload.data(), pkt.payload.size());
                std::array<uint8_t, 16> peer_hash{};
                rd.hash(peer_hash);
                rd.u32();  // 对端 id
                rd.u16();  // 对端端口
                const uint32_t tag_count = rd.u32();
                rd.tags(tag_count, outcome.peer_name);
                hello_answered = true;
            }
            // 对端可能在应答前后夹发 eMuleInfo（0xC5 0x91）——忽略。
            // 实测（Debian aMule 2.3.3）：主动补发 eMuleInfo 会被静默断连，
            // 而不发它文件请求/排队/传输全流程照常——故不发送。
        }

        /* 2) FileRequest：等对端确认文件在场（0x59 名字应答/0x58 可用性） */
        send_ed2k_packet(sock, kOpFileRequest,
                         hash_request_payload(file_hash).data(),
                         config.io_timeout);

        /* 3) 校验基线：单分片文件哈希集即文件哈希本体（aMule 对单分片
         * 0x51 不应答——实测静默，跳过交换）；多分片文件换哈希集并
         * 逐项钉死。 */
        std::vector<std::array<uint8_t, 16>> expected_hashes;
        bool hashset_answered = block_count == 1;
        if (hashset_answered) {
            expected_hashes.push_back(file_hash);
        } else {
            send_ed2k_packet(sock, kOpHashSetRequest,
                             hash_request_payload(file_hash).data(),
                             config.io_timeout);
        }
        io_deadline = std::chrono::steady_clock::now() + config.io_timeout;
        while (!hashset_answered) {
            if (cancel_flag != nullptr && cancel_flag->load()) {
                outcome.fatal = true;
                outcome.error = "cancelled during hashset";
                return outcome;
            }
            Packet pkt;
            const int rc = recv_packet(sock, pkt, io_deadline);
            if (rc == -1) {
                outcome.fatal = true;
                outcome.error = "hashset: peer did not answer in time";
                return outcome;
            }
            if (rc != 0) {
                outcome.fatal = true;
                outcome.error = "hashset: connection closed by peer";
                return outcome;
            }
            if (pkt.opcode != kOpHashSetAnswer) {
                continue;  // 0x59/0x58 等信息帧忽略
            }
            ByteReader rd(pkt.payload.data(), pkt.payload.size());
            std::array<uint8_t, 16> answered{};
            rd.hash(answered);
            if (answered != file_hash) {
                throw protocol_error("hashset answer for a different file");
            }
            const size_t remaining = pkt.payload.size() - 16;
            // 计数字段 u32/u16 自适应：先按位置窥读判自洽，再真正消费
            //（先读后判会推进读位，u16 回落就读错位了）。两形制互斥：
            // u16 应答的 remaining−2 = 16c 与 u32 的 remaining−4 = 16c
            // 不可能同时成立（mod 16 余 14）
            const uint8_t* count_base = pkt.payload.data() + 16;
            auto le_at = [](const uint8_t* p, size_t n) {
                uint32_t v = 0;
                for (size_t i = 0; i < n; ++i) {
                    v |= static_cast<uint32_t>(p[i]) << (8 * i);
                }
                return v;
            };
            bool count_ok = false;
            size_t count = 0;
            size_t count_width = 0;
            if (remaining >= 4) {
                const uint32_t c = le_at(count_base, 4);
                if (static_cast<size_t>(c) * 16 == remaining - 4) {
                    count = c;
                    count_ok = true;
                    count_width = 4;
                }
            }
            if (!count_ok && remaining >= 2) {
                const uint32_t c = le_at(count_base, 2);
                if (static_cast<size_t>(c) * 16 == remaining - 2) {
                    count = c;
                    count_ok = true;
                    count_width = 2;
                }
            }
            if (!count_ok) {
                throw protocol_error("hashset answer count inconsistent");
            }
            rd.raw(count_width);
            // 条目形制自适应：count 即分块数（eMule 系，裸块哈希序列），
            // 或 count 含文件哈希（首条目应等于文件哈希）——两系对齐到
            // 纯块哈希序列，对不上即拒
            std::vector<std::array<uint8_t, 16>> entries(count);
            for (auto& entry : entries) {
                rd.hash(entry);
            }
            if (count == block_count) {
                expected_hashes = std::move(entries);
            } else if (count == block_count + 1 && entries[0] == file_hash) {
                expected_hashes.assign(entries.begin() + 1, entries.end());
            } else {
                throw protocol_error(
                    "hashset entry count " + std::to_string(count) +
                    " inconsistent with part count " +
                    std::to_string(block_count));
            }
            // eD2K 多分片文件哈希 = md4(concat(块哈希))：哈希集与文件
            // 哈希互相钉死，错集在此拒绝（重连也换不来对的基线）
            std::vector<uint8_t> joined;
            joined.reserve(expected_hashes.size() * 16);
            for (const auto& block_hash : expected_hashes) {
                joined.insert(joined.end(), block_hash.begin(),
                              block_hash.end());
            }
            if (ed2k::md4(joined) != file_hash) {
                throw protocol_error(
                    "hashset does not hash to the file hash (block count " +
                    std::to_string(expected_hashes.size()) + ")");
            }
            hashset_answered = true;
        }

        /* 4) 排队等槽：StartUploadReq → QueueRank… → AcceptUploadReq。
         * 排队中对端可能长时间静默（名次更新间隔远大于单包超时）——
         * 单包超时不报错，只回总门（slot_wait_timeout）判定。 */
        send_ed2k_packet(sock, kOpStartUploadReq,
                         hash_request_payload(file_hash).data(),
                         config.io_timeout);
        const std::chrono::steady_clock::time_point slot_deadline =
            std::chrono::steady_clock::now() + config.slot_wait_timeout;
        bool slot_granted = false;
        while (!slot_granted) {
            if (cancel_flag != nullptr && cancel_flag->load()) {
                outcome.fatal = true;
                outcome.error = "cancelled while queued";
                return outcome;
            }
            if (ms_until(slot_deadline) <= 0) {
                outcome.fatal = true;
                outcome.error =
                    "upload slot not granted within timeout (queue rank " +
                    std::to_string(outcome.queue_rank_seen) + ")";
                return outcome;
            }
            const auto now = std::chrono::steady_clock::now();
            io_deadline = std::min(now + config.io_timeout, slot_deadline);
            Packet pkt;
            const int rc = recv_packet(sock, pkt, io_deadline);
            if (rc == -1) {
                continue;  // 超时回总门判定
            }
            if (rc != 0) {
                outcome.fatal = true;
                outcome.error = "queue: connection closed by peer";
                return outcome;
            }
            if (pkt.opcode == kOpQueueRank && pkt.payload.size() >= 2) {
                ByteReader rd(pkt.payload.data(), pkt.payload.size());
                outcome.queue_rank_seen = rd.u16();
            } else if (pkt.opcode == kOpAcceptUploadReq) {
                slot_granted = true;
            }
            // 其余帧（重复 hashset 应答等）忽略
        }

        /* 5) 块传输：按 need 计划逐块请求（块内 3 区间 ≤ 180KB，区间
         * 端点尾后式、线上分组布局），分块 MD4 流式校验——块收齐即比，
         * 坏了记块号留给驱动换连接重取。 */
        for (size_t block = 0; block < block_count; ++block) {
            if (!need[block] || verified[block]) {
                continue;
            }
            const uint64_t block_start =
                static_cast<uint64_t>(block) * kPartSize;
            const uint64_t block_end =
                std::min(block_start + kPartSize, file_size);
            ed2k::Md4 verifier;
            uint64_t next = block_start;
            uint64_t requested_through = block_start;
            while (next < block_end) {
                if (cancel_flag != nullptr && cancel_flag->load()) {
                    outcome.fatal = true;
                    outcome.error = "cancelled during transfer";
                    return outcome;
                }
                if (next == requested_through) {
                    // 下一批 ≤3 区间：aMule 按 EndOffset 尾后处理
                    //（== 块尾/文件大小合法，超出断连），线上「分组」
                    // 布局（3 起点后 3 终点），空槽位保持 0/0
                    uint32_t starts[3] = {0, 0, 0};
                    uint32_t ends[3] = {0, 0, 0};
                    uint64_t batch_end = requested_through;
                    for (int i = 0; i < 3 && batch_end < block_end; ++i) {
                        const uint64_t end =
                            std::min(batch_end + kMaxRangeBytes, block_end);
                        starts[i] = static_cast<uint32_t>(batch_end);
                        ends[i] = static_cast<uint32_t>(end);
                        batch_end = end;
                    }
                    ByteWriter req;
                    req.bytes(file_hash.data(), file_hash.size());
                    for (const uint32_t start : starts) {
                        req.u32(start);
                    }
                    for (const uint32_t end : ends) {
                        req.u32(end);
                    }
                    send_ed2k_packet(sock, kOpRequestParts, req.data(),
                                     config.io_timeout);
                    requested_through = batch_end;
                }

                // 截止线按「收到包」滑动（对端按上传槽限速细水长流，
                // 固定整轮期限会在健康传输中途误判停滞）
                Packet pkt;
                io_deadline =
                    std::chrono::steady_clock::now() + config.io_timeout;
                const int rc = recv_packet(sock, pkt, io_deadline);
                if (rc == -1) {
                    outcome.fatal = true;
                    outcome.error = "transfer: peer stalled at " +
                                    std::to_string(next) + "/" +
                                    std::to_string(file_size) +
                                    " (block " + std::to_string(block) + ")";
                    return outcome;
                }
                if (rc != 0) {
                    outcome.fatal = true;
                    outcome.error = "transfer: connection closed by peer at " +
                                    std::to_string(next) + " (block " +
                                    std::to_string(block) + ")";
                    return outcome;
                }
                if (pkt.opcode != kOpSendingPart) {
                    continue;  // 0x5C 名次更新等伴生帧忽略
                }
                ByteReader rd(pkt.payload.data(), pkt.payload.size());
                // 载荷首部是 16 字节文件哈希，其后才是区间（漏读会把
                // 哈希字节当成偏移 → 越界报错）
                std::array<uint8_t, 16> part_hash{};
                rd.hash(part_hash);
                const uint32_t start = rd.u32();
                const uint32_t end = rd.u32();
                // 分块校验靠连续喂入：区间必须严丝合缝续在 next 上、
                // 不得越过本块尾、不得为空——乱序/越界/空段一律协议
                // 错误（错误带原始数值，哈希冒充偏移一眼可辨）
                if (end <= start || static_cast<uint64_t>(start) != next ||
                    static_cast<uint64_t>(end) > block_end ||
                    pkt.payload.size() < 24 + (end - start)) {
                    throw protocol_error(
                        "sending part breaks contiguous stream: start=" +
                        std::to_string(start) + " expected=" +
                        std::to_string(next) + " end=" + std::to_string(end) +
                        " block_limit=" + std::to_string(block_end) +
                        " payload=" + std::to_string(pkt.payload.size()));
                }
                const uint8_t* data = pkt.payload.data() + 24;
                const size_t len = end - start;
                verifier.update(data, len);
                if (!sink(start, data, len)) {
                    outcome.fatal = true;
                    outcome.error = "local sink failed at offset " +
                                    std::to_string(start);
                    return outcome;
                }
                next += len;
                outcome.bytes_received += len;
                if (progress) {
                    progress(progress_base + outcome.bytes_received,
                             file_size);
                }
            }
            if (verifier.finish() != expected_hashes[block]) {
                // 数据已按 offset 落盘但作废（重取会重写同一段）：
                // 记块号继续收后续块，会话不因校验失败中断
                outcome.corrupt_blocks.push_back(block);
                continue;
            }
            verified[block] = true;
        }
        send_ed2k_packet(sock, kOpEndOfDownload,
                         hash_request_payload(file_hash).data(),
                         config.io_timeout);
        return outcome;
    } catch (const protocol_error& e) {
        outcome.fatal = true;
        outcome.error = e.what();
        return outcome;
    } catch (const std::exception& e) {
        outcome.fatal = true;
        outcome.error = std::string("peer session error: ") + e.what();
        return outcome;
    }
}

} // namespace

Ed2kPeerDownloadResult ed2k_download_from_peer(
    const std::string& host, uint16_t port,
    const std::array<uint8_t, 16>& file_hash, uint64_t file_size,
    const std::function<bool(uint64_t, const uint8_t*, size_t)>& sink,
    const std::function<void(uint64_t, uint64_t)>& progress,
    const std::atomic<bool>* cancel_flag, const Ed2kPeerClientConfig& config) {
    Ed2kPeerDownloadResult result;
    if (file_size == 0 || file_size > 0xFFFFFFFEull) {
        result.error =
            "file size out of classic eD2K range (1..4GB-2): " +
            std::to_string(file_size);
        return result;
    }

    // 驱动循环：每次会话取「未校验分块」计划；校验失败的块换新连接
    // 重取（对端按连接重发 DoneBlocks 之外的数据，重取面即全新会话），
    // 预算受 max_verify_retries 约束。全部分块校验通过才置 ok。
    const size_t block_count =
        static_cast<size_t>((file_size + kPartSize - 1) / kPartSize);
    std::vector<bool> verified(block_count, false);
    unsigned retry_budget = config.max_verify_retries;
    uint64_t total_bytes = 0;

    while (true) {
        std::vector<bool> need(block_count, false);
        bool any_need = false;
        for (size_t block = 0; block < block_count; ++block) {
            need[block] = !verified[block];
            any_need = any_need || need[block];
        }
        if (!any_need) {
            result.ok = true;
            return result;
        }

        SessionOutcome session = run_peer_session(
            host, port, file_hash, file_size, need, sink, progress,
            total_bytes, cancel_flag, config, verified);
        total_bytes += session.bytes_received;
        result.bytes_received = total_bytes;
        if (session.queue_rank_seen != 0) {
            result.queue_rank_seen = session.queue_rank_seen;
        }
        if (!session.peer_name.empty()) {
            result.peer_name = session.peer_name;
        }
        if (session.fatal) {
            result.error = session.error;
            return result;
        }
        if (session.corrupt_blocks.empty()) {
            // 无传输错误又无坏块：剩余块全验过即成功（回环出口的等价
            // 判定），仍有未验块则属异常状态，报内部不一致
            bool all_verified = true;
            for (size_t block = 0; block < block_count; ++block) {
                all_verified = all_verified && verified[block];
            }
            if (all_verified) {
                result.ok = true;
            } else {
                result.error = "session ended with blocks still unverified";
            }
            return result;
        }
        for (const size_t block : session.corrupt_blocks) {
            if (retry_budget == 0) {
                result.error = "block " + std::to_string(block) +
                               " failed hash verification (verify retries "
                               "exhausted)";
                return result;
            }
            --retry_budget;
            ++result.corrupted_blocks_refetched;
        }
    }
}

} // namespace protocols
} // namespace falcon
