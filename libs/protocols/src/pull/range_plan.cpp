#include <falcon/pull/range_plan.hpp>

#include <algorithm>
#include <stdexcept>

namespace falcon::protocols {
namespace {

std::vector<Bytes> fixed_lengths(Bytes total_size, Bytes chunk_size) {
    if (total_size == 0 || chunk_size == 0) {
        throw std::invalid_argument("Fixed ranges require non-zero sizes");
    }
    std::vector<Bytes> lengths;
    const Bytes count = total_size / chunk_size +
                        (total_size % chunk_size == 0 ? 0 : 1);
    if (count > lengths.max_size()) {
        throw std::length_error("Fixed range count exceeds container capacity");
    }
    lengths.reserve(static_cast<std::size_t>(count));
    Bytes remaining = total_size;
    while (remaining > 0) {
        const Bytes length = std::min(remaining, chunk_size);
        lengths.push_back(length);
        remaining -= length;
    }
    return lengths;
}

}  // namespace

RangePlan::RangePlan(Bytes total_size, Bytes chunk_size)
    : RangePlan(total_size, fixed_lengths(total_size, chunk_size)) {}

RangePlan::RangePlan(Bytes total_size, const std::vector<Bytes>& range_lengths)
    : total_size_(total_size) {
    if (total_size == 0 || range_lengths.empty()) {
        throw std::invalid_argument("A range plan requires non-empty content and ranges");
    }

    ranges_.reserve(range_lengths.size());
    progress_.assign(range_lengths.size(), 0);
    Bytes cursor = 0;
    for (std::size_t i = 0; i < range_lengths.size(); ++i) {
        const Bytes length = range_lengths[i];
        if (length == 0 || length > total_size - cursor) {
            throw std::invalid_argument("Range lengths exceed or omit file bytes");
        }
        const Bytes end = cursor + length;
        ranges_.push_back(PlannedRange{i, cursor, end});
        cursor = end;
    }
    if (cursor != total_size) {
        throw std::invalid_argument("Range plan does not cover the complete file");
    }
}

Bytes RangePlan::set_progress(std::size_t range_index, Bytes received_bytes) {
    std::lock_guard<std::mutex> lock(progress_mutex_);
    if (range_index >= ranges_.size()) {
        throw std::out_of_range("Range progress index is outside the plan");
    }
    progress_[range_index] =
        std::min(received_bytes, ranges_[range_index].size());
    Bytes total = 0;
    for (const Bytes value : progress_) total += value;
    return std::min(total, total_size_);
}

Bytes RangePlan::effective_progress() const {
    std::lock_guard<std::mutex> lock(progress_mutex_);
    Bytes total = 0;
    for (const Bytes value : progress_) total += value;
    return std::min(total, total_size_);
}

}  // namespace falcon::protocols
