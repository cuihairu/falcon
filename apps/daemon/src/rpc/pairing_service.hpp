#pragma once

/**
 * @file pairing_service.hpp
 * @brief NAS Web 端设备配对服务（todo NAS-012）
 *
 * daemon 侧的配对会话状态机 + 已配对设备台账，供 Web 控制台
 * 「发起配对 → 出示配对码 → 对端确认 → 设备入册」流程使用。全部入口
 * 走既有 /jsonrpc token 闸门（falcon.pairStart / falcon.pairStatus /
 * falcon.pairConfirm / falcon.pairCancel / falcon.pairRemoveDevice）。
 *
 * 职责边界（docs/design/device-direct-connection.md §5-§6）：本服务只管
 * 会话与台账这两段「真实状态」——配对码生成/校验、有效期、确认入册、
 * 移除、持久化。SPAKE2 密钥协商与端点身份交换属于 DDC 传输链，落地后
 * 由其对本服务的 confirm 入口驱动（现在对端走 RPC 显式携带配对码）。
 *
 * 线程安全：RPC 工作线程并发调用，全部入口一把互斥。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::daemon::rpc {

/// 已入册的对端设备（持久化于配置目录 falcon-pairing.json）
struct PairedDevice {
    std::string id;         ///< 对端设备标识（对端携带；缺省现场生成）
    std::string name;       ///< 显示名（如「书房笔记本」）
    std::int64_t paired_at = 0;  ///< 入册时刻（epoch 秒）
};

class PairingService {
public:
    /// @param store_path 已配对设备台账文件路径（父目录不存在则创建）
    /// @param session_ttl_seconds 配对会话有效期（秒）
    /// @param now epoch 秒时钟源（测试注入驱动过期路径；缺省系统时钟）
    explicit PairingService(
        std::string store_path,
        int session_ttl_seconds = 300,
        std::function<std::int64_t()> now = {});
    ~PairingService();

    PairingService(const PairingService&) = delete;
    PairingService& operator=(const PairingService&) = delete;

    /// 发起配对：生成新配对码（取代旧会话）。返回
    /// {code, expires_at, ttl_seconds}
    nlohmann::json start_pairing(const nlohmann::json& params);

    /// 配对状态：{session: null | {code, expires_at, remaining_seconds,
    /// state}, devices: [...]}
    nlohmann::json pair_status(const nlohmann::json& params);

    /// 对端确认：params[0]=配对码、params[1]=设备名、params[2]=设备 id
    /// （可空，缺省现场生成）。码不符 / 会话缺失或过期分别报
    /// -32000 清晰错误；成功入册并持久化，重复 id 视为改名更新。
    nlohmann::json confirm_pairing(const nlohmann::json& params);

    /// 取消当前会话（幂等成功）
    nlohmann::json cancel_pairing(const nlohmann::json& params);

    /// 移除已配对设备：params[0]=设备 id；未知 id 报 -32000
    nlohmann::json remove_device(const nlohmann::json& params);

private:
    struct Session {
        std::string code;            ///< FLCN-XXXXX-XXXXX（无歧义字符表）
        std::int64_t created_at = 0;
        std::int64_t expires_at = 0;
        bool confirmed = false;
    };

    /// 会话存在且未过期时返回非空（过期即刻作废，惰性清扫）
    Session* live_session_locked();

    void load();
    void save_locked();

    std::string store_path_;
    int ttl_seconds_;
    std::function<std::int64_t()> now_;
    std::mutex mutex_;
    std::vector<PairedDevice> devices_;
    std::unique_ptr<Session> session_;
};

/// 生成 FLCN-XXXXX-XXXXX 配对码（字符表剔除 0/O/1/I/L 歧义字符）
std::string make_pairing_code();

/// 归一化配对码输入：大写 + 去除非字母数字（容忍小写/漏杠/带空格输入）
std::string normalize_pairing_code(const std::string& input);

} // namespace falcon::daemon::rpc
