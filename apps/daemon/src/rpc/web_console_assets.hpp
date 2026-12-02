#pragma once

/**
 * @file web_console_assets.hpp
 * @brief 内嵌 NAS Web 控制台单页（todo NAS-010）
 *
 * GET /web 返回该页面：vanilla JS + fetch，经同端口 JSON-RPC（aria2 兼容）
 * 完成 token 认证、任务查看/添加/暂停/继续/移除。页面壳不含任何密钥，
 * 认证完全走既有 RPC token 闸门（与 AriaNg 同一约定）。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include <string>

namespace falcon::daemon::rpc {

/// 内嵌控制台 HTML（单文件，无外部依赖）
std::string web_console_html();

} // namespace falcon::daemon::rpc
