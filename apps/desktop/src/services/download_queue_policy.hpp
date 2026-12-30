/**
 * @file download_queue_policy.hpp
 * @brief UI-UX-001 Qt-free download queue selection and recovery policy
 *
 * Shared by the table and card views: determines which tasks a batch action
 * actually affects, prunes out-of-scope selections on filter changes, keeps
 * capacity/percent/ETA next to progress while moving source to secondary info,
 * and only suggests resume-from-checkpoint when partial byte evidence exists.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace falcon::desktop::queue_policy {

enum class RowStatus { Preparing, Downloading, Paused, Failed, Completed, Other };
enum class Action { Pause, Resume, Retry, Remove };
enum class Density { Comfortable, Compact };

struct Row {
    std::uint64_t id = 0u;
    RowStatus status = RowStatus::Other;
    std::string filename;
    std::string failure_reason;
    /// Concrete partial-download evidence (0 < downloaded < total on disk).
    bool has_checkpoint = false;
    /// Source is still known/selectable by the user.
    bool has_source = true;
};

/// Visible rows in their display order; selected set holds task IDs.
/// When selected is empty, bulk actions address all visible rows.
std::vector<std::uint64_t> actionable_ids(const std::vector<Row>& visible,
                                          const std::set<std::uint64_t>& selected,
                                          Action action);

/// Counts of actually actionable tasks per batch action.
std::map<Action, std::size_t> action_counts(
    const std::vector<Row>& visible,
    const std::set<std::uint64_t>& selected);

/// Remove IDs that are no longer visible under the active filter.
std::set<std::uint64_t> prune_selection(
    const std::set<std::uint64_t>& selected,
    const std::vector<Row>& visible);

/// Failure text placed near the filename. Resume-from-checkpoint is only
/// suggested when concrete checkpoint evidence is present.
std::string failure_summary(const std::string& reason, bool has_checkpoint);

/// Narrow-window / compact density label preserving the (possibly multi-part)
/// extension and short leading characters instead of truncating the suffix.
std::string compact_label(const std::string& filename,
                          Density density,
                          std::size_t max_chars);

/// True when narrow layout should prefer suffix-preserving compact labels.
bool prefer_compact_layout(int viewport_width,
                           Density density,
                           int compact_threshold_px = 900);

const char* action_name(Action action);

} // namespace falcon::desktop::queue_policy
