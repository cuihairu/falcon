/**
 * @file ed2k_server_client.hpp
 * @brief eD2K 服务器查源客户端（登录 → IdChange → GetSources →
 *        FoundFileSources，ED2K-004）
 *
 * 面向 eD2K 服务器端口（经典 4661）的 TCP 查源：连接 → OP_LOGINREQUEST
 * （aMule CServerConnect::SendLoginRequest 形制：user hash + id + 本端
 * 端口 + 4 标签）→ 收 OP_IDCHANGE 拿客户端 id（id=0 = 服务器拒登）→
 * OP_GETSOURCES（文件哈希 + u32 文件大小，lugdunum 17.3 扩展，老服务器
 * 忽略多出的 4 字节）→ 收 OP_FOUNDSOURCES（哈希 + u8 计数 + {id,port}
 * 序列；低 id < 16777216 的源需服务器中转回调，本端明文直连不做低 id
 * 回调，丢弃并计数）。
 *
 * 线格式与帧底座同 peer 客户端（ed2k_wire.hpp；长度含操作码、多字节
 * 小端）。不广告 zlib（服务器若回 0x33 压缩应答本端解析不了，未广告
 * 则合规服务器不会发）；不做协议混淆（crypt 旗标全 0）。
 *
 * 服务器地址来源：链接未嵌源地址时经进程级服务器表
 *（ed2k_set_server_list / ed2k_server_list）逐台查源——daemon/桌面按
 * 配置注入；表空时报「无服务器可查」。
 *
 * @author Falcon Team
 * @date 2026-12-06
 */

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace falcon {
namespace protocols {
namespace ed2k {

/// 单台服务器查源结果（ok=false 时 error 给出阶段化原因）
struct Ed2kServerQueryResult {
    bool ok = false;
    std::string error;
    /// 发现的源，形如 "ip:port"（可直接入 ED2KFileInfo::sources）
    std::vector<std::string> sources;
    /// 低 id 源丢弃个数（本端不做服务器回调中转，见文件头说明）
    unsigned low_id_dropped = 0;
    /// IdChange 分配的客户端 id（0 = 拒登，此时 ok=false）
    uint32_t assigned_id = 0;
    /// OP_SERVERSTATUS 报告的在线人数/文件数（未收到则 0）
    uint32_t server_users = 0;
    uint32_t server_files = 0;
};

struct Ed2kServerClientConfig {
    std::chrono::milliseconds connect_timeout{5000};
    /// 单包读超时（每收到任意包重置）
    std::chrono::milliseconds io_timeout{15000};
    /// GetSources 后等 FoundSources 的总窗（服务器无源常不应答）
    std::chrono::milliseconds sources_wait{10000};
    /// 本端登录自报名字/端口
    std::string client_name{"Falcon"};
    uint16_t client_port{4662};
    /// 单台服务器返回的源个数上限
    unsigned max_sources{64};
    /// Additional stop source used by TransferSession adapters.
    std::function<bool()> stop_requested;
};

/**
 * @brief 连一台 eD2K 服务器按文件哈希查源
 *
 * @param host 服务器地址（IPv4 点分或可解析主机名）
 * @param port 服务器 TCP 端口（经典 4661）
 * @param file_hash 文件 eD2K MD4（16 字节）
 * @param file_size 文件字节数（1..4GB-2，经典 32 位形制）
 * @param config 连接/超时/自报参数
 * @param cancel_flag 外部取消位（可为空；置真后尽快中止）
 * @return 查源结果；ok=false 时 sources 为空且 error 说明阶段
 */
Ed2kServerQueryResult ed2k_find_sources(
    const std::string& host, uint16_t port,
    const std::array<uint8_t, 16>& file_hash, uint64_t file_size,
    const Ed2kServerClientConfig& config = {},
    const std::atomic<bool>* cancel_flag = nullptr);

/// 进程级默认服务器表（"host:port" 列表；线程安全）
void ed2k_set_server_list(std::vector<std::string> servers);

/// 读取进程级默认服务器表（线程安全）
std::vector<std::string> ed2k_server_list();

} // namespace ed2k
} // namespace protocols
} // namespace falcon
