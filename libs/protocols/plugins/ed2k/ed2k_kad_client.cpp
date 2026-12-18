/**
 * @file ed2k_kad_client.cpp
 * @brief Kademlia 2.0 UDP 查源客户端实现（ED2K-005）
 *
 * 单数据报会话：连侧 UDP connect（内核按对端过滤 datagram）→ 发引导
 * → 发问候 → 收引导/问候响应 → 发源搜索 → 收结果窗。全部明文（自报
 * 协议版本 2，见头文件说明）；不压缩（Kad 包 > 200 字节才走 zlib，
 * 本端发的三包都在线下）。
 *
 * @author Falcon Team
 * @date 2026-12-06
 */

#include "ed2k_kad_client.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>

#include "ed2k_wire.hpp"

namespace falcon {
namespace protocols {
namespace ed2k {
namespace {

using wire::ByteReader;
using wire::ByteWriter;
using wire::protocol_error;
using wire::SocketHandle;

bool stop_requested(const std::atomic<bool>* cancel_flag,
                    const Ed2kKadClientConfig& config) {
    return (cancel_flag && cancel_flag->load()) ||
           (config.stop_requested && config.stop_requested());
}

constexpr uint8_t kProtoKad = 0xE4;  ///< Kad UDP 包封（同 TCP 侧 0xE3 位）

/* Kad2 操作码（aMule src/include/protocol/kad2/Client2Client/UDP.h） */
constexpr uint8_t kKad2BootstrapReq = 0x01;
constexpr uint8_t kKad2BootstrapRes = 0x09;
constexpr uint8_t kKad2HelloReq = 0x11;
constexpr uint8_t kKad2HelloRes = 0x19;
constexpr uint8_t kKad2SearchSourceReq = 0x34;
constexpr uint8_t kKad2SearchRes = 0x3B;
constexpr uint8_t kKad2Ping = 0x60;
constexpr uint8_t kKad2Pong = 0x61;

/// Kad UDP 单包上限（aMule 应答 ≤ 50 结果/包，量级远小于 TCP 侧）
constexpr uint32_t kMaxKadPacketBytes = 64u * 1024;

/* Kad 标签类型编号（aMule src/include/tags/TagTypes.h；注意与服务器
 * 标签编号不同：UINT8=0x09、UINT64=0x0B） */
constexpr uint8_t kTagTypeHash16 = 0x01;
constexpr uint8_t kTagTypeString = 0x02;
constexpr uint8_t kTagTypeUint32 = 0x03;
constexpr uint8_t kTagTypeFloat32 = 0x04;
constexpr uint8_t kTagTypeBlob = 0x07;
constexpr uint8_t kTagTypeUint16 = 0x08;
constexpr uint8_t kTagTypeUint8 = 0x09;
constexpr uint8_t kTagTypeBsob = 0x0A;
constexpr uint8_t kTagTypeUint64 = 0x0B;

/* 源条目标签名 id（aMule src/include/tags/FileTags.h，单字节名） */
constexpr uint8_t kTagFileSize = 0x02;
constexpr uint8_t kTagServerIp = 0xFB;
constexpr uint8_t kTagServerPort = 0xFA;
constexpr uint8_t kTagSourceUport = 0xFC;
constexpr uint8_t kTagSourcePort = 0xFD;
constexpr uint8_t kTagSourceIp = 0xFE;
constexpr uint8_t kTagSourceType = 0xFF;

/// MD4 → Kad 128 位 id 线序（aMule CUInt128::SetValueBE：块 0 = 末 4
/// 字节大端序；WriteUInt128 又按块小端落线——线上 word c =
/// 大端(hash[12-4c..])）
void write_kad_u128(ByteWriter& w, const std::array<uint8_t, 16>& hash) {
    for (int c = 0; c < 4; ++c) {
        const int off = 12 - 4 * c;
        const uint32_t v = (static_cast<uint32_t>(hash[off]) << 24) |
                           (static_cast<uint32_t>(hash[off + 1]) << 16) |
                           (static_cast<uint32_t>(hash[off + 2]) << 8) |
                           static_cast<uint32_t>(hash[off + 3]);
        w.u32(v);
    }
}

std::array<uint8_t, 16> kad_u128_wire_bytes(
    const std::array<uint8_t, 16>& hash) {
    ByteWriter w;
    write_kad_u128(w, hash);
    std::array<uint8_t, 16> out{};
    std::memcpy(out.data(), w.data().data(), out.size());
    return out;
}

struct KadFrame {
    uint8_t opcode = 0;
    std::vector<uint8_t> payload;
};

/* ---- UDP 底座（连接态数据报；ICMP 不可达会在下次 recv 冒错） ---- */

int udp_open(const std::string& host, uint16_t port, SocketHandle& out) {
    static wire::WsaOnce wsa_once;
    (void)wsa_once;

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    addrinfo* list = nullptr;
    const int rc = ::getaddrinfo(host.c_str(),
                                 std::to_string(port).c_str(), &hints, &list);
    if (rc != 0 || list == nullptr) {
        return -1;
    }
    const SocketHandle::Raw fd =
        ::socket(list->ai_family, list->ai_socktype, list->ai_protocol);
    if (fd == SocketHandle::kInvalid) {
        ::freeaddrinfo(list);
        return -1;
    }
    // 连接态数据报：recv 只收本对端（防串包），ICMP 不可达转可读错误
    if (::connect(fd, list->ai_addr,
#ifdef _WIN32
                  static_cast<int>(list->ai_addrlen)
#else
                  list->ai_addrlen
#endif
                  ) != 0) {
        ::freeaddrinfo(list);
        wire::close_raw_socket(fd);
        return -1;
    }
    ::freeaddrinfo(list);
    out.reset(fd);
    return 0;
}

bool udp_send(const SocketHandle& sock, const std::vector<uint8_t>& frame) {
#ifdef _WIN32
    const int n = ::send(sock.raw(),
                         reinterpret_cast<const char*>(frame.data()),
                         static_cast<int>(frame.size()), 0);
#else
    const auto n = ::send(sock.raw(),
                          reinterpret_cast<const char*>(frame.data()),
                          frame.size(), 0);
#endif
    return n == static_cast<decltype(n)>(frame.size());
}

/// 收一个 datagram（select 控时）；返回字节数；-1 = 超时；-2 = 错误
/// （含对端 ICMP 不可达——连接态 UDP 上即「节点不在」）
int udp_recv(const SocketHandle& sock, uint8_t* buf, size_t cap,
             std::chrono::steady_clock::time_point deadline) {
    const int64_t remain = wire::ms_until(deadline);
    if (remain <= 0) {
        return -1;
    }
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(sock.raw(), &rfds);
    timeval tv{};
    tv.tv_sec = static_cast<long>(remain / 1000);
    tv.tv_usec = static_cast<long>((remain % 1000) * 1000);
#ifdef _WIN32
    const int rc = ::select(0, &rfds, nullptr,
#else
    const int rc = ::select(static_cast<int>(sock.raw()) + 1, &rfds, nullptr,
#endif
                            nullptr, &tv);
    if (rc == 0) {
        return -1;
    }
    if (rc < 0) {
        return wire::socket_call_interrupted() ? -1 : -2;
    }
#ifdef _WIN32
    const int n =
        ::recv(sock.raw(), reinterpret_cast<char*>(buf),
               static_cast<int>(cap), 0);
#else
    const ssize_t n =
        ::recv(sock.raw(), reinterpret_cast<char*>(buf), cap, 0);
#endif
    if (n < 0) {
        return wire::socket_call_interrupted() ? -1 : -2;
    }
    return static_cast<int>(n);
}

/* ---- Kad 标签（Kad 形制：u8 类型 + u16 名长 + 名 + 值） ---- */

struct KadTag {
    std::string name;
    uint8_t type = 0;
    uint64_t int_value = 0;
    std::string str_value;
};

bool tag_is(const KadTag& tag, uint8_t one_byte_name) {
    return tag.name.size() == 1 &&
           static_cast<uint8_t>(tag.name[0]) == one_byte_name;
}

KadTag read_kad_tag(ByteReader& r) {
    KadTag tag;
    tag.type = r.u8();
    const uint16_t name_len = r.u16();
    if (name_len > 0) {
        tag.name = r.bytes_str(name_len);
    }
    switch (tag.type) {
        case kTagTypeHash16:
            r.raw(16);
            break;
        case kTagTypeString: {
            const uint16_t vlen = r.u16();
            tag.str_value = r.bytes_str(vlen);
            break;
        }
        case kTagTypeUint32:
            tag.int_value = r.u32();
            break;
        case kTagTypeFloat32:
            r.raw(4);
            break;
        case kTagTypeBlob: {
            const uint32_t blen = r.u32();
            r.raw(blen);
            break;
        }
        case kTagTypeUint16:
            tag.int_value = r.u16();
            break;
        case kTagTypeUint8:
            tag.int_value = r.u8();
            break;
        case kTagTypeBsob: {
            const uint8_t blen = r.u8();
            r.raw(blen);
            break;
        }
        case kTagTypeUint64:
            tag.int_value = r.u64();
            break;
        default:
            // 未知类型无法定长跳过：与服务器标签同判（对端实现截断）
            throw protocol_error("unknown kad tag type " +
                                 std::to_string(tag.type));
    }
    return tag;
}

/// 收一帧；返回 0 = 就绪；1 = 噪声帧（非 0xE4，本端明文会话不认识，
/// 续等）；-1 = 超时；-2 = 错误
int recv_kad_frame(const SocketHandle& sock, KadFrame& out,
                   std::chrono::steady_clock::time_point deadline) {
    uint8_t buf[kMaxKadPacketBytes];
    const int n = udp_recv(sock, buf, sizeof(buf), deadline);
    if (n < 2) {
        return n < 0 ? n : -2;
    }
    if (buf[0] != kProtoKad) {
        return 1;
    }
    out.opcode = buf[1];
    out.payload.assign(buf + 2, buf + n);
    return 0;
}

/* ---- 应答解析 ---- */

void parse_bootstrap_res(const KadFrame& frame, Ed2kKadQueryResult& result) {
    ByteReader r(frame.payload.data(), frame.payload.size());
    r.raw(16);  // 应答节点 KadID（本端不建路由表，不落）
    r.u16();    // 应答节点 TCP 端口
    result.responder_version = r.u8();
    result.bootstrap_contacts = r.u16();
    // 联系人表（25 字节/项）：只计数，条目不落
}

void parse_hello_res(const KadFrame& frame, Ed2kKadQueryResult& result) {
    ByteReader r(frame.payload.data(), frame.payload.size());
    r.raw(16);  // 应答节点 KadID
    r.u16();    // TCP 端口
    result.responder_version = r.u8();
    const uint8_t tag_count = r.u8();
    for (uint8_t i = 0; i < tag_count; ++i) {
        const KadTag tag = read_kad_tag(r);
        (void)tag;  // TAG_SOURCEUPORT 等只关乎应答节点 UDP 口，本端不落
    }
}

void parse_search_res(const KadFrame& frame,
                      const std::array<uint8_t, 16>& expected_target_wire,
                      Ed2kKadQueryResult& result) {
    ByteReader r(frame.payload.data(), frame.payload.size());
    r.raw(16);  // 应答节点 KadID
    std::array<uint8_t, 16> target{};
    r.hash(target);
    if (std::memcmp(target.data(), expected_target_wire.data(), 16) != 0) {
        return;  // 别的目标的结果包（多搜并发），丢弃不计数
    }
    const uint16_t count = r.u16();
    for (uint16_t i = 0; i < count; ++i) {
        r.raw(16);  // 源 id（发布端 client hash，本端按 IP/端口直连不用）
        const uint8_t tag_count = r.u8();
        Ed2kKadSource source;
        bool has_type = false;
        for (uint8_t t = 0; t < tag_count; ++t) {
            const KadTag tag = read_kad_tag(r);
            if (tag_is(tag, kTagSourceType)) {
                source.type = static_cast<int>(tag.int_value);
                has_type = true;
            } else if (tag_is(tag, kTagSourceIp)) {
                source.ip = wire::ipv4_to_dotted(
                    static_cast<uint32_t>(tag.int_value));
            } else if (tag_is(tag, kTagSourcePort)) {
                source.tcp_port =
                    static_cast<uint16_t>(tag.int_value & 0xFFFF);
            } else if (tag_is(tag, kTagSourceUport)) {
                source.udp_port =
                    static_cast<uint16_t>(tag.int_value & 0xFFFF);
            } else if (tag_is(tag, kTagFileSize) || tag_is(tag, kTagServerIp) ||
                       tag_is(tag, kTagServerPort)) {
                // 诊断性标签，不落
            }
        }
        result.raw_hits++;
        // 类型 1/4/6 = 高 id 直连（6 防火墙内可直回调）；3/5 = buddy
        // 中转、2 = 老客户端保留——本端不做中转，丢弃计数
        const bool direct = has_type && (source.type == 1 ||
                                         source.type == 4 ||
                                         source.type == 6);
        if (!direct || source.ip.empty() || source.tcp_port == 0) {
            result.unusable_dropped++;
            continue;
        }
        const std::string key = source.ip + ":" +
                                std::to_string(source.tcp_port);
        if (std::find(result.sources.begin(), result.sources.end(), key) !=
            result.sources.end()) {
            continue;
        }
        if (result.sources.size() >= 64) {
            return;  // 单窗硬上限兜底（config.max_sources 同步截）
        }
        result.sources.push_back(key);
        result.source_details.push_back(source);
    }
}

} // namespace

Ed2kKadQueryResult ed2k_kad_find_sources(
    const std::string& host, uint16_t port,
    const std::array<uint8_t, 16>& file_hash, uint64_t file_size,
    const Ed2kKadClientConfig& config,
    const std::atomic<bool>* cancel_flag) {
    Ed2kKadQueryResult result;

    SocketHandle sock;
    if (udp_open(host, port, sock) != 0) {
        result.error = "cannot open udp socket to kad node " + host + ":" +
                       std::to_string(port);
        return result;
    }

    // 本端 KadID：非零随机（零 id 会被 aMule 视为占位拒绝入表）
    uint8_t self_id[16];
    {
        std::srand(static_cast<unsigned>(std::time(nullptr)) ^
                   static_cast<unsigned>(reinterpret_cast<uintptr_t>(&sock)));
        for (unsigned i = 0; i < sizeof(self_id); ++i) {
            self_id[i] = static_cast<uint8_t>(std::rand() & 0xFF);
        }
        self_id[0] |= 0x01;  // 防全零
    }

    /* 引导请求（aMule Bootstrap：空载荷）+ 问候请求（自报版本 2 走
     * 明文路径）连发；响应可乱序回，按操作码分派 */
    std::vector<uint8_t> boot_frame;
    boot_frame.push_back(kProtoKad);
    boot_frame.push_back(kKad2BootstrapReq);

    ByteWriter hello;
    for (unsigned i = 0; i < 16; ++i) {
        hello.u8(self_id[i]);
    }
    hello.u16(config.client_tcp_port);
    hello.u8(config.kad_version);
    hello.u8(0);  // 标签数（无 TAG_SOURCEUPORT/KADMISCOPTIONS：非 NAT、
                  // 不请求 ACK）
    std::vector<uint8_t> hello_frame;
    hello_frame.push_back(kProtoKad);
    hello_frame.push_back(kKad2HelloReq);
    const std::vector<uint8_t>& hello_payload = hello.data();
    hello_frame.insert(hello_frame.end(), hello_payload.begin(),
                       hello_payload.end());

    if (!udp_send(sock, boot_frame) || !udp_send(sock, hello_frame)) {
        result.error = "cannot send kad bootstrap/hello to " + host + ":" +
                       std::to_string(port);
        return result;
    }

    const auto session_deadline =
        std::chrono::steady_clock::now() + config.reply_wait;
    bool have_bootstrap = false;
    bool have_hello = false;
    while (wire::ms_until(session_deadline) > 0) {
        if (stop_requested(cancel_flag, config)) {
            result.error = "cancelled";
            return result;
        }
        KadFrame frame;
        const int rc = recv_kad_frame(sock, frame, session_deadline);
        if (rc == 1) {
            continue;  // 噪声帧，续等目标响应
        }
        if (rc == -1) {
            break;  // 阶段窗到
        }
        if (rc != 0) {
            result.error =
                "kad node unreachable (" + host + ":" + std::to_string(port) +
                ")";
            return result;
        }
        if (frame.opcode == kKad2BootstrapRes && !have_bootstrap) {
            try {
                parse_bootstrap_res(frame, result);
                have_bootstrap = true;
            } catch (const protocol_error& e) {
                result.error = std::string("bad bootstrap response: ") +
                               e.what();
                return result;
            }
        } else if (frame.opcode == kKad2HelloRes && !have_hello) {
            try {
                parse_hello_res(frame, result);
                have_hello = true;
            } catch (const protocol_error& e) {
                result.error =
                    std::string("bad hello response: ") + e.what();
                return result;
            }
        }
        // 其余（KADEMLIA2_REQ 校验挑战、PING 等）：本端非完整节点，
        // 不应答，继续等目标响应
    }

    if (!have_bootstrap) {
        result.error = "kad node did not answer bootstrap (" + host + ":" +
                       std::to_string(port) + ")";
        return result;
    }

    /* 源搜索（aMule Search.cpp FILE 步：目标 + 起始位 0 + u64 大小） */
    ByteWriter search;
    write_kad_u128(search, file_hash);
    search.u16(0);          // 起始位（结果分页窗）
    search.u64(file_size);
    std::vector<uint8_t> search_frame;
    search_frame.push_back(kProtoKad);
    search_frame.push_back(kKad2SearchSourceReq);
    const std::vector<uint8_t>& search_payload = search.data();
    search_frame.insert(search_frame.end(), search_payload.begin(),
                        search_payload.end());
    if (!udp_send(sock, search_frame)) {
        result.error = "cannot send kad source search";
        return result;
    }

    const auto expected_target = kad_u128_wire_bytes(file_hash);
    const auto collect_deadline =
        std::chrono::steady_clock::now() + config.sources_wait;
    while (wire::ms_until(collect_deadline) > 0) {
        if (stop_requested(cancel_flag, config)) {
            result.error = "cancelled";
            return result;
        }
        if (result.sources.size() >= config.max_sources) {
            break;
        }
        KadFrame frame;
        const int rc = recv_kad_frame(sock, frame, collect_deadline);
        if (rc == 1) {
            continue;  // 噪声帧，续等
        }
        if (rc == -1) {
            break;  // 收集窗到（无源节点常只应答一批即静默）
        }
        if (rc != 0) {
            result.error = "kad node unreachable during search";
            return result;
        }
        if (frame.opcode == kKad2SearchRes) {
            try {
                parse_search_res(frame, expected_target, result);
            } catch (const protocol_error& e) {
                result.error =
                    std::string("bad search response: ") + e.what();
                return result;
            }
        } else if (frame.opcode == kKad2Ping) {
            // 应答节点外部端口探测（仅问协议版本 > 5 的联系人，本端
            // 自报 2 不会收到；保险回 PONG 免节点重试）
            ByteWriter pong;
            for (unsigned i = 0; i < 16; ++i) {
                pong.u8(self_id[i]);
            }
            std::vector<uint8_t> pong_frame;
            pong_frame.push_back(kProtoKad);
            pong_frame.push_back(kKad2Pong);
            const std::vector<uint8_t>& pong_payload = pong.data();
            pong_frame.insert(pong_frame.end(), pong_payload.begin(),
                              pong_payload.end());
            udp_send(sock, pong_frame);
        }
    }

    if (result.sources.size() > config.max_sources) {
        result.sources.resize(config.max_sources);
        result.source_details.resize(config.max_sources);
    }
    result.ok = true;
    return result;
}

/* ---- 进程级 Kad 节点表（同服务器表形制） ---- */

namespace {

std::mutex g_kad_list_mutex;
std::vector<std::string> g_kad_node_list;

} // namespace

void ed2k_set_kad_node_list(std::vector<std::string> nodes) {
    std::lock_guard<std::mutex> lock(g_kad_list_mutex);
    g_kad_node_list = std::move(nodes);
}

std::vector<std::string> ed2k_kad_node_list() {
    std::lock_guard<std::mutex> lock(g_kad_list_mutex);
    return g_kad_node_list;
}

} // namespace ed2k
} // namespace protocols
} // namespace falcon
