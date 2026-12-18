/**
 * @file ed2k_wire.hpp
 * @brief eD2K 线格式公共底座（peer 客户端与服务器客户端共用，内部头）
 *
 * 包封与读写底座：0xE3/0xC5 双包封收帧（长度字段含操作码本身）、小端
 * ByteWriter/ByteReader、平台 socket RAII、控时 connect/recv/send、
 * 发帧收帧。全部由 ED2K-002 对真 Debian amuled 2.3.3 实测钉死，勿改
 * 形制；新增字段语义请查 aMule src/include/protocol/ed2k/Client2Server。
 *
 * 平台面：POSIX TCP socket（Linux/macOS）；Windows 走 winsock2，差异
 * 仅在初始化与句柄关闭（同 peer_punch.cpp 门控惯例）。
 *
 * @author Falcon Team
 * @date 2026-12-06
 */

#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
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
#include <errno.h>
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
namespace ed2k {
namespace wire {

constexpr uint8_t kProtoEdonkey = 0xE3; ///< eDonkey 包封
constexpr uint8_t kProtoEmule = 0xC5;   ///< eMule 扩展包封（u16 长度）

/// 单包上限（SendingPart ≤ 3×180KB 载荷；hashset 大文件可到 MB 级）
constexpr uint32_t kMaxPacketBytes = 4u * 1024 * 1024;

/// 阶段化协议错误（error 字符串前缀区分握手/排队/传输等阶段）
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
    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            buf_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
        }
    }
    void bytes(const void* data, size_t len) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        buf_.insert(buf_.end(), p, p + len);
    }
    /// 标签：类型 + u16 名长 + 名 + 值（aMule CFileDataIO::WriteTag 形制；
    /// 数值名写 u16(1)+u8 名 id）
    void string_tag(uint8_t name, const std::string& value) {
        u8(0x02);  // TAGTYPE_STRING
        u16(1);
        u8(name);
        u16(static_cast<uint16_t>(value.size()));
        bytes(value.data(), value.size());
    }
    void uint32_tag(uint8_t name, uint32_t value) {
        u8(0x03);  // TAGTYPE_UINT32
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
    uint64_t u64() {
        if (pos_ + 8 > len_) {
            throw protocol_error("payload truncated (u64)");
        }
        uint64_t v = 0;
        for (int i = 7; i >= 0; --i) {
            v = (v << 8) | data_[pos_ + static_cast<size_t>(i)];
        }
        pos_ += 8;
        return v;
    }
    /// 定长字节段转字符串（Kad 标签名/值用；服务器标签走 tags()）
    std::string bytes_str(size_t len) {
        if (pos_ + len > len_) {
            throw protocol_error("payload truncated (bytes)");
        }
        std::string s(reinterpret_cast<const char*>(data_ + pos_), len);
        pos_ += len;
        return s;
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
                case 0x02: {  // TAGTYPE_STRING
                    if (pos_ + 2 > len_) {
                        throw protocol_error("payload truncated (tag str)");
                    }
                    const uint16_t vlen = u16();
                    if (pos_ + vlen > len_) {
                        throw protocol_error("payload truncated (tag str)");
                    }
                    if (name.size() == 1 &&
                        static_cast<uint8_t>(name[0]) == 0x01 /*CT_Name*/ &&
                        peer_name_out.empty()) {
                        peer_name_out.assign(
                            reinterpret_cast<const char*>(data_ + pos_), vlen);
                    }
                    raw(vlen);
                    break;
                }
                case 0x03:  // TAGTYPE_UINT32
                    u32();
                    break;
                case 0x05:  // u16
                    u16();
                    break;
                case 0x01:  // hash16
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

    size_t pos() const { return pos_; }
    size_t remaining() const { return len_ - pos_; }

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

inline void close_raw_socket(SocketHandle::Raw sock) {
    if (sock == SocketHandle::kInvalid) return;
#ifdef _WIN32
    ::closesocket(sock);
#else
    ::close(sock);
#endif
}

inline bool socket_call_interrupted() {
#ifdef _WIN32
    return ::WSAGetLastError() == WSAEINTR;
#else
    return errno == EINTR;
#endif
}

/// 进程级 winsock 初始化（Windows 下一次性；POSIX 无操作）
struct WsaOnce {
    WsaOnce() {
#ifdef _WIN32
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
#endif
    }
};

inline int64_t ms_until(
    const std::chrono::steady_clock::time_point& deadline) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return 0;
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                 now)
        .count();
}

/// 非阻塞 connect + select 到 deadline；SO_ERROR 判成
inline int connect_with_timeout(const std::string& host, uint16_t port,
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

    SocketHandle::Raw fd = SocketHandle::kInvalid;
    for (addrinfo* ai = list; ai != nullptr; ai = ai->ai_next) {
        fd = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd == SocketHandle::kInvalid) {
            continue;
        }
        // 非阻塞 connect，select 等可写
#ifdef _WIN32
        u_long nonblocking = 1;
        if (::ioctlsocket(fd, FIONBIO, &nonblocking) != 0) {
            close_raw_socket(fd);
            fd = SocketHandle::kInvalid;
            continue;
        }
        if (::connect(fd, ai->ai_addr, static_cast<int>(ai->ai_addrlen)) != 0) {
            const int error = ::WSAGetLastError();
            if (error != WSAEINPROGRESS && error != WSAEWOULDBLOCK) {
                close_raw_socket(fd);
                fd = SocketHandle::kInvalid;
                continue;
            }
#else
        const int fl = ::fcntl(fd, F_GETFL, 0);
        ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        if (::connect(fd, ai->ai_addr, ai->ai_addrlen) != 0) {
            if (errno != EINPROGRESS) {
                ::close(fd);
                fd = -1;
                continue;
            }
#endif
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            timeval tv{};
            tv.tv_sec = static_cast<long>(timeout.count() / 1000);
            tv.tv_usec = static_cast<long>((timeout.count() % 1000) * 1000);
#ifdef _WIN32
            if (::select(0, nullptr, &wfds, nullptr, &tv) <= 0) {
#else
            if (::select(fd + 1, nullptr, &wfds, nullptr, &tv) <= 0) {
#endif
                close_raw_socket(fd);
                fd = SocketHandle::kInvalid;
                continue;
            }
            int soerr = 0;
#ifdef _WIN32
            int slen = sizeof(soerr);
#else
            socklen_t slen = sizeof(soerr);
#endif
            if (::getsockopt(fd, SOL_SOCKET, SO_ERROR,
                             reinterpret_cast<char*>(&soerr), &slen) != 0 ||
                soerr != 0) {
                close_raw_socket(fd);
                fd = -1;
                continue;
            }
#ifdef _WIN32
        }
        nonblocking = 0;
        ::ioctlsocket(fd, FIONBIO, &nonblocking);
#else
        }
        // 恢复阻塞（后续读写用 select 控时）
        ::fcntl(fd, F_SETFL, fl);
#endif
        break;
    }
    ::freeaddrinfo(list);
    if (fd == SocketHandle::kInvalid) {
        return -1;
    }
    out.reset(fd);
    return 0;
}

/// select 控时的阻塞 recv（读满 want 或对端关闭/超时/取消）
/// 返回：读到字节数；0 = 对端有序关闭；-1 = 超时；-2 = 错误；-3 = stop 请求
inline int64_t recv_full(const SocketHandle& sock, uint8_t* buf, size_t want,
                         std::chrono::steady_clock::time_point deadline,
                         const std::function<bool()>& stop_requested = {}) {
    size_t got = 0;
    while (got < want) {
        const int64_t remain = ms_until(deadline);
        if (remain <= 0) {
            return -1;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock.raw(), &rfds);
        // Poll in short slices so a protocol session can observe pause/cancel
        // while the peer is silent (notably while queued for an upload slot).
        const int64_t wait_ms = std::min<int64_t>(remain, 100);
        timeval tv{};
        tv.tv_sec = static_cast<long>(wait_ms / 1000);
        tv.tv_usec = static_cast<long>((wait_ms % 1000) * 1000);
#ifdef _WIN32
        const int rc = ::select(0, &rfds,
#else
        const int rc = ::select(static_cast<int>(sock.raw()) + 1, &rfds,
#endif
                                nullptr, nullptr, &tv);
        if (rc == 0) {
            if (stop_requested && stop_requested()) return -3;
            if (ms_until(deadline) <= 0) return -1;
            continue;
        }
        if (rc < 0) {
            return socket_call_interrupted() ? -1 : -2;
        }
#ifdef _WIN32
        const int n =
            ::recv(sock.raw(), reinterpret_cast<char*>(buf + got),
                   static_cast<int>(want - got), 0);
#else
        const ssize_t n =
            ::recv(sock.raw(), reinterpret_cast<char*>(buf + got),
                   want - got, 0);
#endif
        if (n == 0) {
            return static_cast<int64_t>(got);
        }
        if (n < 0) {
            return socket_call_interrupted() ? -1 : -2;
        }
        got += static_cast<size_t>(n);
    }
    return static_cast<int64_t>(got);
}

/// select 控时的阻塞 send（写满全部）
inline bool send_all(const SocketHandle& sock, const uint8_t* buf, size_t len,
                     std::chrono::milliseconds timeout) {
    size_t sent = 0;
    while (sent < len) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(sock.raw(), &wfds);
        timeval tv{};
        tv.tv_sec = static_cast<long>(timeout.count() / 1000);
        tv.tv_usec = static_cast<long>((timeout.count() % 1000) * 1000);
#ifdef _WIN32
        if (::select(0, nullptr, &wfds, nullptr,
#else
        if (::select(static_cast<int>(sock.raw()) + 1, nullptr, &wfds, nullptr,
#endif
                     &tv) <= 0) {
            return false;
        }
#ifdef _WIN32
        const int n =
            ::send(sock.raw(), reinterpret_cast<const char*>(buf + sent),
                   static_cast<int>(len - sent), 0);
#else
        const ssize_t n =
            ::send(sock.raw(), reinterpret_cast<const char*>(buf + sent),
                   len - sent, 0);
#endif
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

inline bool send_ed2k_packet(const SocketHandle& sock, uint8_t opcode,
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

/// 收一包（自动区分 0xE3/0xC5 包封）
/// 返回 0 = 包就绪；-1 = 超时；-2 = 对端关闭/错误；-3 = stop 请求
inline int recv_packet(const SocketHandle& sock, Packet& out,
                       std::chrono::steady_clock::time_point deadline,
                       const std::function<bool()>& stop_requested = {}) {
    uint8_t head[5] = {};
    const int64_t n = recv_full(sock, head, 1, deadline, stop_requested);
    if (n == -3) return -3;
    if (n <= 0) {
        return n == 0 ? -2 : -1;
    }
    out.proto = head[0];
    uint32_t length = 0;
    if (out.proto == kProtoEmule) {
        const int64_t r = recv_full(sock, head, 2, deadline, stop_requested);
        if (r == -3) return -3;
        if (r < 2) {
            return r < 0 ? -1 : -2;
        }
        ByteReader rd(head, 2);
        length = rd.u16();
    } else if (out.proto == kProtoEdonkey) {
        const int64_t r = recv_full(sock, head, 4, deadline, stop_requested);
        if (r == -3) return -3;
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
    const int64_t r = recv_full(sock, head, 1, deadline, stop_requested);
    if (r == -3) return -3;
    if (r <= 0) {
        return r < 0 ? -1 : -2;
    }
    out.opcode = head[0];
    const uint32_t body_len = length - 1;
    out.payload.assign(body_len, 0);
    if (body_len > 0) {
        const int64_t body =
            recv_full(sock, out.payload.data(), body_len, deadline,
                      stop_requested);
        if (body == -3) return -3;
        if (body < static_cast<int64_t>(body_len)) {
            return body < 0 ? -1 : -2;
        }
    }
    return 0;
}

/// 线上 u32「IP 形」值（127.0.0.1 = 0x0100007F）转点分十进制：
/// 字节序即点分序（低字节在前 = 首个点分八位组）
inline std::string ipv4_to_dotted(uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u", v & 0xFFu,
                  (v >> 8) & 0xFFu, (v >> 16) & 0xFFu, (v >> 24) & 0xFFu);
    return std::string(buf);
}

} // namespace wire
} // namespace ed2k
} // namespace protocols
} // namespace falcon
