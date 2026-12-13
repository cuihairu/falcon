/**
 * @file friend_controller.cpp
 * @brief 好友面实现（§3.5 F17）
 *
 * 关系表 friendships 单向存一行（requester → addressee），查询一律按
 * 「我在这条关系的哪一端」双向 OR。版本语义：接受与解除时双方
 * users.friend_list_version 各 +1，客户端按 GET /friends 的 version
 * 变化拉全量（F17「两边共享同一关系版本」）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "friend_controller.hpp"

#include "auth_guard.hpp"
#include "http_util.hpp"
#include "service_context.hpp"

#include <nlohmann/json.hpp>

#include <cctype>
#include <utility>

namespace falcon::accountd {

namespace {

using nlohmann::json;

/// Falcon ID 口径：大写（与设备面同规则；客户端小写化照样可查）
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

std::string field_or(const json& body, const char* key)
{
    return body.contains(key) && body[key].is_string()
               ? body[key].get<std::string>()
               : std::string();
}

json user_brief(const drogon::orm::Row& r)
{
    return json{{"falcon_id", r["falcon_id"].as<std::string>()},
                {"nickname", r["nickname"].as<std::string>()}};
}

/// 请求方向的行：同向/反向 pending 或 accepted 都可能是 blocker
struct FriendshipRow
{
    std::int64_t id = 0;
    std::int64_t requester_id = 0;
    std::int64_t addressee_id = 0;
    std::string status;
};

bool load_friendship(ServiceContext& ctx, std::int64_t a, std::int64_t b,
                     FriendshipRow& out)
{
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, requester_id, addressee_id, status FROM friendships"
        " WHERE (requester_id = $1 AND addressee_id = $2)"
        "    OR (requester_id = $2 AND addressee_id = $1) LIMIT 1",
        a, b);
    if (rows.empty()) {
        return false;
    }
    out.id = rows[0]["id"].as<std::int64_t>();
    out.requester_id = rows[0]["requester_id"].as<std::int64_t>();
    out.addressee_id = rows[0]["addressee_id"].as<std::int64_t>();
    out.status = rows[0]["status"].as<std::string>();
    return true;
}

} // namespace

void FriendController::create_request(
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
    const std::string target_falcon_id =
        body.has_value()
            ? normalize_falcon_id(field_or(*body, "target_falcon_id"))
            : std::string();
    if (target_falcon_id.empty()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "target_falcon_id required"));
        return;
    }

    // §4 未给好友申请数值，实现级默认；按 IP + 发起人双维
    RateLimiter& rl = *ctx.rate_limiter;
    std::int64_t retry = -1;
    const std::string ip = client_ip_of(req);
    if (!rl.allow("frqip:" + ip, ctx.config.friend_request_per_ip_1h, 3600)) {
        retry = rl.retry_after_s("frqip:" + ip, 3600);
    }
    if (!rl.allow("frquser:" + auth->falcon_id,
                  ctx.config.friend_request_per_user_1h, 3600)) {
        const std::int64_t r =
            rl.retry_after_s("frquser:" + auth->falcon_id, 3600);
        if (r > retry) retry = r;
    }
    if (retry >= 0) {
        callback(error_response(drogon::k429TooManyRequests, "rate_limited",
                                "too many friend requests", retry + 1));
        return;
    }

    const auto target = ctx.db->execSqlSync(
        "SELECT id, falcon_id, nickname FROM users WHERE falcon_id = $1"
        " LIMIT 1",
        target_falcon_id);
    if (target.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "target_falcon_id not found"));
        return;
    }
    const std::int64_t target_id = target[0]["id"].as<std::int64_t>();
    if (target_id == auth->user_id) {
        callback(error_response(drogon::k409Conflict, "friend_state",
                                "cannot add yourself"));
        return;
    }

    FriendshipRow existing;
    if (load_friendship(ctx, auth->user_id, target_id, existing)) {
        if (existing.status == "accepted") {
            callback(error_response(drogon::k409Conflict, "friend_state",
                                    "already friends"));
            return;
        }
        if (existing.status == "pending" &&
            existing.requester_id == auth->user_id) {
            // 同向重复申请：幂等返回原 pending（§3.5）
            callback(json_response(drogon::k201Created,
                                   json{{"request_id", existing.id},
                                        {"state", "pending"}}));
            return;
        }
        if (existing.status == "pending") {
            callback(error_response(drogon::k409Conflict, "friend_state",
                                    "reverse pending request exists"));
            return;
        }
        // 曾被忽略：重新置 pending（同一关系行复用，不新增）
        ctx.db->execSqlSync(
            "UPDATE friendships SET status = 'pending', updated_at = $1"
            " WHERE id = $2",
            now, existing.id);
        callback(json_response(drogon::k201Created,
                               json{{"request_id", existing.id},
                                    {"state", "pending"}}));
        return;
    }

    const auto ins = ctx.db->execSqlSync(
        "INSERT INTO friendships (requester_id, addressee_id, status, version,"
        " created_at, updated_at) VALUES ($1, $2, 'pending', 0, $3, $3)"
        " RETURNING id",
        auth->user_id, target_id, now);
    callback(json_response(drogon::k201Created,
                           json{{"request_id",
                                 ins[0]["id"].as<std::int64_t>()},
                                {"state", "pending"}}));
}

void FriendController::list_requests(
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

    const auto incoming = ctx.db->execSqlSync(
        "SELECT f.id, f.created_at, u.falcon_id, u.nickname FROM friendships f"
        " JOIN users u ON u.id = f.requester_id"
        " WHERE f.addressee_id = $1 AND f.status = 'pending' ORDER BY f.id",
        auth->user_id);
    const auto outgoing = ctx.db->execSqlSync(
        "SELECT f.id, f.created_at, u.falcon_id, u.nickname FROM friendships f"
        " JOIN users u ON u.id = f.addressee_id"
        " WHERE f.requester_id = $1 AND f.status = 'pending' ORDER BY f.id",
        auth->user_id);

    json in_json = json::array();
    for (const auto& r : incoming) {
        in_json.push_back(json{
            {"id", r["id"].as<std::int64_t>()},
            {"from", user_brief(r)},
            {"created_at", r["created_at"].as<std::int64_t>()}});
    }
    json out_json = json::array();
    for (const auto& r : outgoing) {
        out_json.push_back(json{
            {"id", r["id"].as<std::int64_t>()},
            {"to", user_brief(r)},
            {"created_at", r["created_at"].as<std::int64_t>()}});
    }
    callback(json_response(drogon::k200OK,
                           json{{"incoming", in_json},
                                {"outgoing", out_json}}));
}

void FriendController::accept_request(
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

    // 只认发给我的申请；他人/不存在一律 not_found（泛化口径）
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, requester_id, status FROM friendships"
        " WHERE id = $1 AND addressee_id = $2 LIMIT 1",
        id, auth->user_id);
    if (rows.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "friend request not found"));
        return;
    }
    if (rows[0]["status"].as<std::string>() != "pending") {
        callback(error_response(drogon::k409Conflict, "friend_state",
                                "request is not pending"));
        return;
    }

    const std::int64_t requester_id =
        rows[0]["requester_id"].as<std::int64_t>();
    ctx.db->execSqlSync(
        "UPDATE friendships SET status = 'accepted', version = version + 1,"
        " updated_at = $1 WHERE id = $2",
        now, id);
    // F17：双方 friend_list_version 同步 +1（多端按 version 拉全量）
    ctx.db->execSqlSync(
        "UPDATE users SET friend_list_version = friend_list_version + 1"
        " WHERE id = $1 OR id = $2",
        requester_id, auth->user_id);

    const auto friend_row = ctx.db->execSqlSync(
        "SELECT falcon_id, nickname FROM users WHERE id = $1 LIMIT 1",
        requester_id);
    callback(json_response(drogon::k200OK,
                           json{{"friend", user_brief(friend_row[0])}}));
}

void FriendController::ignore_request(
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

    const auto rows = ctx.db->execSqlSync(
        "SELECT id, status FROM friendships WHERE id = $1 AND addressee_id = $2"
        " LIMIT 1",
        id, auth->user_id);
    if (rows.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "friend request not found"));
        return;
    }
    if (rows[0]["status"].as<std::string>() != "pending") {
        callback(error_response(drogon::k409Conflict, "friend_state",
                                "request is not pending"));
        return;
    }
    ctx.db->execSqlSync(
        "UPDATE friendships SET status = 'ignored', updated_at = $1"
        " WHERE id = $2",
        now, id);
    callback(no_content_response());
}

void FriendController::withdraw_request(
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

    // 撤回是请求方动作；非请求方/不存在一律 not_found（泛化）
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, status FROM friendships WHERE id = $1 AND requester_id = $2"
        " LIMIT 1",
        id, auth->user_id);
    if (rows.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "friend request not found"));
        return;
    }
    if (rows[0]["status"].as<std::string>() != "pending") {
        callback(error_response(drogon::k409Conflict, "friend_state",
                                "request is not pending"));
        return;
    }
    ctx.db->execSqlSync("DELETE FROM friendships WHERE id = $1", id);
    callback(no_content_response());
}

void FriendController::list_friends(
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

    const auto version_rows = ctx.db->execSqlSync(
        "SELECT friend_list_version FROM users WHERE id = $1 LIMIT 1",
        auth->user_id);
    if (version_rows.empty()) {
        callback(error_response(drogon::k401Unauthorized, "unauthorized",
                                "user no longer exists"));
        return;
    }
    const std::int64_t now = ctx.clock->now_s();
    constexpr std::int64_t kOnlineWindowSeconds = 5 * 60;
    const auto rows = ctx.db->execSqlSync(
        "WITH presence_bounds AS (SELECT $1 AS viewer_id,"
        " $2 AS presence_since, $3 AS now_s) "
        "SELECT u.falcon_id, u.nickname,"
        " CASE WHEN EXISTS (SELECT 1 FROM sessions s"
        "   WHERE s.user_id = u.id AND s.revoked_at IS NULL"
        "     AND s.last_seen_at >= presence_bounds.presence_since"
        "     AND s.expires_at > presence_bounds.now_s)"
        " THEN 1 ELSE 0 END AS online"
        " FROM friendships f"
        " CROSS JOIN presence_bounds"
        " JOIN users u ON u.id = CASE WHEN f.requester_id = presence_bounds.viewer_id"
        "                             THEN f.addressee_id ELSE f.requester_id END"
        " WHERE f.status = 'accepted'"
        "   AND (f.requester_id = presence_bounds.viewer_id"
        "        OR f.addressee_id = presence_bounds.viewer_id)"
        " ORDER BY u.falcon_id",
        auth->user_id, now - kOnlineWindowSeconds, now);

    json friends = json::array();
    for (const auto& r : rows) {
        json friend_user = user_brief(r);
        friend_user["online"] = r["online"].as<std::int64_t>() != 0;
        friends.push_back(std::move(friend_user));
    }
    callback(json_response(
        drogon::k200OK,
        json{{"version",
              version_rows[0]["friend_list_version"].as<std::int64_t>()},
             {"friends", friends}}));
}

void FriendController::remove_friend(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback,
    const std::string& falcon_id)
{
    ServiceContext& ctx = service_context();
    drogon::HttpResponsePtr err;
    const auto auth = authenticate_request(ctx, req, err);
    if (!auth) {
        callback(err);
        return;
    }

    const std::string target_falcon_id =
        normalize_falcon_id(falcon_id);
    if (target_falcon_id.empty()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "falcon_id required"));
        return;
    }
    const auto target = ctx.db->execSqlSync(
        "SELECT id FROM users WHERE falcon_id = $1 LIMIT 1",
        target_falcon_id);
    if (target.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "falcon_id not found"));
        return;
    }
    const std::int64_t target_id = target[0]["id"].as<std::int64_t>();

    const auto rows = ctx.db->execSqlSync(
        "SELECT id FROM friendships WHERE status = 'accepted' AND"
        " ((requester_id = $1 AND addressee_id = $2) OR"
        "  (requester_id = $2 AND addressee_id = $1)) LIMIT 1",
        auth->user_id, target_id);
    if (rows.empty()) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "not friends"));
        return;
    }
    ctx.db->execSqlSync("DELETE FROM friendships WHERE id = $1",
                        rows[0]["id"].as<std::int64_t>());
    // 双向解除：双方 version 各 +1（任一端下次 GET /friends 即拉全量）
    ctx.db->execSqlSync(
        "UPDATE users SET friend_list_version = friend_list_version + 1"
        " WHERE id = $1 OR id = $2",
        auth->user_id, target_id);
    callback(no_content_response());
}

} // namespace falcon::accountd
