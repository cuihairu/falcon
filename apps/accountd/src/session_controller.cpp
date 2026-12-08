/**
 * @file session_controller.cpp
 * @brief 会话面实现：refresh 旋转链 / 会话列表 / 踢除
 *
 * 旋转形态：每次刷新插新行（rotated_from → 旧行）并消费旧行
 * （revoked_at）。重放检测 = 呈现「已被合法旋转消费」的 token——
 * 按旋转链后继行存在判定，命中即撤销该用户全会话（失窃检测，§3.2）。
 * 被踢/注销的 token 呈现只回 unauthorized，不触发连锁撤销（否则踢除
 * 动作本身会被放大成全端下线）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "session_controller.hpp"

#include "auth_guard.hpp"
#include "crypto_util.hpp"
#include "http_util.hpp"
#include "service_context.hpp"

#include <nlohmann/json.hpp>

namespace falcon::accountd {

namespace {

using nlohmann::json;

/// 统一 401（refresh / 鉴权失败共用码面 unauthorized）
drogon::HttpResponsePtr unauthorized()
{
    return error_response(drogon::k401Unauthorized, "unauthorized",
                          "invalid or expired session");
}

} // namespace

void SessionController::refresh(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    const AccountdConfig& cfg = ctx.config;
    const std::int64_t now = ctx.clock->now_s();

    const auto body = parse_json_body(req);
    const std::string refresh_token =
        body.has_value() && body->contains("refresh_token") &&
                (*body)["refresh_token"].is_string()
            ? (*body)["refresh_token"].get<std::string>()
            : std::string();
    if (refresh_token.empty() || refresh_token.size() > 256) {
        callback(unauthorized());
        return;
    }

    const std::string hash = sha256_hex(refresh_token);
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, user_id, revoked_at, expires_at FROM sessions"
        " WHERE refresh_hash = $1 LIMIT 1",
        hash);
    if (rows.empty()) {
        callback(unauthorized());
        return;
    }
    const auto& s = rows[0];
    const std::int64_t session_id = s["id"].as<std::int64_t>();
    const std::int64_t user_id = s["user_id"].as<std::int64_t>();

    if (!s["revoked_at"].isNull()) {
        // 已消费的行：有旋转后继 = 曾被合法旋转 → 呈现即失窃信号，
        // 撤销该用户全会话；无后继 = 被踢/注销 → 只回 unauthorized
        const auto successor = ctx.db->execSqlSync(
            "SELECT id FROM sessions WHERE rotated_from = $1 LIMIT 1",
            session_id);
        if (!successor.empty()) {
            ctx.db->execSqlSync(
                "UPDATE sessions SET revoked_at = $1 WHERE user_id = $2"
                " AND revoked_at IS NULL",
                now, user_id);
        }
        callback(unauthorized());
        return;
    }
    if (s["expires_at"].as<std::int64_t>() <= now) {
        callback(unauthorized());
        return;
    }

    // 旋转：旧行消费 + 新行（expires 继承绝对寿命帽——连续刷新不续期，
    // 30 天必回头重登；§2「refresh 绝对寿命 30 天」的字面读法）
    const std::int64_t expires_at = s["expires_at"].as<std::int64_t>();
    const std::string new_refresh = random_token_base64url(32);
    ctx.db->execSqlSync(
        "UPDATE sessions SET revoked_at = $1, last_seen_at = $1 WHERE id = $2",
        now, session_id);
    const auto new_row = ctx.db->execSqlSync(
        "INSERT INTO sessions (user_id, refresh_hash, user_agent, ip,"
        " created_at, last_seen_at, expires_at, rotated_from)"
        " VALUES ($1, $2, $3, $4, $5, $6, $7, $8) RETURNING id",
        user_id, sha256_hex(new_refresh), req->getHeader("User-Agent"),
        client_ip_of(req), now, now, expires_at, session_id);
    const std::int64_t new_session_id = new_row[0]["id"].as<std::int64_t>();

    // access 仍按新签发走完整 15 min 窗；sid 指向新行（旧行已消费——
    // 否则新 access 首个请求就被守卫判死）
    JwtClaims claims;
    claims.user_id = user_id;
    claims.falcon_id = "";  // refresh 契约不含 user 对象；fid 从用户行补
    claims.session_id = new_session_id;
    const auto user = ctx.db->execSqlSync(
        "SELECT falcon_id FROM users WHERE id = $1 LIMIT 1", user_id);
    if (!user.empty()) {
        claims.falcon_id = user[0]["falcon_id"].as<std::string>();
    }
    claims.issued_at = now;
    claims.expires_at = now + cfg.access_ttl_s;
    claims.jti = random_token_base64url(12);

    json out = {{"access_token", ctx.jwt->issue(claims)},
                {"expires_in", cfg.access_ttl_s},
                {"refresh_token", new_refresh}};
    callback(json_response(drogon::k200OK, out));
}

void SessionController::list_sessions(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    drogon::HttpResponsePtr err;
    const auto auth = authenticate_request(ctx, req, err);
    if (!auth) {
        callback(err);
        return;
    }

    // A11 消费面：列表只出活会话；current 标 = 本请求的 sid
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, device_id, created_at, last_seen_at FROM sessions"
        " WHERE user_id = $1 AND revoked_at IS NULL AND"
        " expires_at > $2 ORDER BY id",
        auth->user_id, ctx.clock->now_s());

    json list = json::array();
    for (const auto& r : rows) {
        json item = {{"id", r["id"].as<std::int64_t>()},
                     {"created_at", r["created_at"].as<std::int64_t>()},
                     {"last_seen_at", r["last_seen_at"].as<std::int64_t>()},
                     {"current", r["id"].as<std::int64_t>() == auth->session_id},
                     {"device", nullptr}};  // 设备绑定 M2 接入
        list.push_back(item);
    }
    callback(json_response(drogon::k200OK, json{{"sessions", list}}));
}

void SessionController::kick_session(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback,
    std::int64_t id)
{
    ServiceContext& ctx = service_context();
    drogon::HttpResponsePtr err;
    const auto auth = authenticate_request(ctx, req, err);
    if (!auth) {
        callback(err);
        return;
    }

    // 只能踢本用户的会话；不存在/他人/已踢一律 not_found（泛化口径）
    const auto rows = ctx.db->execSqlSync(
        "SELECT id FROM sessions WHERE id = $1 AND user_id = $2 AND"
        " revoked_at IS NULL LIMIT 1",
        id, auth->user_id);
    if (rows.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "session not found"));
        return;
    }
    ctx.db->execSqlSync("UPDATE sessions SET revoked_at = $1 WHERE id = $2",
                     ctx.clock->now_s(), id);
    callback(no_content_response());
}

} // namespace falcon::accountd
