/**
 * @file email_change_controller.cpp
 * @brief 换邮箱两步确认实现（§3.1）
 *
 * 阶段一（confirm 只带 old_code）：原邮箱码验过 → 消费 + 向新邮箱发
 * change_email_new 码 → 202 {"sent": true}。
 * 阶段二（confirm 带 old_code + new_code）：新邮箱码验过 → 查占用 →
 * 换绑（falcon_id / 资料 / 设备全不动，F16）→ 200 {falcon_id, email}。
 * 新邮箱被占用 → email_occupied，原绑定保持。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "email_change_controller.hpp"

#include "auth_guard.hpp"
#include "crypto_util.hpp"
#include "http_util.hpp"
#include "service_context.hpp"

#include <nlohmann/json.hpp>

#include <trantor/utils/Logger.h>

namespace falcon::accountd {

namespace {

using nlohmann::json;

std::string field_or(const json& body, const char* key)
{
    return body.contains(key) && body[key].is_string()
               ? body[key].get<std::string>()
               : std::string();
}

} // namespace

void EmailChangeController::request_change(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    const std::int64_t now = ctx.clock->now_s();
    drogon::HttpResponsePtr err;
    const auto auth = authenticate_request(ctx, req, err);
    if (!auth) {
        callback(err);
        return;
    }

    const auto body = parse_json_body(req);
    const std::string new_email = body.has_value()
                                      ? normalize_email(field_or(*body, "new_email"))
                                      : std::string();
    if (!is_plausible_email(new_email)) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "new_email invalid"));
        return;
    }

    const auto user = ctx.db->execSqlSync(
        "SELECT email FROM users WHERE id = $1 LIMIT 1", auth->user_id);
    const std::string old_email = user[0]["email"].as<std::string>();
    if (new_email == old_email) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "new_email equals current email"));
        return;
    }

    // 码走既有验证码限频面（§4：每邮箱 1/60s、5/24h；每 IP 10/h），
    // 键加 chg: 前缀与登录/注册码分流
    RateLimiter& rl = *ctx.rate_limiter;
    std::int64_t retry = -1;
    if (!rl.allow("chg60s:" + old_email, ctx.config.code_per_email_60s, 60)) {
        retry = rl.retry_after_s("chg60s:" + old_email, 60);
    }
    if (!rl.allow("chg24h:" + old_email, ctx.config.code_per_email_24h,
                  86400)) {
        const std::int64_t r =
            rl.retry_after_s("chg24h:" + old_email, 86400);
        if (r > retry) retry = r;
    }
    const std::string ip = client_ip_of(req);
    if (!rl.allow("chgip:" + ip, ctx.config.code_per_ip_1h, 3600)) {
        const std::int64_t r = rl.retry_after_s("chgip:" + ip, 3600);
        if (r > retry) retry = r;
    }
    if (retry >= 0) {
        callback(error_response(drogon::k429TooManyRequests, "rate_limited",
                                "too many code requests", retry + 1));
        return;
    }

    // 进行中记录（新邮箱占用此刻不查——只验过邮箱控制才暴露，§3.1）
    ctx.db->execSqlSync(
        "INSERT INTO email_changes (user_id, target_email, created_at)"
        " VALUES ($1, $2, $3) ON CONFLICT(user_id) DO UPDATE SET"
        " target_email = $4, created_at = $5",
        auth->user_id, new_email, now, new_email, now);

    const std::string code = random_six_digit_code();
    const std::string salt = random_token_base64url(8);
    ctx.db->execSqlSync(
        "INSERT INTO email_verifications (email, purpose, code_hash, salt,"
        " attempts, expires_at, used_at, request_ip, created_at)"
        " VALUES ($1, 'change_email_old', $2, $3, 0, $4, NULL, $5, $6)",
        old_email, sha256_with_salt(salt, code), salt,
        now + ctx.config.code_ttl_s, ip, now);
    try {
        ctx.mail->send({old_email, "Falcon 换邮箱验证码",
                        "有人发起了将您的 Falcon 账号邮箱改为 " + new_email +
                            "。\n验证码：" + code +
                            "\n10 分钟内有效，如非本人操作请忽略本邮件。"});
    } catch (const std::exception& e) {
        LOG_WARN << "mail send failed: " << e.what();
    }
    callback(json_response(drogon::k202Accepted, json{{"sent", true}}));
}

void EmailChangeController::confirm_change(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    const AccountdConfig& cfg = ctx.config;
    const std::int64_t now = ctx.clock->now_s();
    drogon::HttpResponsePtr err;
    const auto auth = authenticate_request(ctx, req, err);
    if (!auth) {
        callback(err);
        return;
    }

    const auto body = parse_json_body(req);
    if (!body) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "body must be a JSON object"));
        return;
    }
    const std::string old_code = field_or(*body, "old_code");
    const std::string new_code = field_or(*body, "new_code");

    const auto pending = ctx.db->execSqlSync(
        "SELECT target_email FROM email_changes WHERE user_id = $1 LIMIT 1",
        auth->user_id);
    if (pending.empty() || old_code.empty()) {
        // 无进行中换绑 / 缺码：与错码同形（不暴露状态）
        callback(error_response(drogon::k400BadRequest, "invalid_code",
                                "verification code invalid"));
        return;
    }
    const std::string new_email =
        pending[0]["target_email"].as<std::string>();

    const auto user = ctx.db->execSqlSync(
        "SELECT email FROM users WHERE id = $1 LIMIT 1", auth->user_id);
    const std::string old_email = user[0]["email"].as<std::string>();

    // 阶段一：原邮箱码验过 → 消费 + 向新邮箱发码
    if (new_code.empty()) {
        const auto rows = ctx.db->execSqlSync(
            "SELECT id, code_hash, salt, attempts, expires_at FROM"
            " email_verifications WHERE email = $1 AND purpose = 'change_email_old'"
            " AND used_at IS NULL ORDER BY id DESC LIMIT 1",
            old_email);
        if (rows.empty()) {
            callback(error_response(drogon::k400BadRequest, "invalid_code",
                                    "verification code invalid"));
            return;
        }
        const auto& row = rows[0];
        if (row["expires_at"].as<std::int64_t>() <= now) {
            callback(error_response(drogon::k400BadRequest, "code_expired",
                                    "verification code expired"));
            return;
        }
        if (static_cast<int>(row["attempts"].as<std::int64_t>()) >=
            cfg.max_code_attempts) {
            callback(error_response(drogon::k400BadRequest,
                                    "code_attempts_exhausted",
                                    "too many failed attempts"));
            return;
        }
        if (!constant_time_equals(
                row["code_hash"].as<std::string>(),
                sha256_with_salt(row["salt"].as<std::string>(), old_code))) {
            ctx.db->execSqlSync(
                "UPDATE email_verifications SET attempts = $1 WHERE id = $2",
                static_cast<int>(row["attempts"].as<std::int64_t>()) + 1,
                row["id"].as<std::int64_t>());
            callback(error_response(drogon::k400BadRequest, "invalid_code",
                                    "verification code invalid"));
            return;
        }
        ctx.db->execSqlSync(
            "UPDATE email_verifications SET used_at = $1 WHERE id = $2",
            now, row["id"].as<std::int64_t>());

        const std::string code = random_six_digit_code();
        const std::string salt = random_token_base64url(8);
        ctx.db->execSqlSync(
            "INSERT INTO email_verifications (email, purpose, code_hash, salt,"
            " attempts, expires_at, used_at, request_ip, created_at)"
            " VALUES ($1, 'change_email_new', $2, $3, 0, $4, NULL, $5, $6)",
            new_email, sha256_with_salt(salt, code), salt,
            now + cfg.code_ttl_s, client_ip_of(req), now);
        try {
            ctx.mail->send({new_email, "Falcon 新邮箱确认码",
                            "有人发起了将 Falcon 账号邮箱更换至本邮箱。"
                            "\n验证码：" + code +
                            "\n10 分钟内有效，如非本人操作请忽略本邮件。"});
        } catch (const std::exception& e) {
            LOG_WARN << "mail send failed: " << e.what();
        }
        callback(json_response(drogon::k202Accepted, json{{"sent", true}}));
        return;
    }

    // 阶段二：新邮箱码验过 → 占用检查 → 落库
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, code_hash, salt, attempts, expires_at FROM"
        " email_verifications WHERE email = $1 AND purpose = 'change_email_new'"
        " AND used_at IS NULL ORDER BY id DESC LIMIT 1",
        new_email);
    if (rows.empty()) {
        callback(error_response(drogon::k400BadRequest, "invalid_code",
                                "verification code invalid"));
        return;
    }
    const auto& row = rows[0];
    if (row["expires_at"].as<std::int64_t>() <= now) {
        callback(error_response(drogon::k400BadRequest, "code_expired",
                                "verification code expired"));
        return;
    }
    if (static_cast<int>(row["attempts"].as<std::int64_t>()) >=
        cfg.max_code_attempts) {
        callback(error_response(drogon::k400BadRequest,
                                "code_attempts_exhausted",
                                "too many failed attempts"));
        return;
    }
    if (!constant_time_equals(
            row["code_hash"].as<std::string>(),
            sha256_with_salt(row["salt"].as<std::string>(), new_code))) {
        ctx.db->execSqlSync(
            "UPDATE email_verifications SET attempts = $1 WHERE id = $2",
            static_cast<int>(row["attempts"].as<std::int64_t>()) + 1,
            row["id"].as<std::int64_t>());
        callback(error_response(drogon::k400BadRequest, "invalid_code",
                                "verification code invalid"));
        return;
    }

    // 新邮箱被他人占用 → email_occupied，原绑定保持（F16）
    const auto occupied = ctx.db->execSqlSync(
        "SELECT id FROM users WHERE email = $1 AND id <> $2 LIMIT 1",
        new_email, auth->user_id);
    if (!occupied.empty()) {
        callback(error_response(drogon::k409Conflict, "email_occupied",
                                "new_email already registered"));
        return;
    }

    ctx.db->execSqlSync(
        "UPDATE email_verifications SET used_at = $1 WHERE id = $2", now,
        row["id"].as<std::int64_t>());
    ctx.db->execSqlSync("DELETE FROM email_changes WHERE user_id = $1",
                        auth->user_id);
    ctx.db->execSqlSync(
        "UPDATE users SET email = $1, updated_at = $2 WHERE id = $3",
        new_email, now, auth->user_id);

    const auto updated = ctx.db->execSqlSync(
        "SELECT falcon_id, email FROM users WHERE id = $1 LIMIT 1",
        auth->user_id);
    callback(json_response(drogon::k200OK, json{
                                               {"falcon_id",
                                                updated[0]["falcon_id"]
                                                    .as<std::string>()},
                                               {"email",
                                                updated[0]["email"]
                                                    .as<std::string>()}}));
}

} // namespace falcon::accountd
