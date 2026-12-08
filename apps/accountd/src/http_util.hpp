/**
 * @file http_util.hpp
 * @brief HTTP 面小件：错误统一信封（§3 {"error":{code,message}}）、
 *        JSON 响应、请求体解析
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>

#include <nlohmann/json.hpp>

#include <optional>
#include <string>

namespace falcon::accountd {

/// application/json 响应（nlohmann 序列化，A3）
drogon::HttpResponsePtr json_response(drogon::HttpStatusCode status,
                                      const nlohmann::json& body);

/// 错误统一信封：status + {"error":{"code","message"}}；
/// rate_limited 另附 Retry-After 头
drogon::HttpResponsePtr error_response(drogon::HttpStatusCode status,
                                       const std::string& code,
                                       const std::string& message,
                                       std::int64_t retry_after_s = -1);

/// 空 204 响应（logout / DELETE）
drogon::HttpResponsePtr no_content_response();

/// 解析请求体 JSON；形状不对/超界返回 nullopt（调用方回 invalid_request）
std::optional<nlohmann::json> parse_json_body(
    const drogon::HttpRequestPtr& req);

/// 邮箱应用层归一化（§2：trim + 小写，双方言一致）
std::string normalize_email(const std::string& email);

/// 邮箱形状校验（弱校验：只挡空形/越界/空白；唯一性由 UNIQUE + 验证码
/// 邮件实际投递兜底）
bool is_plausible_email(const std::string& email);

/// Bearer token 提取（无/形不对返回空串）
std::string bearer_token_of(const drogon::HttpRequestPtr& req);

/// 客户端 IP（进程内测试恒 127.0.0.1）
std::string client_ip_of(const drogon::HttpRequestPtr& req);

} // namespace falcon::accountd
