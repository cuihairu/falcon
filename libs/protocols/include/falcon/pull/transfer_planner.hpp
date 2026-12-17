#pragma once

#include <cstddef>
#include <cstdint>

namespace falcon::protocols {

/// Inputs that determine the HTTP data-plane execution path. Source count is
/// the de-duplicated candidate pool size, including the original task URL.
struct TransferPlanInput {
    bool multi_source_enabled = false;
    bool length_known = false;
    bool supports_ranges = false;
    bool has_sha256 = false;
    std::size_t source_count = 1;
    bool resume_enabled = true;
    std::uint64_t total_size = 0;
    std::uint64_t min_segment_size = 0;
    std::size_t max_connections = 1;
    std::uint64_t shard_size = 8 * 1024 * 1024;
};

enum class TransferExecution {
    SingleStream,
    SingleSourceRanges,
    MultiSourcePickOne,
    MultiSourceShards,
};

enum class TransferPlanReason {
    MultiSourceDisabled,
    UnknownLength,
    RangeUnsupported,
    DigestUnavailable,
    InsufficientSources,
    BelowShardThreshold,
    ShardThresholdMet,
    ResumeDisabled,
    SingleConnection,
    BelowSegmentThreshold,
};

struct TransferPlan {
    TransferExecution execution = TransferExecution::SingleStream;
    TransferPlanReason reason = TransferPlanReason::MultiSourceDisabled;
};

/// Pure HTTP transfer-path decision. It performs no I/O and has no mutable
/// state, so the decision table can be tested without sockets or a task.
class TransferPlanner {
public:
    static TransferPlan plan(const TransferPlanInput& input) noexcept;
};

}  // namespace falcon::protocols
