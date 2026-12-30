/**
 * @file upload_empty_policy.hpp
 * @brief UI-UX-008 Qt-free upload empty state and seed candidate policy
 */

#pragma once

#include <string>

namespace falcon::desktop::upload_empty_policy {

enum class EmptyKind { UploadEmpty, HistoryEmpty, FilteredNoMatch };

struct State {
    EmptyKind kind = EmptyKind::UploadEmpty;
    std::string title;
    std::string detail;
    std::string primary_action;
    std::string secondary_action;
    bool show_primary = false;
    bool show_secondary = false;
    bool show_filters = true;
};

/// 区分空队列、空历史与「有数据但筛选无结果」
State make_state(bool history, bool filtered);

/// 已完成 BT 任务可作为做种候选（magnet/bt 链接或带做种尺寸）
bool is_bt_seed_candidate(const std::string& url, bool completed,
                          bool has_seed_total_size);

} // namespace falcon::desktop::upload_empty_policy
