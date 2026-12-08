/**
 * @file auth_controller.cpp
 * @brief 认证面实现：code / verify-code / logout
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "auth_controller.hpp"

#include "auth_guard.hpp"
#include "crypto_util.hpp"
#include "falcon_id.hpp"
#include "http_util.hpp"
#include "service_context.hpp"

#include <nlohmann/json.hpp>

#include <trantor/utils/Logger.h>

#include <chrono>
#include <string>
#include <thread>

namespace falcon::accountd {

namespace {

using nlohmann::json;

bool is_valid_purpose(const std::string& purpose)
{
    // M1 只开注册/登录两用（change_email_* 随 M2）
    return purpose == "register" || purpose == "login";
}

/// 防枚举时延整形：全部 code 请求统一等时延，抹平「存在性查询/发信
/// 证据路径」的形状差（§4）
void shaping_delay()
{
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
}

std::string mail_subject(const std::string& purpose)
{
    return (purpose == "register") ? "Falcon 注册验证码"
                                   : "Falcon 登录验证码";
}

std::string mail_body(const std::string& purpose, const std::string& code,
                      bool user_exists)
{
    // purpose=login 且邮箱未注册：照实发信告知未注册（收件人是控制该
    // 邮箱的人，API 层零信息差——§3.1）
    if (purpose == "login" && !user_exists) {
        return "有人尝试使用此邮箱登录 Falcon，但该邮箱尚未注册。\n"
               "验证码：" + code + "\n如非本人操作请忽略本邮件。";
    }
    return "您的 Falcon 验证码：" + code + "\n10 分钟内有效，请勿泄露。\n"
           "如非本人操作请忽略本邮件。（若收不到请检查垃圾邮件）";
}

} // namespace

void AuthController::request_code(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    const AccountdConfig& cfg = ctx.config;
    const std::int64_t now = ctx.clock->now_s();

    const auto body = parse_json_body(req);
    const std::string email = normalize_email(
        body.has_value() && body->contains("email") && (*body)["email"].is_string()
            ? (*body)["email"].get<std::string>()
            : std::string());
    const std::string purpose =
        body.has_value() && body->contains("purpose") && (*body)["purpose"].is_string()
            ? (*body)["purpose"].get<std::string>()
            : std::string();

    if (!is_plausible_email(email) || !is_valid_purpose(purpose)) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "email or purpose invalid"));
        return;
    }

    const std::string ip = client_ip_of(req);
    RateLimiter& rl = *ctx.rate_limiter;

    // §4 限频：每邮箱 1 次/60s + 5 次/24h；每 IP 10 次/h
    std::int64_t retry = -1;
    if (!rl.allow("code60s:" + email, cfg.code_per_email_60s, 60)) {
        retry = rl.retry_after_s("code60s:" + email, 60);
    }
    if (!rl.allow("code24h:" + email, cfg.code_per_email_24h, 86400)) {
        const std::int64_t r = rl.retry_after_s("code24h:" + email, 86400);
        if (r > retry) retry = r;
    }
    if (!rl.allow("codeip:" + ip, cfg.code_per_ip_1h, 3600)) {
        const std::int64_t r = rl.retry_after_s("codeip:" + ip, 3600);
        if (r > retry) retry = r;
    }
    if (retry >= 0) {
        callback(error_response(drogon::k429TooManyRequests, "rate_limited",
                                "too many code requests", retry + 1));
        return;
    }

    // 公网注册默认关（A7）；注册面收与邮箱是否存在无关
    if (purpose == "register" && !cfg.registration_open) {
        shaping_delay();
        callback(error_response(drogon::k403Forbidden, "registration_closed",
                                "registration is closed"));
        return;
    }

    // 存在性只用于邮件正文措辞；API 响应形状与此无关
    const auto known = ctx.db->execSqlSync(
        "SELECT id FROM users WHERE email = $1 LIMIT 1", email);
    const bool user_exists = known.size() > 0;

    const std::string code = random_six_digit_code();
    const std::string salt = random_token_base64url(8);
    ctx.db->execSqlSync(
        "INSERT INTO email_verifications (email, purpose, code_hash, salt,"
        " attempts, expires_at, used_at, request_ip, created_at)"
        " VALUES ($1, $2, $3, $4, 0, $5, NULL, $6, $7)",
        email, purpose, sha256_with_salt(salt, code), salt, now + cfg.code_ttl_s,
        ip, now);

    try {
        ctx.mail->send({email, mail_subject(purpose), mail_body(purpose, code,
                                                                user_exists)});
    } catch (const std::exception& e) {
        // 投递失败不改响应形状（防枚举）；运营面从日志发现 SMTP 故障
        LOG_WARN << "mail send failed: " << e.what();
    }

    shaping_delay();
    callback(json_response(drogon::k202Accepted, json{{"sent", true}}));
}

void AuthController::verify_code(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    const AccountdConfig& cfg = ctx.config;
    const std::int64_t now = ctx.clock->now_s();

    const auto body = parse_json_body(req);
    const std::string email = normalize_email(
        body.has_value() && body->contains("email") && (*body)["email"].is_string()
            ? (*body)["email"].get<std::string>()
            : std::string());
    const std::string code =
        body.has_value() && body->contains("code") && (*body)["code"].is_string()
            ? (*body)["code"].get<std::string>()
            : std::string();
    const std::string purpose =
        body.has_value() && body->contains("purpose") && (*body)["purpose"].is_string()
            ? (*body)["purpose"].get<std::string>()
            : std::string();

    if (!is_plausible_email(email) || !is_valid_purpose(purpose) ||
        code.empty() || code.size() > 8) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "email, code or purpose invalid"));
        return;
    }

    const std::string ip = client_ip_of(req);
    RateLimiter& rl = *ctx.rate_limiter;

    // §4 verify 限频：每 IP 30 次/h（码爆破面主闸）
    if (!rl.allow("verifyip:" + ip, cfg.verify_per_ip_1h, 3600)) {
        callback(error_response(drogon::k429TooManyRequests, "rate_limited",
                                "too many verify attempts",
                                rl.retry_after_s("verifyip:" + ip, 3600) + 1));
        return;
    }

    // 最近一条未消费记录（同 (email, purpose) 绑定；旧码不跨用途）
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, code_hash, salt, attempts, expires_at FROM"
        " email_verifications WHERE email = $1 AND purpose = $2 AND"
        " used_at IS NULL ORDER BY id DESC LIMIT 1",
        email, purpose);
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
    const int attempts = static_cast<int>(row["attempts"].as<std::int64_t>());
    if (attempts >= cfg.max_code_attempts) {
        callback(error_response(drogon::k400BadRequest, "code_attempts_exhausted",
                                "too many failed attempts"));
        return;
    }

    const std::string expect = row["code_hash"].as<std::string>();
    const std::string salt = row["salt"].as<std::string>();
    if (!constant_time_equals(expect, sha256_with_salt(salt, code))) {
        const int new_attempts = attempts + 1;
        ctx.db->execSqlSync(
            "UPDATE email_verifications SET attempts = $1 WHERE id = $2",
            new_attempts, row["id"].as<std::int64_t>());
        if (new_attempts >= cfg.max_code_attempts) {
            // 第 max 次失败即作废（§4：失败 5 次即作废）
            callback(error_response(drogon::k400BadRequest,
                                    "code_attempts_exhausted",
                                    "too many failed attempts"));
        } else {
            callback(error_response(drogon::k400BadRequest, "invalid_code",
                                    "verification code invalid"));
        }
        return;
    }

    // 单次消费（used_at 非空即死）
    ctx.db->execSqlSync("UPDATE email_verifications SET used_at = $1 WHERE id = $2",
                     now, row["id"].as<std::int64_t>());

    // register-or-login：邮箱已存在 → 登录同一账号（F16）；不存在且
    // purpose=register → 建号并分配 falcon_id；purpose=login 对未注册
    // 邮箱 → 与错码相同 invalid_code（存在性在码验过之后才可观测）
    std::int64_t user_id = 0;
    std::string falcon_id;
    std::string nickname;
    const auto user = ctx.db->execSqlSync(
        "SELECT id, falcon_id, nickname FROM users WHERE email = $1 LIMIT 1",
        email);
    if (!user.empty()) {
        user_id = user[0]["id"].as<std::int64_t>();
        falcon_id = user[0]["falcon_id"].as<std::string>();
        nickname = user[0]["nickname"].as<std::string>();
    } else if (purpose == "register") {
        if (!cfg.registration_open) {
            // 防御面：code 请求阶段已拦，此处不可达；保形状
            callback(error_response(drogon::k403Forbidden, "registration_closed",
                                    "registration is closed"));
            return;
        }
        falcon_id = generate_falcon_id();
        for (int retry = 0; retry < 5; ++retry) {
            try {
                const auto ins = ctx.db->execSqlSync(
                    "INSERT INTO users (falcon_id, email, email_verified,"
                    " nickname, created_at, updated_at)"
                    " VALUES ($1, $2, 1, '', $3, $4) RETURNING id",
                    falcon_id, email, now, now);
                user_id = ins[0]["id"].as<std::int64_t>();
                break;
            } catch (const std::exception&) {
                // falcon_id UNIQUE 撞号：重抽（50 bit 碰撞概率 ~0）
                falcon_id = generate_falcon_id();
            }
        }
        if (user_id == 0) {
            callback(error_response(drogon::k500InternalServerError,
                                    "internal", "user insert failed"));
            return;
        }
    } else {
        callback(error_response(drogon::k400BadRequest, "invalid_code",
                                "verification code invalid"));
        return;
    }

    // 会话签发：refresh 256 bit 随机，只存 sha256；绝对寿命 30 天
    const std::string refresh = random_token_base64url(32);
    const std::string refresh_hash = sha256_hex(refresh);
    const std::string user_agent = req->getHeader("User-Agent");
    const auto session = ctx.db->execSqlSync(
        "INSERT INTO sessions (user_id, refresh_hash, user_agent, ip,"
        " created_at, last_seen_at, expires_at)"
        " VALUES ($1, $2, $3, $4, $5, $6, $7) RETURNING id",
        user_id, refresh_hash, user_agent, ip, now, now,
        now + cfg.refresh_ttl_s);
    const std::int64_t session_id = session[0]["id"].as<std::int64_t>();

    JwtClaims claims;
    claims.user_id = user_id;
    claims.falcon_id = falcon_id;
    claims.session_id = session_id;
    claims.issued_at = now;
    claims.expires_at = now + cfg.access_ttl_s;
    claims.jti = random_token_base64url(12);

    json out = {{"access_token", ctx.jwt->issue(claims)},
                {"expires_in", cfg.access_ttl_s},
                {"refresh_token", refresh},
                {"user",
                 {{"falcon_id", falcon_id},
                  {"email", email},
                  {"nickname", nickname},
                  {"email_verified", true}}}};
    callback(json_response(drogon::k200OK, out));
}

void AuthController::logout(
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
    ctx.db->execSqlSync("UPDATE sessions SET revoked_at = $1 WHERE id = $2",
                     ctx.clock->now_s(), auth->session_id);
    callback(no_content_response());
}

} // namespace falcon::accountd
