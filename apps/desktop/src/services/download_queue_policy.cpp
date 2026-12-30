/**
 * @file download_queue_policy.cpp
 * @brief UI-UX-001 download queue selection and recovery policy
 */

#include "download_queue_policy.hpp"

#include <algorithm>
#include <array>

namespace falcon::desktop::queue_policy {
namespace {

const std::array<const char*, 6> kMultiPartSuffixes = {
    ".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".zip.001", ".7z.001",
};

std::string file_suffix(const std::string& filename) {
    for (const char* suffix : kMultiPartSuffixes) {
        const std::string s(suffix);
        if (filename.size() > s.size() &&
            filename.compare(filename.size() - s.size(), s.size(), s) == 0) {
            return s;
        }
    }
    const auto dot = filename.find_last_of('.');
    if (dot == std::string::npos || dot + 1u >= filename.size()) return {};
    return filename.substr(dot);
}

} // namespace

std::vector<std::uint64_t> actionable_ids(const std::vector<Row>& visible,
                                          const std::set<std::uint64_t>& selected,
                                          Action action) {
    std::vector<std::uint64_t> out;
    for (const auto& row : visible) {
        if (!selected.empty() && selected.count(row.id) == 0u) continue;
        const bool eligible =
            (action == Action::Pause &&
             (row.status == RowStatus::Downloading ||
              row.status == RowStatus::Preparing)) ||
            (action == Action::Resume && row.status == RowStatus::Paused) ||
            (action == Action::Retry && row.status == RowStatus::Failed &&
             row.has_source) ||
            (action == Action::Remove && !selected.empty());
        if (eligible) out.push_back(row.id);
    }
    return out;
}

std::map<Action, std::size_t> action_counts(
    const std::vector<Row>& visible,
    const std::set<std::uint64_t>& selected)
{
    std::map<Action, std::size_t> out;
    for (Action action : {Action::Pause, Action::Resume, Action::Retry, Action::Remove}) {
        out[action] = actionable_ids(visible, selected, action).size();
    }
    return out;
}

std::set<std::uint64_t> prune_selection(
    const std::set<std::uint64_t>& selected,
    const std::vector<Row>& visible)
{
    std::set<std::uint64_t> visible_ids;
    for (const auto& row : visible) visible_ids.insert(row.id);
    std::set<std::uint64_t> out;
    for (const auto id : selected) {
        if (visible_ids.count(id) != 0u) out.insert(id);
    }
    return out;
}

std::string failure_summary(const std::string& reason, bool has_checkpoint) {
    if (reason.empty()) return {};
    return reason + (has_checkpoint ? " · 可从断点继续" : " · 可重新下载");
}

std::string compact_label(const std::string& filename,
                          Density density,
                          std::size_t max_chars) {
    if (density != Density::Compact || max_chars == 0u ||
        filename.size() <= max_chars) {
        return filename;
    }
    const std::string suffix = file_suffix(filename);
    if (suffix.size() + 4u > max_chars) {
        return filename.substr(0u, max_chars - 1u) + "\xe2\x80\xa6"; // ellipsis
    }
    const std::size_t head = max_chars - suffix.size() - 1u;
    return filename.substr(0u, head) + "\xe2\x80\xa6" + suffix;
}

bool prefer_compact_layout(int viewport_width,
                           Density density,
                           int compact_threshold_px) {
    return density == Density::Compact || viewport_width < compact_threshold_px;
}

const char* action_name(Action action) {
    switch (action) {
        case Action::Pause: return "pause";
        case Action::Resume: return "resume";
        case Action::Retry: return "retry";
        case Action::Remove: return "remove";
    }
    return "unknown";
}

} // namespace falcon::desktop::queue_policy
