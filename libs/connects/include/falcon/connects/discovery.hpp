/**
 * @file discovery.hpp
 * @brief 设备发现与候选端点管理（DLC-072）
 *
 * 发现只产生候选端点，不自动建立信任。同一设备可有多个端点；重复公告
 * 刷新同一条目的时间戳而非新增条目；过期端点可被清理。发现源以 (设备公钥,
 * 地址) 为键去重，不同发现源对同一地址不会重复。
 */

#pragma once

#include <falcon/connects/identity.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace falcon::connects {

/// 候选端点：某设备在某地址上的一次公告。
struct CandidateEndpoint {
    std::array<std::uint8_t, kIdentityKeyBytes> device_public_key{};
    std::string address;                  ///< host:port 或传输特定地址串
    std::chrono::steady_clock::time_point announced_at{};
};

/// 清理结果统计。
struct PruneResult {
    std::size_t expired_removed = 0;
};

/**
 * 候选端点目录。只管理发现候选，不授予信任，也不建立连接。
 * 线程安全由调用方保证（本类不跨线程共享）。
 */
class CandidateDirectory {
public:
    explicit CandidateDirectory(std::chrono::milliseconds ttl);

    /// 记录一次公告。相同 (设备公钥, 地址) 刷新时间戳；返回 true 表示新增条目。
    bool announce(const std::array<std::uint8_t, kIdentityKeyBytes>& device_public_key,
                  const std::string& address,
                  std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    /// 列出某设备当前未过期的候选端点（按公告时间倒序）。
    std::vector<CandidateEndpoint> candidates_for(
        const std::array<std::uint8_t, kIdentityKeyBytes>& device_public_key,
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;

    /// 移除所有过期条目。
    PruneResult prune(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    std::size_t size() const noexcept { return entries_.size(); }

private:
    struct Entry {
        CandidateEndpoint endpoint;
    };
    std::chrono::milliseconds ttl_;
    std::vector<Entry> entries_;
};

}  // namespace falcon::connects
