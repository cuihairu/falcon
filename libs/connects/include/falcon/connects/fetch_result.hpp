/**
 * @file fetch_result.hpp
 * @brief 代取结果去重（DLC-092）
 *
 * 助手按区间提交代取结果；同一租约的重复片段被忽略，越界片段被拒绝，
 * 迟到（过期/撤销/已重派）的旧租约不再参与装配。只有覆盖完整有效范围
 * 的一次装配会调用写入 sink，且 commit_count 只增加一次。
 */

#pragma once

#include <falcon/connects/delegation.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>

namespace falcon::connects {

enum class SubmitStatus {
    kOk = 0,
    kInvalidLease,
    kStaleLease,
    kOutOfRange,
    kDuplicate,
    kCommitted,
    kWriteFailed,
};

/**
 * @brief 代取结果装配与一次性提交。非线程安全。
 */
class DelegatedFetchResultCommitter {
public:
    using WriteSink =
        std::function<bool(std::uint64_t offset,
                           const std::vector<std::uint8_t>& bytes)>;
    using PersistSink = WriteSink;

    /// persist 可选：每接受一个片段就记录已持久化进度，用于崩溃恢复。
    DelegatedFetchResultCommitter(DelegatedFetchAuthority& authority,
                                  WriteSink sink,
                                  PersistSink persist = {});

    SubmitStatus submit(const GroupPublicKey& assistant,
                        std::uint64_t lease_id,
                        std::uint64_t offset,
                        const std::vector<std::uint8_t>& chunk);

    /// 用调用方保留的租约副本提交；重启后旧代次租约直接判为陈旧。
    SubmitStatus submit_lease(const FetchLease& lease,
                              const GroupPublicKey& assistant,
                              std::uint64_t offset,
                              const std::vector<std::uint8_t>& chunk);

    std::size_t commit_count() const noexcept { return commit_count_; }

    std::size_t received_bytes(std::uint64_t lease_id) const;

private:
    struct Assembly {
        std::vector<std::uint8_t> data;
        std::vector<bool> received;
        std::size_t count = 0;
        bool committed = false;
    };

    SubmitStatus commit_assembly(Assembly& assembly, std::uint64_t begin);

    DelegatedFetchAuthority& authority_;
    WriteSink sink_;
    PersistSink persist_;
    std::unordered_map<std::uint64_t, Assembly> assemblies_;
    std::size_t commit_count_ = 0;
};

}  // namespace falcon::connects
