/**
 * @file fetch_recovery.hpp
 * @brief 目标节点重启后的代取恢复范围（DLC-093）
 *
 * 记录已持久化的区间并按范围指纹归并。权威实例重启后只应对未持久化区间
 * 重新派发租约，而不是重取整个目标范围。
 */

#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon::connects {

struct FetchRange {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
};

/**
 * @brief 进程内持久化区间账本（非线程安全）。真实磁盘持久化由调用方在
 * mark_persisted 的 sink 中完成，本类只负责区间归并和缺口计算。
 */
class FetchProgressLedger {
public:
    bool mark_persisted(const std::string& scope_fingerprint,
                        std::uint64_t offset,
                        std::uint64_t length);

    std::vector<FetchRange> persisted_ranges(
        const std::string& scope_fingerprint) const;

    /// 返回 [offset, offset+length) 中尚未持久化的区间。
    std::vector<FetchRange> missing_ranges(
        const std::string& scope_fingerprint,
        std::uint64_t offset,
        std::uint64_t length) const;

    std::uint64_t persisted_bytes(
        const std::string& scope_fingerprint) const;

private:
    std::unordered_map<std::string, std::vector<FetchRange>> ranges_;
};

}  // namespace falcon::connects
