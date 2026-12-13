/**
 * @file auth_guard.cpp
 * @brief 鉴权守卫实现
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "auth_guard.hpp"

#include "http_util.hpp"
#include "service_context.hpp"

namespace falcon::accountd {

std::optional<AuthContext> authenticate_request(
    ServiceContext& ctx, const drogon::HttpRequestPtr& req,
    drogon::HttpResponsePtr& err)
{
    const std::string token = bearer_token_of(req);
    if (token.empty()) {
        err = error_response(drogon::k401Unauthorized, "unauthorized",
                             "missing bearer token");
        return std::nullopt;
    }

    JwtClaims claims;
    try {
        claims = ctx.jwt->verify(token, ctx.clock->now_s());
    } catch (const JwtVerifyError& e) {
        if (e.expired) {
            err = error_response(drogon::k401Unauthorized, "token_expired",
                                 "access token expired");
        } else {
            err = error_response(drogon::k401Unauthorized, "unauthorized",
                                 "invalid access token");
        }
        return std::nullopt;
    }

    // A11：每请求查会话行——revoked_at 非空即失效（踢除/注销即时生效）
    const std::int64_t now = ctx.clock->now_s();
    const auto rows = ctx.db->execSqlSync(
        "SELECT user_id, revoked_at, expires_at, last_seen_at"
        " FROM sessions WHERE id = $1",
        claims.session_id);
    bool session_dead = (rows.size() != 1);
    if (!session_dead) {
        const auto& row = rows[0];
        const bool revoked = !row["revoked_at"].isNull();
        const std::int64_t expires = row["expires_at"].as<std::int64_t>();
        session_dead = revoked || expires <= now;
        if (!session_dead &&
            row["user_id"].as<std::int64_t>() != claims.user_id) {
            // token 声称的用户与会话行不一致：同样按未授权处理
            session_dead = true;
        }
        // Presence and session lists use authenticated API activity as a
        // heartbeat. Throttle writes to at most one per session per minute.
        if (!session_dead && row["last_seen_at"].as<std::int64_t>() <= now - 60) {
            ctx.db->execSqlSync(
                "UPDATE sessions SET last_seen_at = $1"
                " WHERE id = $2 AND revoked_at IS NULL AND last_seen_at <= $3",
                now, claims.session_id, now - 60);
        }
    }
    if (session_dead) {
        err = error_response(drogon::k401Unauthorized, "unauthorized",
                             "session no longer valid");
        return std::nullopt;
    }

    AuthContext out;
    out.user_id = claims.user_id;
    out.falcon_id = claims.falcon_id;
    out.session_id = claims.session_id;
    return out;
}

} // namespace falcon::accountd
