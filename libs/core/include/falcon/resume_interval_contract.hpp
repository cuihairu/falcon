#pragma once

#include <falcon/types.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace falcon {

/// Half-open byte interval [begin, end) on a single download resource.
struct ByteInterval {
    Bytes begin = 0;
    Bytes end = 0;

    [[nodiscard]] Bytes size() const noexcept {
        return end >= begin ? end - begin : 0;
    }
};

inline bool operator==(const ByteInterval& a, const ByteInterval& b) noexcept {
    return a.begin == b.begin && a.end == b.end;
}

/// Clip intervals to [0, cap), drop empty, sort by offset, and merge
/// overlapping or adjacent intervals into a canonical non-overlapping list.
inline std::vector<ByteInterval> merge_byte_intervals(
    std::vector<ByteInterval> input, Bytes cap) {
    std::vector<ByteInterval> out;
    out.reserve(input.size());
    for (const auto& iv : input) {
        const Bytes b = std::min(iv.begin, cap);
        const Bytes e = std::min(iv.end, cap);
        if (e > b) out.push_back({b, e});
    }
    std::sort(out.begin(), out.end(), [](const ByteInterval& a, const ByteInterval& b) {
        return a.begin < b.begin || (a.begin == b.begin && a.end < b.end);
    });
    std::vector<ByteInterval> merged;
    for (const auto& iv : out) {
        if (merged.empty() || iv.begin > merged.back().end) {
            merged.push_back(iv);
        } else if (iv.end > merged.back().end) {
            merged.back().end = iv.end;
        }
    }
    return merged;
}

/// Subtract sorted, non-overlapping intervals in `minus` from `base`
/// (both must be canonical outputs of merge_byte_intervals).
inline std::vector<ByteInterval> subtract_byte_intervals(
    const std::vector<ByteInterval>& base,
    const std::vector<ByteInterval>& minus) {
    std::vector<ByteInterval> out;
    for (const auto& b : base) {
        Bytes cursor = b.begin;
        for (const auto& m : minus) {
            if (m.end <= cursor) continue;
            if (m.begin >= b.end) break;
            if (m.begin > cursor) {
                out.push_back({cursor, std::min(m.begin, b.end)});
            }
            cursor = std::max(cursor, m.end);
            if (cursor >= b.end) break;
        }
        if (cursor < b.end) out.push_back({cursor, b.end});
    }
    return out;
}  // GCOVR_EXCL_LINE

/// Result of the shared single-source / multi-source resume contract.
/// `verified`, `written_only`, and `missing` are pairwise disjoint, sorted,
/// and their concatenation is exactly [0, total_size) when version_valid is true
/// (or [0,total_size) entirely inside `missing` when version changed).
struct ResumeIntervalPlan {
    bool version_valid = true;
    std::vector<ByteInterval> verified;      ///< Verified (digest/hash verified) intervals
    std::vector<ByteInterval> written_only;  ///< Written but unverified intervals (excluding verified)
    std::vector<ByteInterval> missing;       ///< Missing intervals = full minus (verified U written_only)

    [[nodiscard]] Bytes sum(const std::vector<ByteInterval>& list) const {
        Bytes total = 0;
        for (const auto& iv : list) total += iv.size();
        return total;
    }
    [[nodiscard]] Bytes verified_bytes() const { return sum(verified); }
    [[nodiscard]] Bytes written_only_bytes() const { return sum(written_only); }
    [[nodiscard]] Bytes resumable_bytes() const {
        return verified_bytes() + written_only_bytes();
    }
    [[nodiscard]] Bytes missing_bytes() const { return sum(missing); }

    /// Complement of verified intervals: bytes that must be fetched when only
    /// verified ranges are trusted (or also pre-existing written_only bytes that
    /// are intentionally not re-fetched in written-trusting mode).
    [[nodiscard]] std::vector<ByteInterval> unverified_intervals(
        Bytes total_size) const {
        const std::vector<ByteInterval> all =
            total_size > 0 ? std::vector<ByteInterval>{{0, total_size}}
                           : std::vector<ByteInterval>{};
        return subtract_byte_intervals(all, verified);
    }
};

/// Shared resume reconciliation contract used by both single-source segments
/// and multi-source shard bitmaps:
/// 1. Version binding: if expected_version is non-empty and differs from
///    recorded_version, all prior intervals are discarded.
/// 2. Truncation: nothing past min(total_size, file_size_on_disk) is credited.
/// 3. Idempotence: duplicates, overlaps, and arbitrary order are normalized.
/// 4. Separation: verified bytes are kept distinct from written-but-unverified
///    bytes, and `missing` excludes both.
inline ResumeIntervalPlan reconcile_resume_intervals(
    Bytes total_size, Bytes file_size_on_disk,
    const std::string& expected_version, const std::string& recorded_version,
    const std::vector<ByteInterval>& written,
    const std::vector<ByteInterval>& verified) {
    ResumeIntervalPlan plan;
    if (total_size == 0) return plan;
    const std::vector<ByteInterval> full{{0, total_size}};
    const bool has_expected = !expected_version.empty();
    if (has_expected && expected_version != recorded_version) {
        plan.version_valid = false;
        plan.missing = full;
        return plan;
    }

    const Bytes cap = std::min(total_size, file_size_on_disk);
    plan.verified = merge_byte_intervals(verified, cap);
    const auto written_all = merge_byte_intervals(written, cap);
    plan.written_only = subtract_byte_intervals(written_all, plan.verified);
    auto claimed = plan.verified;
    claimed.insert(claimed.end(), written_all.begin(), written_all.end());
    plan.missing = subtract_byte_intervals(full, merge_byte_intervals(std::move(claimed), total_size));
    return plan;
}

} // namespace falcon
