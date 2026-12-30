/**
 * @file mcp_template_policy.hpp
 * @brief UI-UX-004 Qt-free MCP client template and copy safety policy
 */

#pragma once

#include <string>

namespace falcon::desktop::mcp_template_policy {

/// True when the text carries an angle-bracket placeholder such as <你的 RPC 密钥>.
bool has_placeholder(const std::string& text);

/// Short badge shown next to the client config preview.
std::string template_notice(bool is_template);

/// Copy guard: rejects line-number gutters and leaked real secrets.
bool copy_is_clean(const std::string& copy_text, const std::string& secret);

} // namespace falcon::desktop::mcp_template_policy
