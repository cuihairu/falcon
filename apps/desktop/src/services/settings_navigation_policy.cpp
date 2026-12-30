/**
 * @file settings_navigation_policy.cpp
 * @brief UI-UX-004 settings index implementation
 */

#include "settings_navigation_policy.hpp"

#include <algorithm>
#include <cctype>
#include <set>

namespace falcon::desktop::settings_navigation_policy {
namespace {

std::string lower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

bool contains_ci(const std::string& haystack, const std::string& needle)
{
    return lower(haystack).find(lower(needle)) != std::string::npos;
}

} // namespace

const std::vector<std::string>& groups()
{
    static const std::vector<std::string> kGroups{
        "个性化", "下载与传输", "文件管理", "资源发现", "系统集成", "应用"};
    return kGroups;
}

const std::vector<Entry>& entries()
{
    static const std::vector<Entry> kEntries{
        {"个性化", "外观", "外观", "appearance"},
        {"个性化", "常规", "常规", "general"},
        {"个性化", "悬浮速度窗", "悬浮速度窗", "float-window"},
        {"下载与传输", "下载", "下载", "download"},
        {"下载与传输", "上传与做种", "上传与做种", "seeding"},
        {"下载与传输", "网络连接", "网络连接", "network"},
        {"文件管理", "存储", "存储", "storage"},
        {"文件管理", "播放", "播放", "playback"},
        {"资源发现", "资源站", "资源站", "resource-sites"},
        {"资源发现", "浏览器与剪贴板", "浏览器与剪贴板", "browser-clipboard"},
        {"系统集成", "通知", "通知", "notifications"},
        {"系统集成", "AI 与 MCP", "AI 与 MCP", "ai-mcp"},
        {"系统集成", "功能开关", "功能开关", "feature-flags"},
        {"应用", "高级", "高级", "advanced"},
        {"应用", "软件更新", "软件更新", "software-update"},
        {"应用", "关于 Falcon", "关于 Falcon", "about-falcon"},
    };
    return kEntries;
}

std::vector<Entry> filter(const std::string& query)
{
    if (query.empty()) return entries();
    std::vector<Entry> out;
    for (const auto& entry : entries()) {
        if (contains_ci(entry.group, query) || contains_ci(entry.title, query) ||
            contains_ci(display_label(entry), query)) {
            out.push_back(entry);
        }
    }
    return out;
}

bool resolve(const std::string& query, Entry* out)
{
    const auto normalized = lower(query);
    for (const auto& entry : entries()) {
        if (lower(entry.title) == normalized ||
            lower(display_label(entry)) == normalized) {
            if (out) *out = entry;
            return true;
        }
    }
    return false;
}

std::string display_label(const Entry& entry)
{
    return entry.group + " / " + entry.title;
}

bool validate_index(const std::vector<Entry>& candidates)
{
    if (candidates.size() != 16u || groups().size() != 6u) return false;
    const std::set<std::string> valid_groups(groups().begin(), groups().end());
    std::set<std::string> seen_titles;
    std::set<std::string> seen_anchors;
    for (const auto& entry : candidates) {
        if (!valid_groups.count(entry.group) || entry.title.empty() ||
            entry.legacy_category.empty() || entry.anchor.empty()) {
            return false;
        }
        if (!seen_titles.insert(entry.title).second ||
            !seen_anchors.insert(entry.anchor).second) {
            return false;
        }
    }
    return true;
}

} // namespace falcon::desktop::settings_navigation_policy
