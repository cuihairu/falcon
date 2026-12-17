#pragma once

#include <falcon/types.hpp>

#include <cstddef>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace falcon::protocols {

/// One immutable half-open byte range in a file transfer plan.
struct PlannedRange {
    std::size_t index = 0;
    Bytes begin = 0;
    Bytes end = 0;

    [[nodiscard]] Bytes size() const noexcept { return end - begin; }
};

/// Exact, ordered partition of a known file length. The plan is shared by
/// range-based transfer paths; incoming completions may arrive in any order.
class RangePlan {
public:
    /// Build an exact contiguous partition from per-range lengths. Invalid,
    /// empty, overflowing, overlapping-by-construction, or incomplete plans
    /// throw std::invalid_argument.
    RangePlan(Bytes total_size, const std::vector<Bytes>& range_lengths);

    /// Build fixed-size ranges with a final short tail when needed.
    RangePlan(Bytes total_size, Bytes chunk_size);

    [[nodiscard]] Bytes total_size() const noexcept { return total_size_; }
    [[nodiscard]] const std::vector<PlannedRange>& ranges() const noexcept {
        return ranges_;
    }

    /// Set the current byte count for one range. Values are clamped to that
    /// range's length and updates are idempotent, so duplicate progress events
    /// cannot push effective progress beyond the file length.
    Bytes set_progress(std::size_t range_index, Bytes received_bytes);
    [[nodiscard]] Bytes effective_progress() const;

private:
    Bytes total_size_ = 0;
    std::vector<PlannedRange> ranges_;
    std::vector<Bytes> progress_;
    mutable std::mutex progress_mutex_;
};

}  // namespace falcon::protocols
