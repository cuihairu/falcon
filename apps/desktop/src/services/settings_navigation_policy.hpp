/**
 * @file settings_navigation_policy.hpp
 * @brief UI-UX-002/004 six-group, sixteen-entry settings index (Qt-free)
 */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace falcon::desktop::settings_navigation_policy {

struct Entry {
    std::string group;           ///< 六个分组之一
    std::string title;           ///< 16 个入口标题之一
    std::string legacy_category; ///< 现有 Qt 设置页分类按钮文本
    std::string anchor;          ///< 页内锚点（版本/更新拆页后区分）
};

/// 规范六组 × 16 入口（与 ui-next 偏好设置索引一致）
const std::vector<Entry>& entries();

/// 规范六组名称（按原型顺序）
const std::vector<std::string>& groups();

/// 按分组或入口标题搜索（大小写不敏感；空串返回全部）
std::vector<Entry> filter(const std::string& query);

/// 直接跳转解析：支持完整「分组 / 入口」、入口名或分组名
bool resolve(const std::string& query, Entry* out = nullptr);

/// 展示用带分组前缀的标签
std::string display_label(const Entry& entry);

/// 索引一致性校验：6 组、16 入口、标题唯一且归属分组合法
bool validate_index(const std::vector<Entry>& candidates = entries());

} // namespace falcon::desktop::settings_navigation_policy
