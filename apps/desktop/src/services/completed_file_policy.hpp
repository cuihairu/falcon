/**
 * @file completed_file_policy.hpp
 * @brief UI-UX-003 completed-file naming and multi-suffix classification (Qt-free)
 */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace falcon::desktop::completed_file_policy {

enum class Kind { Docs, Video, Software, Music, Image, Archive, DiskImage };

/// 末级文件名（同时兼容 `/` 与 `\` 分隔符）。
std::string basename(const std::string& path);

/// 末级父目录名；无父目录时返回空串。
std::string parent_name(const std::string& path);

/// 父目录路径；无父目录时返回 "."。
std::string folder_of(const std::string& path);

/// 同名异目录时补父目录名（`parent/name`），否则只显示末级名称。
/// 完整路径另由 tooltip 与「复制路径」提供。
std::string display_name(const std::string& path,
                         const std::vector<std::string>& all_paths);

/// 按完整文件名（含多段扩展名）判定类型；大小写不敏感。
Kind kind_of(const std::string& filename);

const char* kind_label(Kind kind);

bool is_archive(const std::string& filename);
bool is_disk_image(const std::string& filename);

} // namespace falcon::desktop::completed_file_policy
