/**
 * @file about_version_policy.hpp
 * @brief UI-UX-004 about/version copy contract (Qt-free)
 */

#pragma once

#include <string>

namespace falcon::desktop::about_version_policy {

struct VersionInfo {
    std::string desktop_version;
    std::string build_version;
    std::string build_date = "未知";
    std::string build_commit = "未知";
    std::string platform;
    std::string core_version;
    std::string qt_compiled_version;
    std::string qt_runtime_version;
    std::string license = "Falcon: Apache License 2.0";
    std::string timezone;
};

/// 生成「复制版本信息」文本：保留构建信息与时区，不含目录、设备标识或凭据。
std::string format_version_info(const VersionInfo& info);

/// 隐私守卫：拒绝含绝对路径、凭据键或设备标识的复制文本。
bool is_safe_version_text(const std::string& text);

} // namespace falcon::desktop::about_version_policy
