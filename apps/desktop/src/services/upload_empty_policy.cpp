/**
 * @file upload_empty_policy.cpp
 * @brief UI-UX-008 upload empty state policy implementation
 */

#include "upload_empty_policy.hpp"

namespace falcon::desktop::upload_empty_policy {
namespace {

bool starts_with(const std::string& text, const std::string& prefix)
{
    return text.size() >= prefix.size() &&
           text.compare(0u, prefix.size(), prefix) == 0;
}

} // namespace

State make_state(bool history, bool filtered)
{
    State state;
    if (filtered) {
        state.kind = EmptyKind::FilteredNoMatch;
        state.title = "没有匹配的资源";
        state.detail = "试试其他筛选条件，或清除筛选查看全部记录。";
        state.show_filters = true;
        return state;
    }
    if (history) {
        state.kind = EmptyKind::HistoryEmpty;
        state.title = "还没有上传记录";
        state.detail = "做种结束后，可以在这里查看上传量和结束原因。";
        state.primary_action = "查看上传任务";
        state.show_primary = true;
        state.show_filters = false;
        return state;
    }
    state.kind = EmptyKind::UploadEmpty;
    state.title = "还没有上传任务";
    state.detail = "下载时向其他节点上传，或从已完成的 BT 文件中选择做种。";
    state.primary_action = "选择文件做种";
    state.secondary_action = "查看上传历史";
    state.show_primary = true;
    state.show_secondary = true;
    state.show_filters = false;
    return state;
}

bool is_bt_seed_candidate(const std::string& url, bool completed,
                          bool has_seed_total_size)
{
    if (!completed) return false;
    return starts_with(url, "magnet:") || starts_with(url, "bt:") ||
           has_seed_total_size;
}

} // namespace falcon::desktop::upload_empty_policy
