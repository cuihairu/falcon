/**
 * @file mcp_template_policy.cpp
 * @brief UI-UX-004 MCP template and copy safety policy implementation
 */

#include "mcp_template_policy.hpp"

#include <cctype>

namespace falcon::desktop::mcp_template_policy {
namespace {

bool is_line_number_prefix(const std::string& line)
{
    std::size_t i = 0u;
    while (i < line.size() && std::isdigit(static_cast<unsigned char>(line[i]))) ++i;
    if (i == 0u || i > 4u || i >= line.size()) return false;
    return line[i] == '|' || line[i] == '.';
}

} // namespace

bool has_placeholder(const std::string& text)
{
    for (std::size_t i = 0u; i < text.size(); ++i) {
        if (text[i] != '<') continue;
        for (std::size_t j = i + 1u; j < text.size() && j - i <= 64u; ++j) {
            if (text[j] == '\n' || text[j] == '\r') break;
            if (text[j] == '>') return true;
        }
    }
    return false;
}

std::string template_notice(bool is_template)
{
    return is_template ? "模板 · 含占位符，请替换真实密钥" : "配置预览";
}

bool copy_is_clean(const std::string& copy_text, const std::string& secret)
{
    if (!secret.empty() && copy_text.find(secret) != std::string::npos) return false;
    std::size_t start = 0u;
    while (start <= copy_text.size()) {
        const auto end = copy_text.find('\n', start);
        const auto line = copy_text.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        if (is_line_number_prefix(line)) return false;
        if (end == std::string::npos) break;
        start = end + 1u;
    }
    return true;
}

} // namespace falcon::desktop::mcp_template_policy
