/**
 * @file ed2k_peer_client.hpp
 * @brief eD2K peer 下载会话（显式 peer 源的最小闭环：握手/排队/块传输，
 *        ED2K-002）
 *
 * 面向 peer 客户端口（如 aMule TCP 4662）的单源下载：建立 TCP → Hello/
 * HelloAnswer → eMuleInfo 往返（aMule 以此判握手完成，不发后续帧处理
 * 不动）→ FileRequest → HashSetRequest/Answer → StartUploadReq →
 * QueueRank…→ AcceptUploadReq → RequestParts/SendingPart 循环到收齐 →
 * EndOfDownload。
 *
 * 线格式：eD2K 包封 <u8 0xE3><u32 len><u8 opcode><payload>（len = opcode
 * 起的载荷字节数）；eMule 扩展包封 <u8 0xC5><u16 len><u8 opcode><payload>。
 * 全部多字节字段小端。本端明文接入（不发混淆握手，对端 required=0 时
 * 接受），不广告 zlib（SendingPart 不压缩）；偏移用经典 32 位形制
 *（>4GB 文件与 AICH/64 位变体是后续单，这里明确拒绝并报错）。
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

namespace falcon {
namespace protocols {

/// 单次 peer 下载会话结果（ok=false 时 error 给出阶段化原因）
struct Ed2kPeerDownloadResult {
    bool ok = false;
    std::string error;
    uint64_t bytes_received = 0;
    /// 最近一次 QueueRank 名次（0 = 未收到过排队名次）
    uint32_t queue_rank_seen = 0;
    /// HelloAnswer 里对端 CT_Name（诊断用；对端未报则空）
    std::string peer_name;
};

struct Ed2kPeerClientConfig {
    std::chrono::milliseconds connect_timeout{5000};
    /// 单包读超时（每收到任意包重置）
    std::chrono::milliseconds io_timeout{15000};
    /// 从 StartUploadReq 到 AcceptUploadReq 的总等待上限（排队等槽）
    std::chrono::milliseconds slot_wait_timeout{120000};
    /// 本端 Hello 自报名字/端口
    std::string client_name{"Falcon"};
    uint16_t client_port{4662};
    /// 本端用户哈希（16B；全 0 时会话内用固定模式填充——eD2K 只要求
    /// 16 字节在场，本单不做身份安全）
    std::array<uint8_t, 16> user_hash{};
};

/**
 * @brief 从单个显式 eD2K peer 源下载整个文件
 *
 * @param host peer 主机（点分 IPv4 或主机名）
 * @param port peer TCP 端口
 * @param file_hash 文件 eD2K MD4（链接解析产物；本单不做收后验证——
 *        验证面归 ED2K-003）
 * @param file_size 文件字节数（>0，≤ 0xFFFFFFFE）
 * @param sink 落盘回调：offset 起写 len 字节；返回 false 视为本地写失败，
 *        会话中止并报错。回调按协议到达序递送，调用方自行按 offset 定位。
 * @param progress 进度回调（received/total；可为空）
 * @param cancel_flag 外部取消位（可为空；置真后会话尽快中止）
 * @param config 连接/超时/自报参数
 * @return 会话结果（含排队名次与对端自报名）
 */
Ed2kPeerDownloadResult ed2k_download_from_peer(
    const std::string& host, uint16_t port,
    const std::array<uint8_t, 16>& file_hash, uint64_t file_size,
    const std::function<bool(uint64_t offset, const uint8_t* data,
                             size_t len)>& sink,
    const std::function<void(uint64_t received, uint64_t total)>& progress = {},
    const std::atomic<bool>* cancel_flag = nullptr,
    const Ed2kPeerClientConfig& config = {});

} // namespace protocols
} // namespace falcon
