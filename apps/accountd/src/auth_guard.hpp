/**
 * @file auth_guard.hpp
 * @brief 鉴权守卫（A11）：Bearer JWT 验证 + 会话行逐请求核对
 *        revoked_at / expires_at——踢除/注销即时生效，access 过期
 *        只作兜底。logout / sessions 两控制器共用
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>

#include <optional>
#include <string>

namespace falcon::accountd {

struct ServiceContext;

struct AuthContext
{
    std::int64_t user_id = 0;
    std::string falcon_id;
    std::int64_t session_id = 0;
};

/// 鉴权通过返回 context；失败返回 nullopt 并填 err（调用方回调 err）
std::optional<AuthContext> authenticate_request(ServiceContext& ctx,
                                                const drogon::HttpRequestPtr& req,
                                                drogon::HttpResponsePtr& err);

} // namespace falcon::accountd
