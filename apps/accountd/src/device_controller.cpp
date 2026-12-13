/**
 * @file device_controller.cpp
 * @brief 设备面实现（§3.3）
 *
 * 状态机：pending →（已登录会话 confirm）→ bound →（DELETE）→ revoked。
 * revoked 不删行——历史 group_key_wraps 保留可审计，读取面按 bound 过滤
 * （§2 关系完整性说明）。attest 对非 bound（含 revoked）一律 403，这是
 * 「解绑即失权」的直接落点。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "device_controller.hpp"

#include "auth_guard.hpp"
#include "crypto_util.hpp"
#include "http_util.hpp"
#include "jwt.hpp"
#include "service_context.hpp"

#include <nlohmann/json.hpp>

#include <cctype>

namespace falcon::accountd {

namespace {

using nlohmann::json;

/// base64url 解码（失败 → false）
bool decode_base64url(const std::string& text, std::string& raw)
{
    try {
        raw = base64url_decode(text);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

/// 公钥（signing_pub / x25519_pub）线上面形：32 字节 base64url
bool decode_pub32(const std::string& text, std::string& raw)
{
    std::string decoded;
    if (!decode_base64url(text, decoded)) {
        return false;
    }
    if (decoded.size() != 32) {
        return false;
    }
    raw = std::move(decoded);
    return true;
}

/// Falcon ID 口径：大写（Crockford 字母面本就大写；客户端若小写化照样可查）
std::string normalize_falcon_id(const std::string& id)
{
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        out.push_back(static_cast<char>(
            std::toupper(static_cast<unsigned char>(c))));
    }
    return out;
}

/// 设备指纹 = sha256(signing_pub) hex 前 32 字符（§2 DDL）
std::string fingerprint_of(const std::string& pub32)
{
    return sha256_hex(pub32).substr(0, 32);
}

/// 设备列呈现（GET /devices：bound/revoked 同列，state 明出）
json device_json(const drogon::orm::Row& r)
{
    std::string x25519_raw;
    const std::string x25519_hex = r["x25519_pub"].as<std::string>();
    const bool has_x25519 = binary_of_hex(x25519_hex, x25519_raw);
    return {{"id", r["id"].as<std::int64_t>()},
            {"name", r["name"].as<std::string>()},
            {"fingerprint", r["fingerprint"].as<std::string>()},
            {"x25519_pub", has_x25519 ? base64url_encode(x25519_raw) : ""},
            {"state", r["state"].as<std::string>()},
            {"confirmed_at", r["confirmed_at"].isNull()
                                 ? json(nullptr)
                                 : json(r["confirmed_at"].as<std::int64_t>())}};
}

} // namespace

void DeviceController::bind_request(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    const AccountdConfig& cfg = ctx.config;
    const std::int64_t now = ctx.clock->now_s();

    const auto body = parse_json_body(req);
    if (!body) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "body must be a JSON object"));
        return;
    }
    const std::string falcon_id =
        body->contains("falcon_id") && (*body)["falcon_id"].is_string()
            ? normalize_falcon_id((*body)["falcon_id"].get<std::string>())
            : std::string();
    const std::string signing_pub_b64 =
        body->contains("signing_pub") && (*body)["signing_pub"].is_string()
            ? (*body)["signing_pub"].get<std::string>()
            : std::string();
    const std::string x25519_pub_b64 =
        body->contains("x25519_pub") && (*body)["x25519_pub"].is_string()
            ? (*body)["x25519_pub"].get<std::string>()
            : std::string();
    const std::string name =
        body->contains("name") && (*body)["name"].is_string()
            ? (*body)["name"].get<std::string>()
            : std::string();
    const std::string display_code =
        body->contains("display_code") && (*body)["display_code"].is_string()
            ? (*body)["display_code"].get<std::string>()
            : std::string();
    if (falcon_id.empty() || name.size() > 64 || display_code.size() > 32) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "falcon_id, name, display_code invalid"));
        return;
    }
    std::string signing_pub;
    std::string x25519_pub;
    if (!decode_pub32(signing_pub_b64, signing_pub) ||
        !decode_pub32(x25519_pub_b64, x25519_pub)) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "signing_pub / x25519_pub must be 32-byte "
                                "base64url"));
        return;
    }
    const std::string fingerprint = fingerprint_of(signing_pub);

    // §4：按 IP 与 falcon_id 双维限频
    const std::string ip = client_ip_of(req);
    RateLimiter& rl = *ctx.rate_limiter;
    std::int64_t retry = -1;
    if (!rl.allow("bindip:" + ip, cfg.device_bind_per_ip_1h, 3600)) {
        retry = rl.retry_after_s("bindip:" + ip, 3600);
    }
    if (!rl.allow("bindfid:" + falcon_id, cfg.device_bind_per_user_1h,
                  3600)) {
        const std::int64_t r =
            rl.retry_after_s("bindfid:" + falcon_id, 3600);
        if (r > retry) retry = r;
    }
    if (retry >= 0) {
        callback(error_response(drogon::k429TooManyRequests, "rate_limited",
                                "too many bind requests", retry + 1));
        return;
    }

    // not_found 泛化（同限频口径，不助枚举 falcon_id 是否存在）
    const auto user = ctx.db->execSqlSync(
        "SELECT id FROM users WHERE falcon_id = $1 LIMIT 1", falcon_id);
    if (user.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "falcon_id not found"));
        return;
    }
    const std::int64_t user_id = user[0]["id"].as<std::int64_t>();

    // 同指纹已有行：pending → 幂等返回原请求；bound/revoked → conflict
    const auto existing = ctx.db->execSqlSync(
        "SELECT id, state FROM devices WHERE user_id = $1 AND"
        " fingerprint = $2 LIMIT 1",
        user_id, fingerprint);
    if (!existing.empty()) {
        if (existing[0]["state"].as<std::string>() == "pending") {
            callback(json_response(
                drogon::k202Accepted,
                json{{"request_id",
                      existing[0]["id"].as<std::int64_t>()},
                     {"state", "pending"}}));
            return;
        }
        callback(error_response(drogon::k409Conflict, "conflict",
                                "device fingerprint already registered"));
        return;
    }

    try {
        const auto ins = ctx.db->execSqlSync(
            "INSERT INTO devices (user_id, signing_pub, x25519_pub,"
            " fingerprint, name, display_code, state, requested_ip,"
            " created_at)"
            " VALUES ($1, $2, $3, $4, $5, $6, 'pending', $7, $8) RETURNING id",
            user_id, hex_of_binary(signing_pub),
            hex_of_binary(x25519_pub), fingerprint, name, display_code, ip,
            now);
        callback(json_response(drogon::k202Accepted,
                               json{{"request_id",
                                     ins[0]["id"].as<std::int64_t>()},
                                    {"state", "pending"}}));
    } catch (const std::exception&) {
        callback(error_response(drogon::k409Conflict, "conflict",
                                "device fingerprint already registered"));
    }
}

void DeviceController::list_devices(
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
        "SELECT id, name, fingerprint, x25519_pub, state, confirmed_at, display_code,"
        " created_at FROM devices WHERE user_id = $1 ORDER BY id",
        auth->user_id);
    json devices = json::array();
    json pending = json::array();
    for (const auto& r : rows) {
        if (r["state"].as<std::string>() == "pending") {
            pending.push_back(json{
                {"id", r["id"].as<std::int64_t>()},
                {"display_code", r["display_code"].as<std::string>()},
                {"name", r["name"].as<std::string>()},
                {"x25519_pub", base64url_encode([&r]() {
                    std::string raw;
                    if (!binary_of_hex(r["x25519_pub"].as<std::string>(), raw))
                        return std::string();
                    return raw;
                }())},
                {"requested_at", r["created_at"].as<std::int64_t>()}});
        } else {
            devices.push_back(device_json(r));
        }
    }
    callback(json_response(drogon::k200OK,
                           json{{"devices", devices}, {"pending", pending}}));
}

void DeviceController::confirm_device(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback,
    std::int64_t id)
{
    ServiceContext& ctx = service_context();
    const std::int64_t now = ctx.clock->now_s();
    drogon::HttpResponsePtr err;
    const auto auth = authenticate_request(ctx, req, err);
    if (!auth) {
        callback(err);
        return;
    }

    // 只认本账号的行；不存在/他人一律 not_found（泛化口径）
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, state FROM devices WHERE id = $1 AND user_id = $2 LIMIT 1",
        id, auth->user_id);
    if (rows.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "device not found"));
        return;
    }
    if (rows[0]["state"].as<std::string>() != "pending") {
        callback(error_response(drogon::k403Forbidden, "forbidden",
                                "device is not pending"));
        return;
    }
    ctx.db->execSqlSync(
        "UPDATE devices SET state = 'bound', confirmed_at = $1 WHERE id = $2",
        now, id);
    callback(json_response(drogon::k200OK,
                           json{{"id", id}, {"state", "bound"}}));
}

void DeviceController::unbind_device(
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

    // 不存在/他人已删/已解绑一律 not_found（撤销幂等，与踢除同口径）
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, state FROM devices WHERE id = $1 AND user_id = $2 LIMIT 1",
        id, auth->user_id);
    if (rows.empty() ||
        rows[0]["state"].as<std::string>() == "revoked") {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "device not found"));
        return;
    }
    ctx.db->execSqlSync("UPDATE devices SET state = 'revoked' WHERE id = $1",
                        id);
    callback(no_content_response());
}

void DeviceController::challenge(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    const auto body = parse_json_body(req);
    const std::string fingerprint =
        body.has_value() && body->contains("fingerprint") &&
                (*body)["fingerprint"].is_string()
            ? (*body)["fingerprint"].get<std::string>()
            : std::string();
    if (fingerprint.empty() || fingerprint.size() > 32) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "fingerprint invalid"));
        return;
    }

    // 未注册指纹同样泛化 not_found（不区分存在与否）
    const auto device = ctx.db->execSqlSync(
        "SELECT id FROM devices WHERE fingerprint = $1 LIMIT 1", fingerprint);
    if (device.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "device not found"));
        return;
    }

    // 挑战/认证是签名爆破面，按 IP 独立限频（§4 未给数值，实现级默认）
    const std::string ip = client_ip_of(req);
    if (!ctx.rate_limiter->allow("challip:" + ip,
                                 ctx.config.device_challenge_per_ip_1h,
                                 3600)) {
        callback(error_response(
            drogon::k429TooManyRequests, "rate_limited", "too many challenges",
            ctx.rate_limiter->retry_after_s("challip:" + ip, 3600) + 1));
        return;
    }

    const std::string nonce =
        ctx.challenges->issue(fingerprint, ctx.config.challenge_ttl_s);
    callback(json_response(drogon::k200OK,
                           json{{"nonce", nonce},
                                {"expires_at",
                                 ctx.clock->now_s() +
                                     ctx.config.challenge_ttl_s}}));
}

void DeviceController::attest(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    const auto body = parse_json_body(req);
    const std::string fingerprint =
        body.has_value() && body->contains("fingerprint") &&
                (*body)["fingerprint"].is_string()
            ? (*body)["fingerprint"].get<std::string>()
            : std::string();
    const std::string nonce =
        body.has_value() && body->contains("nonce") &&
                (*body)["nonce"].is_string()
            ? (*body)["nonce"].get<std::string>()
            : std::string();
    const std::string sig_b64 =
        body.has_value() && body->contains("sig") && (*body)["sig"].is_string()
            ? (*body)["sig"].get<std::string>()
            : std::string();
    if (fingerprint.empty() || nonce.empty() || sig_b64.empty()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "fingerprint, nonce, sig required"));
        return;
    }

    const std::string ip = client_ip_of(req);
    if (!ctx.rate_limiter->allow("attip:" + ip,
                                 ctx.config.device_attest_per_ip_1h, 3600)) {
        callback(error_response(
            drogon::k429TooManyRequests, "rate_limited", "too many attestations",
            ctx.rate_limiter->retry_after_s("attip:" + ip, 3600) + 1));
        return;
    }

    const auto device = ctx.db->execSqlSync(
        "SELECT d.id, d.signing_pub, d.state, u.falcon_id FROM devices d"
        " JOIN users u ON u.id = d.user_id WHERE d.fingerprint = $1 LIMIT 1",
        fingerprint);
    if (device.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "device not found"));
        return;
    }

    // 解绑即失权：非 bound（pending / revoked）一律 forbidden
    if (device[0]["state"].as<std::string>() != "bound") {
        callback(error_response(drogon::k403Forbidden, "forbidden",
                                "device not in service"));
        return;
    }

    // nonce 单次消费 + TTL；取不到（过期/已用/伪造）即判签名无效
    std::string issued;
    if (!ctx.challenges->consume(fingerprint, issued) || issued != nonce) {
        callback(error_response(drogon::k403Forbidden, "forbidden",
                                "nonce invalid or expired"));
        return;
    }
    std::string pub32;
    std::string sig;
    if (!binary_of_hex(device[0]["signing_pub"].as<std::string>(), pub32) ||
        !decode_base64url(sig_b64, sig)) {
        callback(error_response(drogon::k403Forbidden, "forbidden",
                                "attestation invalid"));
        return;
    }
    // §3.3：Ed25519 签 sha256(nonce)；服务端从不接收私钥（A9）
    if (!ed25519_verify_raw(pub32, sig, sha256_hex(nonce))) {
        callback(error_response(drogon::k403Forbidden, "forbidden",
                                "attestation invalid"));
        return;
    }
    callback(json_response(drogon::k200OK,
                           json{{"state", "bound"},
                                {"user_falcon_id",
                                 device[0]["falcon_id"].as<std::string>()}}));
}

void DeviceController::lookup(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback)
{
    ServiceContext& ctx = service_context();
    // 服务间令牌：daemon 以服务身份查（不暴露给设备端/浏览器）
    const std::string token = req->getHeader("x-falcon-service-token");
    if (ctx.config.device_lookup_token.empty() ||
        token != ctx.config.device_lookup_token) {
        callback(error_response(drogon::k403Forbidden, "forbidden",
                                "service token required"));
        return;
    }
    const auto body = parse_json_body(req);
    const std::string fingerprint =
        body.has_value() && body->contains("fingerprint") &&
                (*body)["fingerprint"].is_string()
            ? (*body)["fingerprint"].get<std::string>()
            : std::string();
    if (fingerprint.empty() || fingerprint.size() > 32) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "fingerprint invalid"));
        return;
    }
    const std::string ip = client_ip_of(req);
    if (!ctx.rate_limiter->allow("lookupip:" + ip,
                                 ctx.config.device_lookup_per_ip_1h, 3600)) {
        callback(error_response(
            drogon::k429TooManyRequests, "rate_limited", "too many lookups",
            ctx.rate_limiter->retry_after_s("lookupip:" + ip, 3600) + 1));
        return;
    }
    const auto device = ctx.db->execSqlSync(
        // 同指纹可有 pending/revoked 历史行（实机复核确认为既有语义）：
        // 取 bound 行定归属；没有 bound 行取最新行报状态（403，解绑即失权）
        "SELECT d.state, u.falcon_id FROM devices d"
        " JOIN users u ON u.id = d.user_id WHERE d.fingerprint = $1"
        " ORDER BY (d.state = 'bound') DESC, d.id DESC LIMIT 1",
        fingerprint);
    if (device.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "device not found"));
        return;
    }
    if (device[0]["state"].as<std::string>() != "bound") {
        callback(error_response(drogon::k403Forbidden, "forbidden",
                                "device not bound"));
        return;
    }
    callback(json_response(drogon::k200OK,
                           json{{"state", "bound"},
                                {"user_falcon_id",
                                 device[0]["falcon_id"].as<std::string>()}}));
}

} // namespace falcon::accountd
