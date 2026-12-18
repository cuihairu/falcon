/**
 * @file ed2k_kad_client.hpp
 * @brief Kademlia 2.0 UDP 查源客户端（引导 → 问候 → 按哈希查源，
 *        ED2K-005）
 *
 * 面向 Kad 节点 UDP 端口（经典 4672）的无连接查源：KADEMLIA2_BOOTSTRAP_REQ
 *（空载荷，aMule CKademliaUDPListener::Bootstrap 形制）→
 * KADEMLIA2_HELLO_REQ（本端 128 位节点 id + TCP 端口 + 协议版本，自报
 * 版本 2 走明文老客户端路径：aMule 对 < 6 的对端不启用 UDP 混淆与
 * sender-key，免 RC4）→ KADEMLIA2_SEARCH_SOURCE_REQ（目标哈希 + 起始
 * 位 0 + u64 文件大小）→ KADEMLIA2_SEARCH_RES（应答节点 id + 目标 +
 * u16 计数 + {源 id, 标签表} 序列；源信息在标签里：0xFF 类型、0xFE IP、
 * 0xFD TCP 端口、0xFC UDP 端口——标签为 Kad 形制 u8 类型 + u16 名长 +
 * 名 + 值）。
 *
 * 线格式钉死自 aMule（amule-project/amule）KademliaUDPListener.cpp /
 * Indexed.cpp / Search.cpp / SafeFile.cpp：UInt128 = 4 个小端 u32 块
 *（块 0 在前 = MD4 字节 12..15 大端序，SetValueBE 逆序装块）；Kad 标签
 * 类型编号与服务器标签不同（UINT8=0x09、UINT64=0x0B）。
 *
 * 引导响应里的联系人表只用于计数/验证节点存活——本端不建路由表（单发
 * 直查：SEARCH_SOURCE_REQ 在 aMule 应答侧不设前置门，无需先入对端
 * 路由表）。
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

/// 单个 Kad 发现的源（ip + TCP 端口可直接入 ED2KFileInfo::sources）
struct Ed2kKadSource {
    std::string ip;
    uint16_t tcp_port = 0;
    /// 源的 Kad UDP 端口（TAG_SOURCEUPORT；0 = 未报）
    uint16_t udp_port = 0;
    /// TAG_SOURCETYPE（1 = 高 id 直连，4 = >4GB 直连，6 = 防火墙内可
    /// 直接回调；3/5 需 buddy 中转，本端不做，丢弃）
    int type = 0;
};

/// 单个 Kad 节点查源结果（ok=false 时 error 给出阶段化原因）
struct Ed2kKadQueryResult {
    bool ok = false;
    std::string error;
    /// 直连源 "ip:port"（可直接入 ED2KFileInfo::sources）
    std::vector<std::string> sources;
    /// 解析到的源明细（与 sources 同序，多出的字段供诊断）
    std::vector<Ed2kKadSource> source_details;
    /// 引导响应携带的联系人个数（0 = 节点路由表空；未收到引导响应则
    /// ok=false）
    unsigned bootstrap_contacts = 0;
    /// 问候/引导响应自报的 Kad 协议版本（0 = 未收到问候响应）
    unsigned responder_version = 0;
    /// SEARCH_RES 解析出的结果条数（未过滤）
    unsigned raw_hits = 0;
    /// 类型 3/5（buddy 中转）等本端不可直连的源丢弃个数
    unsigned unusable_dropped = 0;
};

struct Ed2kKadClientConfig {
    /// 每阶段等待响应的窗（引导/问候共用；超时视为该阶段缺失）
    std::chrono::milliseconds reply_wait{4000};
    /// 查源请求后收集结果的总窗（节点分批 50 条/包应答）
    std::chrono::milliseconds sources_wait{5000};
    /// 本端自报 TCP 端口
    uint16_t client_tcp_port{4662};
    /// 本端自报 Kad 协议版本（< 6 保持明文路径；aMule 拒 < 2）
    uint8_t kad_version{2};
    /// 单节点源个数上限
    unsigned max_sources{64};
    /// Additional stop source used by TransferSession adapters.
    std::function<bool()> stop_requested;
};

/**
 * @brief 向一台 Kad 节点按文件哈希查源（引导 + 问候 + 源搜索）
 *
 * @param host Kad 节点地址（IPv4 点分或可解析主机名）
 * @param port Kad 节点 UDP 端口（经典 4672）
 * @param file_hash 文件 eD2K MD4（16 字节）
 * @param file_size 文件字节数
 * @param config 超时/自报参数
 * @param cancel_flag 外部取消位（可为空；置真后尽快中止）
 * @return 查源结果；ok=false 时 sources 为空且 error 说明阶段
 */
Ed2kKadQueryResult ed2k_kad_find_sources(
    const std::string& host, uint16_t port,
    const std::array<uint8_t, 16>& file_hash, uint64_t file_size,
    const Ed2kKadClientConfig& config = {},
    const std::atomic<bool>* cancel_flag = nullptr);

/// 进程级默认 Kad 节点表（"host:port" 列表，port 为 UDP 端口；线程安全）
void ed2k_set_kad_node_list(std::vector<std::string> nodes);

/// 读取进程级默认 Kad 节点表（线程安全）
std::vector<std::string> ed2k_kad_node_list();

} // namespace ed2k
} // namespace protocols
} // namespace falcon
