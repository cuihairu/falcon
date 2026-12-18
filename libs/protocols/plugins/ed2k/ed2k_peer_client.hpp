/**
 * @file ed2k_peer_client.hpp
 * @brief eD2K peer 下载会话（显式 peer 源：握手/排队/块传输/分块校验，
 *        ED2K-002/003）
 *
 * 面向 peer 客户端口（如 aMule TCP 4662）的单源下载：建立 TCP → Hello/
 * HelloAnswer → eMuleInfo 往返（aMule 以此判握手完成，不发后续帧处理
 * 不动）→ FileRequest → HashSetRequest/Answer → StartUploadReq →
 * QueueRank…→ AcceptUploadReq → RequestParts/SendingPart 循环到收齐 →
 * EndOfDownload。
 *
 * 校验面（ED2K-003）：单分片文件按文件哈希、多分片文件按哈希集逐分片
 * MD4 流式校验；块完成即比，坏了识别出块号并在新连接上重取该块
 *（重取次数受 max_verify_retries 约束）。全部分块校验通过才置 ok。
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
#include <vector>

namespace falcon {
namespace protocols {

/// aMule Constants.h PARTSIZE：eD2K 分块边界（线形制常量；分块哈希集
/// 与跨进程续传边车 ED2K-007 共用同一分块法）
inline constexpr uint64_t kEd2kPartSize = 9728000;

/// 单次 peer 下载会话结果（ok=false 时 error 给出阶段化原因）
struct Ed2kPeerDownloadResult {
    bool ok = false;
    std::string error;
    /// 线上累计收到的字节（含损坏块重取的重复字节，可超文件大小）
    uint64_t bytes_received = 0;
    /// 最近一次 QueueRank 名次（0 = 未收到过排队名次）
    uint32_t queue_rank_seen = 0;
    /// HelloAnswer 里对端 CT_Name（诊断用；对端未报则空）
    std::string peer_name;
    /// 校验失败后经重取恢复的分块个数（重取仍失败则整体报错）
    unsigned corrupted_blocks_refetched = 0;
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
    /// 本端用户哈希（16B；全 0 时每会话随机填充——对端按 user hash 记
    /// 身份并跨会话留存已传块，固定哈希重复走查会被对端去重丢包）
    std::array<uint8_t, 16> user_hash{};
    /// 分块校验失败后的重取总预算（跨块共享；0 = 只查不重取，损坏即败）
    unsigned max_verify_retries{2};
    /// 跨进程续传（ED2K-007）：会话开始前已校验分块位图（块序号；越界
    /// 条目忽略）。这些块不再请求，直接视为已验——调用方负责保证其数据
    /// 在盘（此前经本回调逐块验过并落盘）
    std::vector<uint32_t> preverified_blocks;
    /// Additional stop source used by TransferSession adapters. A true result
    /// interrupts network waits and is combined with cancel_flag.
    std::function<bool()> stop_requested;
    /// 分块校验通过即回调（块序号；供调用方持久化续传状态，ED2K-007）。
    /// 在会话线程同步调用
    std::function<void(uint32_t)> on_block_verified;
};

/**
 * @brief 从单个显式 eD2K peer 源下载整个文件（分块校验 + 损坏重取）
 *
 * @param host peer 主机（点分 IPv4 或主机名）
 * @param port peer TCP 端口
 * @param file_hash 文件 eD2K MD4（链接解析产物；单分片文件它即校验基线，
 *        多分片文件经对端哈希集核对 md4(concat(块哈希)) == 它）
 * @param file_size 文件字节数（>0，≤ 0xFFFFFFFE）
 * @param sink 落盘回调：offset 起写 len 字节；返回 false 视为本地写失败，
 *        会话中止并报错。回调按协议到达序递送，调用方自行按 offset 定位
 *        （损坏块重取会对同一段 offset 重写，sink 必须可重定位）。
 * @param progress 进度回调（received/total；received 含重取字节，可为空）
 * @param cancel_flag 外部取消位（可为空；置真后会话尽快中止）
 * @param config 连接/超时/自报/重取参数
 * @return 会话结果（含排队名次、对端自报名与重取块数）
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
