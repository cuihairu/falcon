#include <falcon/connects/fetch_recovery.hpp>

#include <algorithm>
#include <limits>
#include <utility>

namespace falcon::connects {
namespace {

bool valid_range(std::uint64_t offset, std::uint64_t length) {
    return length > 0
           && offset <= std::numeric_limits<std::uint64_t>::max() - length;
}

}  // namespace

bool FetchProgressLedger::mark_persisted(
    const std::string& scope_fingerprint, std::uint64_t offset,
    std::uint64_t length) {
    if (!valid_range(offset, length)) return false;

    auto& ranges = ranges_[scope_fingerprint];
    ranges.push_back(FetchRange{offset, length});
    std::sort(ranges.begin(), ranges.end(), [](const FetchRange& a,
                                               const FetchRange& b) {
        return a.offset < b.offset;
    });

    std::vector<FetchRange> merged;
    merged.reserve(ranges.size());
    for (const auto& range : ranges) {
        const auto range_end = range.offset + range.length;
        if (merged.empty()
            || range.offset > merged.back().offset + merged.back().length) {
            merged.push_back(range);
            continue;
        }
        const auto merged_end = merged.back().offset + merged.back().length;
        merged.back().offset = std::min(merged.back().offset, range.offset);
        merged.back().length = std::max(merged_end, range_end)
                               - merged.back().offset;
    }
    ranges = std::move(merged);
    return true;
}

std::vector<FetchRange> FetchProgressLedger::persisted_ranges(
    const std::string& scope_fingerprint) const {
    const auto it = ranges_.find(scope_fingerprint);
    return it == ranges_.end() ? std::vector<FetchRange>{} : it->second;
}

std::vector<FetchRange> FetchProgressLedger::missing_ranges(
    const std::string& scope_fingerprint, std::uint64_t offset,
    std::uint64_t length) const {
    std::vector<FetchRange> out;
    if (!valid_range(offset, length)) return out;

    const auto end = offset + length;
    std::uint64_t cursor = offset;
    for (const auto& range : persisted_ranges(scope_fingerprint)) {
        const auto range_begin = range.offset;
        const auto range_end = range.offset + range.length;
        if (range_end <= cursor || range_begin >= end) continue;
        if (range_begin > cursor) {
            out.push_back(FetchRange{cursor, range_begin - cursor});
        }
        cursor = std::max(cursor, range_end);
        if (cursor >= end) break;
    }
    if (cursor < end) out.push_back(FetchRange{cursor, end - cursor});
    return out;
}  // GCOVR_EXCL_LINE

std::uint64_t FetchProgressLedger::persisted_bytes(
    const std::string& scope_fingerprint) const {
    std::uint64_t total = 0;
    for (const auto& range : persisted_ranges(scope_fingerprint)) {
        total += range.length;
    }
    return total;
}

}  // namespace falcon::connects
