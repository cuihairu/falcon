/**
 * @file profile_controller.cpp
 * @brief 资料面实现（§3.4）
 *
 * 头像落库口径：users.avatar（PG BYTEA）在 sqlite 方言以 hex 文本承载
 * （与 devices 公钥同因：sqlite3 绑定器无 BLOB 方言对等保证，hex 字节
 * 级无损——NUL 字节不经 C 字符串面）；avatar_type 存 MIME。
 * ETag = sha256(原始字节)，与存储编码无关。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "profile_controller.hpp"

#include "auth_guard.hpp"
#include "crypto_util.hpp"
#include "http_util.hpp"
#include "service_context.hpp"

#include <nlohmann/json.hpp>

namespace falcon::accountd {

namespace {

using nlohmann::json;

constexpr const char* k_avatar_path = "/api/v1/profile/avatar";

bool is_allowed_image_type(const std::string& type)
{
    return type == "image/png" || type == "image/jpeg" ||
           type == "image/webp";
}

/// 剥 ETag 引号（If-None-Match 客户端可带可不带）
std::string unquote_etag(const std::string& value)
{
    std::string out = value;
    if (out.size() >= 2 && out.front() == '"' && out.back() == '"') {
        out = out.substr(1, out.size() - 2);
    }
    return out;
}

} // namespace

void ProfileController::get_profile(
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

    const auto rows = ctx.db->execSqlSync(
        "SELECT falcon_id, email, email_verified, nickname, avatar_type"
        " FROM users WHERE id = $1 LIMIT 1",
        auth->user_id);
    if (rows.empty()) {
        callback(error_response(drogon::k401Unauthorized, "unauthorized",
                                "user no longer exists"));
        return;
    }
    const auto& r = rows[0];
    const bool has_avatar = !r["avatar_type"].isNull();
    callback(json_response(
        drogon::k200OK,
        json{{"falcon_id", r["falcon_id"].as<std::string>()},
             {"email", r["email"].as<std::string>()},
             {"email_verified", r["email_verified"].as<std::int64_t>() != 0},
             {"nickname", r["nickname"].as<std::string>()},
             {"avatar_url", has_avatar ? json(k_avatar_path) : json(nullptr)}}));
}

void ProfileController::put_profile(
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

    const auto body = parse_json_body(req);
    if (!body || !body->contains("nickname") ||
        !(*body)["nickname"].is_string()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "nickname required"));
        return;
    }
    const std::string nickname = (*body)["nickname"].get<std::string>();
    if (static_cast<int>(nickname.size()) > ctx.config.nickname_max) {
        callback(error_response(
            drogon::k400BadRequest, "invalid_request",
            "nickname longer than " + std::to_string(ctx.config.nickname_max)));
        return;
    }
    ctx.db->execSqlSync(
        "UPDATE users SET nickname = $1, updated_at = $2 WHERE id = $3",
        nickname, ctx.clock->now_s(), auth->user_id);
    callback(json_response(drogon::k200OK, json{{"nickname", nickname}}));
}

void ProfileController::put_avatar(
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

    const std::string type = req->getHeader("Content-Type");
    if (!is_allowed_image_type(type)) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "Content-Type must be image/png, image/jpeg "
                                "or image/webp"));
        return;
    }
    const std::string bytes(req->getBody());
    if (bytes.empty() ||
        static_cast<std::int64_t>(bytes.size()) > ctx.config.avatar_max_bytes) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "avatar size must be 1.." +
                                    std::to_string(ctx.config.avatar_max_bytes) +
                                    " bytes"));
        return;
    }

    ctx.db->execSqlSync(
        "UPDATE users SET avatar = $1, avatar_type = $2, updated_at = $3"
        " WHERE id = $4",
        hex_of_binary(bytes), type, ctx.clock->now_s(), auth->user_id);
    callback(json_response(drogon::k200OK,
                           json{{"avatar_url", k_avatar_path}}));
}

void ProfileController::get_avatar(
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

    const auto rows = ctx.db->execSqlSync(
        "SELECT avatar, avatar_type FROM users WHERE id = $1 LIMIT 1",
        auth->user_id);
    if (rows.empty() || rows[0]["avatar"].isNull()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "avatar not set"));
        return;
    }
    std::string raw;
    if (!binary_of_hex(rows[0]["avatar"].as<std::string>(), raw)) {
        callback(error_response(drogon::k500InternalServerError, "internal",
                                "avatar corrupt"));
        return;
    }

    const std::string etag = sha256_hex(raw);
    const std::string inm = req->getHeader("If-None-Match");
    if (!inm.empty() && (inm == "*" || unquote_etag(inm) == etag)) {
        auto not_modified = drogon::HttpResponse::newHttpResponse();
        not_modified->setStatusCode(drogon::k304NotModified);
        not_modified->addHeader("ETag", "\"" + etag + "\"");
        callback(not_modified);
        return;
    }

    auto resp = drogon::HttpResponse::newHttpResponse();
    resp->setStatusCode(drogon::k200OK);
    resp->setContentTypeString(rows[0]["avatar_type"].as<std::string>());
    resp->addHeader("ETag", "\"" + etag + "\"");
    resp->setBody(raw);
    callback(resp);
}

} // namespace falcon::accountd