/**
 * @file about_version_policy.cpp
 * @brief UI-UX-004 about/version policy implementation
 */

#include "about_version_policy.hpp"

#include <algorithm>
#include <cctype>

namespace falcon::desktop::about_version_policy {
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

std::string value_or_unknown(const std::string& value)
{
    return value.empty() ? "未知" : value;
}

} // namespace

std::string format_version_info(const VersionInfo& info)
{
    return "Falcon 版本信息\n"
           "桌面版本: " + value_or_unknown(info.desktop_version) + "\n"
           "编译版本: " + value_or_unknown(info.build_version) + "\n"
           "编译日期: " + value_or_unknown(info.build_date) + "\n"
           "构建提交: " + value_or_unknown(info.build_commit) + "\n"
           "平台: " + value_or_unknown(info.platform) + "\n"
           "核心: " + value_or_unknown(info.core_version) + "\n"
           "Qt 编译版本: " + value_or_unknown(info.qt_compiled_version) + "\n"
           "Qt 运行库版本: " + value_or_unknown(info.qt_runtime_version) + "\n"
           "开源协议: " + value_or_unknown(info.license) + "\n"
           "时区: " + value_or_unknown(info.timezone);
}

bool is_safe_version_text(const std::string& text)
{
    const auto lowered = lower(text);
    // 禁止暴露本地目录、设备标识或凭据字段
    if (lowered.find(":\\") != std::string::npos ||
        lowered.find("/users/") != std::string::npos ||
        lowered.find("/home/") != std::string::npos ||
        lowered.find("appdata") != std::string::npos ||
        lowered.find("device_id") != std::string::npos ||
        lowered.find("machineid") != std::string::npos ||
        lowered.find("secret") != std::string::npos ||
        lowered.find("password") != std::string::npos ||
        lowered.find("token") != std::string::npos) {
        return false;
    }
    return contains_ci(text, "桌面版本:") && contains_ci(text, "时区:");
}

} // namespace falcon::desktop::about_version_policy
