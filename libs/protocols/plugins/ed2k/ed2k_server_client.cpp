/**
 * @file ed2k_server_client.cpp
 * @brief eD2K 服务器查源客户端实现（ED2K-004）
 *
 * 帧形制全部对 aMule 源码钉死（本地对照 amule-project/amule@6a11056）：
 * - 登录 OP_LOGINREQUEST(0x01)：hash16 + u32 客户端 id(未登录=0) +
 *   u16 本端端口 + u32 标签数(4) + CT_Name 字符串 / CT_VERSION u32
 *   (0x3C) / CT_SERVER_FLAGS u32 / CT_EMULE_VERSION u32
 *   （src/ServerConnect.cpp SendLoginRequest、tags/ClientTags.h、
 *   SafeFile.cpp WriteTag——数值名标签 = u16(1)+u8 名 id）
 * - OP_IDCHANGE(0x40)：u32 新 id；0 = 拒登（aMule 直接断开）
 * - OP_GETSOURCES(0x19)：hash16 + u32 文件大小
 *   （src/DownloadQueue.cpp，lugdunum 17.3 扩展；老服务器忽略尾 4 字节）
 * - OP_FOUNDSOURCES(0x42)：hash16 + u8 计数 + {u32 id, u16 port}*
 *   （src/ServerSocket.cpp → CPartFile::AddSources；低 id
 *   < HIGHEST_LOWID_ED2K_KAD(16777216) 需服务器回调中转）
 * - CT_SERVER_FLAGS 只广告 NEWTAGS|UNICODE|LARGEFILES（0x0118）：不广告
 *   zlib（本端不解压 0x33 压缩应答）、不广告 auxport/混淆
 *
 * @author Falcon Team
 * @date 2026-12-06
 */

#include "ed2k_server_client.hpp"

#include "ed2k_wire.hpp"

#include <algorithm>
#include <mutex>
#include <random>
#include <stdexcept>

namespace falcon {
namespace protocols {
namespace ed2k {

namespace {

using wire::ByteReader;
using wire::ByteWriter;
using wire::Packet;
using wire::SocketHandle;
using wire::connect_with_timeout;
using wire::ipv4_to_dotted;
using wire::protocol_error;
using wire::recv_packet;
using wire::send_ed2k_packet;

bool stop_requested(const std::atomic<bool>* cancel_flag,
                    const Ed2kServerClientConfig& config) {
    return (cancel_flag && cancel_flag->load()) ||
           (config.stop_requested && config.stop_requested());
}

/* eD2K 服务器协议常量（aMule src/include/protocol/ed2k/Client2Server/TCP.h）*/
constexpr uint8_t kOpLoginRequest = 0x01;
constexpr uint8_t kOpGetSources = 0x19;
constexpr uint8_t kOpServerList = 0x32;
constexpr uint8_t kOpServerStatus = 0x34;
constexpr uint8_t kOpServerMessage = 0x38;
constexpr uint8_t kOpIdChange = 0x40;
constexpr uint8_t kOpServerIdent = 0x41;
constexpr uint8_t kOpFoundSources = 0x42;
/// 压缩应答（未广告 zlib 不应出现；出现即报错不猜）
constexpr uint8_t kOpFoundSourcesCompressed = 0x33;
/// 混淆应答（未广告混淆不应出现）
constexpr uint8_t kOpFoundSourcesObfu = 0x44;

constexpr uint8_t kTagName = 0x01;          ///< CT_Name
constexpr uint8_t kTagVersion = 0x11;       ///< CT_VERSION
constexpr uint8_t kTagServerFlags = 0x20;   ///< CT_SERVER_FLAGS
constexpr uint8_t kTagEmuleVersion = 0xFB;  ///< CT_EMULE_VERSION

constexpr uint32_t kServerFlagNewTags = 0x0008;
constexpr uint32_t kServerFlagUnicode = 0x0010;
constexpr uint32_t kServerFlagLargeFiles = 0x0100;

/// aMule NetworkFunctions.h HIGHEST_LOWID_ED2K_KAD
constexpr uint32_t kHighestLowId = 16777216u;

/// 单服务器会话：登录 → IdChange → GetSources → 收 FoundSources
Ed2kServerQueryResult run_server_session(
    const std::string& host, uint16_t port,
    const std::array<uint8_t, 16>& file_hash, uint64_t file_size,
    const Ed2kServerClientConfig& config,
    const std::atomic<bool>* cancel_flag) {
    Ed2kServerQueryResult result;
    SocketHandle sock;
    if (connect_with_timeout(host, port, config.connect_timeout, sock) != 0) {
        result.error = "connect failed: " + host + ":" + std::to_string(port);
        return result;
    }

    try {
        /* 1) 登录（SendLoginRequest 形制，见文件头） */
        ByteWriter login;
        std::array<uint8_t, 16> user_hash{};
        // 每会话随机化（同 peer 客户端 hello：user hash 是对端眼里的
        // 客户端身份，固定哈希重复走查会撞对端残留记录）
        std::random_device device;
        for (auto& byte : user_hash) {
            byte = static_cast<uint8_t>(device() & 0xFFu);
        }
        login.bytes(user_hash.data(), user_hash.size());
        login.u32(0);  // 客户端 id：登录时尚无（aMule GetClientID() 此时 0）
        login.u16(config.client_port);
        login.u32(4);  // 标签数：name / version / server flags / emule ver
        login.string_tag(kTagName, config.client_name);
        login.uint32_tag(kTagVersion, 0x3Cu);  // eDonkey 兼容版本
        login.uint32_tag(kTagServerFlags,
                         kServerFlagNewTags | kServerFlagUnicode |
                             kServerFlagLargeFiles);
        // eMule 系版本形制（SO_EMULE=0，版本 0.60 等价：
        // make_full_ed2k_version(0,60,0) = 60<<10）
        login.uint32_tag(kTagEmuleVersion, (0u << 24) | (60u << 10));
        send_ed2k_packet(sock, kOpLoginRequest, login.data(),
                         config.io_timeout);

        /* 2) 登录回路：等 IdChange，顺路记录 ServerStatus/Message */
        bool logged_in = false;
        while (!logged_in) {
            if (stop_requested(cancel_flag, config)) {
                result.error = "cancelled during login";
                return result;
            }
            Packet pkt;
            const int rc = recv_packet(
                sock, pkt,
                std::chrono::steady_clock::now() + config.io_timeout);
            if (rc == -1) {
                result.error = "login: server did not complete login in time";
                return result;
            }
            if (rc != 0) {
                result.error = "login: connection closed by server";
                return result;
            }
            if (pkt.opcode == kOpIdChange) {
                if (pkt.payload.size() < 4) {
                    throw protocol_error(
                        "id change payload too short (" +
                        std::to_string(pkt.payload.size()) + ")");
                }
                ByteReader rd(pkt.payload.data(), pkt.payload.size());
                result.assigned_id = rd.u32();
                if (result.assigned_id == 0) {
                    // aMule：id 0 = 服务器放弃了高 id 回调验证，直接断开
                    result.error =
                        "server rejected login (no client ID assigned)";
                    return result;
                }
                logged_in = true;
            } else if (pkt.opcode == kOpServerStatus) {
                if (pkt.payload.size() >= 8) {
                    ByteReader rd(pkt.payload.data(), pkt.payload.size());
                    result.server_users = rd.u32();
                    result.server_files = rd.u32();
                }
            }
            // ServerMessage/ServerIdent/ServerList 等信息帧忽略
        }

        /* 3) 查源（GetSources：hash16 + u32 大小） */
        ByteWriter query;
        query.bytes(file_hash.data(), file_hash.size());
        query.u32(static_cast<uint32_t>(file_size));
        send_ed2k_packet(sock, kOpGetSources, query.data(),
                         config.io_timeout);

        /* 4) 收源：窗口内累积各包 FoundSources（大文件源多时服务器
         * 分包发）；收到哈希不符的应答按 aMule 丢弃未知文件应答的
         * 语义继续等本文件的。 */
        const auto window_end =
            std::chrono::steady_clock::now() + config.sources_wait;
        bool answered = false;
        while (wire::ms_until(window_end) > 0) {
            if (stop_requested(cancel_flag, config)) {
                result.error = "cancelled while waiting for sources";
                return result;
            }
            if (result.sources.size() >= config.max_sources) {
                break;
            }
            Packet pkt;
            const int rc = recv_packet(
                sock, pkt,
                std::min(std::chrono::steady_clock::now() + config.io_timeout,
                         window_end));
            if (rc == -1) {
                break;  // 窗口到点 / 单包超时：按窗终判定
            }
            if (rc != 0) {
                // 服务器关连接：已有源则按已有收口，否则明确报错
                if (answered && !result.sources.empty()) {
                    break;
                }
                result.error =
                    "server closed the connection before answering sources";
                return result;
            }
            if (pkt.opcode == kOpFoundSourcesCompressed) {
                // 未广告 zlib，合规服务器不发压缩应答；收到说明对端
                // 无视旗标——报错不猜（解压错误会静默读出垃圾源）
                result.error =
                    "server sent a compressed sources answer (0x33) "
                    "without advertised zlib support";
                return result;
            }
            if (pkt.opcode == kOpFoundSourcesObfu) {
                result.error =
                    "server sent an obfuscated sources answer (0x44) "
                    "we did not negotiate";
                return result;
            }
            if (pkt.opcode == kOpServerStatus) {
                // 状态帧可在登录回路后随时伴生（服务器定期推送）
                if (pkt.payload.size() >= 8) {
                    ByteReader rd(pkt.payload.data(), pkt.payload.size());
                    result.server_users = rd.u32();
                    result.server_files = rd.u32();
                }
                continue;
            }
            if (pkt.opcode != kOpFoundSources) {
                continue;  // ServerMessage 等伴生帧忽略
            }
            ByteReader rd(pkt.payload.data(), pkt.payload.size());
            std::array<uint8_t, 16> answered_hash{};
            rd.hash(answered_hash);
            if (answered_hash != file_hash) {
                continue;  // 其他文件的应答（未知文件语义）忽略
            }
            const uint8_t count = rd.u8();
            for (int i = 0; i < count; ++i) {
                const uint32_t id = rd.u32();
                const uint16_t port = rd.u16();
                if (id == 0 || id < kHighestLowId) {
                    // 低 id 源要经服务器回调中转（本端明文直连不覆盖）
                    ++result.low_id_dropped;
                    continue;
                }
                const std::string source =
                    ipv4_to_dotted(id) + ":" + std::to_string(port);
                if (result.sources.size() >= config.max_sources) {
                    break;
                }
                if (std::find(result.sources.begin(), result.sources.end(),
                              source) == result.sources.end()) {
                    result.sources.push_back(source);
                }
            }
            answered = true;
        }
        result.ok = true;
        return result;
    } catch (const protocol_error& e) {
        result.error = e.what();
        return result;
    } catch (const std::exception& e) {
        result.error = std::string("server session error: ") + e.what();
        return result;
    }
}

} // namespace

Ed2kServerQueryResult ed2k_find_sources(
    const std::string& host, uint16_t port,
    const std::array<uint8_t, 16>& file_hash, uint64_t file_size,
    const Ed2kServerClientConfig& config,
    const std::atomic<bool>* cancel_flag) {
    Ed2kServerQueryResult result;
    if (file_size == 0 || file_size > 0xFFFFFFFEull) {
        result.error =
            "file size out of classic eD2K range (1..4GB-2): " +
            std::to_string(file_size);
        return result;
    }
    if (port == 0) {
        result.error = "bad server port: 0";
        return result;
    }
    return run_server_session(host, port, file_hash, file_size, config,
                              cancel_flag);
}

/* ---- 进程级默认服务器表 ---- */

namespace {

std::mutex g_server_list_mutex;
std::vector<std::string> g_server_list;

} // namespace

void ed2k_set_server_list(std::vector<std::string> servers) {
    std::lock_guard<std::mutex> lock(g_server_list_mutex);
    g_server_list = std::move(servers);
}

std::vector<std::string> ed2k_server_list() {
    std::lock_guard<std::mutex> lock(g_server_list_mutex);
    return g_server_list;
}

} // namespace ed2k
} // namespace protocols
} // namespace falcon
