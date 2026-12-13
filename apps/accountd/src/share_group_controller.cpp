/**
 * @file share_group_controller.cpp
 * @brief 分享组面实现（§3.6 F18）
 *
 * 权限模型：owner 管成员与权限，成员（active）只读自己那台设备的密钥
 * 副本。密钥轮换两段式：POST /keys 创建 N+1 并返回 recipients（只含
 * active 成员的 bound 设备）→ POST /keys/{N+1}/wraps 收齐逐设备密文 →
 * 全 recipient 覆盖后 groups.key_version 前移。撤销成员后其设备不在
 * 新版本 recipients 里，故取 current key 一律 403（撤销的密码学落地）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "share_group_controller.hpp"

#include "auth_guard.hpp"
#include "crypto_util.hpp"
#include "http_util.hpp"
#include "jwt.hpp"
#include "service_context.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <map>
#include <utility>

namespace falcon::accountd {

namespace {

using nlohmann::json;

/// Falcon ID 口径：大写（与好友/设备面同规则）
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

struct GroupRow
{
    std::int64_t id = 0;
    std::string name;
    std::int64_t owner_id = 0;
    std::int64_t permission_version = 1;
    std::int64_t key_version = 0;
};

bool load_group(ServiceContext& ctx, std::int64_t group_id, GroupRow& out)
{
    const auto rows = ctx.db->execSqlSync(
        "SELECT id, name, owner_id, permission_version, key_version"
        " FROM share_groups WHERE id = $1 LIMIT 1",
        group_id);
    if (rows.empty()) {
        return false;
    }
    out.id = rows[0]["id"].as<std::int64_t>();
    out.name = rows[0]["name"].as<std::string>();
    out.owner_id = rows[0]["owner_id"].as<std::int64_t>();
    out.permission_version =
        rows[0]["permission_version"].as<std::int64_t>();
    out.key_version = rows[0]["key_version"].as<std::int64_t>();
    return true;
}

struct MemberRow
{
    std::string role;
    std::string state;
    std::int64_t key_version_seen = 0;
};

bool load_member(ServiceContext& ctx, std::int64_t group_id,
                 std::int64_t user_id, MemberRow& out)
{
    const auto rows = ctx.db->execSqlSync(
        "SELECT role, state, key_version_seen FROM group_members"
        " WHERE group_id = $1 AND user_id = $2 LIMIT 1",
        group_id, user_id);
    if (rows.empty()) {
        return false;
    }
    out.role = rows[0]["role"].as<std::string>();
    out.state = rows[0]["state"].as<std::string>();
    out.key_version_seen =
        rows[0]["key_version_seen"].as<std::int64_t>();
    return true;
}

/// 好友判定：accepted 关系行（任一端发起皆认）
bool are_friends(ServiceContext& ctx, std::int64_t a, std::int64_t b)
{
    const auto rows = ctx.db->execSqlSync(
        "SELECT id FROM friendships WHERE status = 'accepted' AND"
        " ((requester_id = $1 AND addressee_id = $2) OR"
        "  (requester_id = $2 AND addressee_id = $1)) LIMIT 1",
        a, b);
    return !rows.empty();
}

bool lookup_user(ServiceContext& ctx, const std::string& falcon_id,
                 std::int64_t& user_id)
{
    const auto rows = ctx.db->execSqlSync(
        "SELECT id FROM users WHERE falcon_id = $1 LIMIT 1", falcon_id);
    if (rows.empty()) {
        return false;
    }
    user_id = rows[0]["id"].as<std::int64_t>();
    return true;
}

/// 本组 recipient 集：active 成员的 bound 设备（owner 也是 active 成员）
struct Recipient
{
    std::int64_t device_id = 0;
    std::string x25519_hex;
};

std::vector<Recipient> recipients_of(ServiceContext& ctx,
                                     std::int64_t group_id)
{
    const auto rows = ctx.db->execSqlSync(
        "SELECT d.id AS device_id, d.x25519_pub FROM group_members m"
        " JOIN devices d ON d.user_id = m.user_id"
        " WHERE m.group_id = $1 AND m.state = 'active'"
        "   AND d.state = 'bound' ORDER BY d.id",
        group_id);
    std::vector<Recipient> out;
    out.reserve(rows.size());
    for (const auto& r : rows) {
        out.push_back(Recipient{r["device_id"].as<std::int64_t>(),
                                r["x25519_pub"].as<std::string>()});
    }
    return out;
}

/// 库里 x25519_pub 为 hex 文本；线上面形与设备面一致（32 字节 base64url）
std::string x25519_wire(const std::string& hex)
{
    std::string raw;
    if (!binary_of_hex(hex, raw)) {
        return {};
    }
    return base64url_encode(raw);
}

drogon::HttpResponsePtr forbidden()
{
    return error_response(drogon::k403Forbidden, "group_forbidden",
                          "not permitted on this group");
}

} // namespace

void ShareGroupController::create_group(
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
    const std::string name =
        body.has_value() ? field_or(*body, "name") : std::string();
    if (name.empty() ||
        static_cast<int>(name.size()) > ctx.config.group_name_max) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "name required (max " +
                                    std::to_string(ctx.config.group_name_max) +
                                    " chars)"));
        return;
    }

    const auto ins = ctx.db->execSqlSync(
        "INSERT INTO share_groups (name, owner_id, permission_version,"
        " key_version, created_at) VALUES ($1, $2, 1, 0, $3) RETURNING id",
        name, auth->user_id, now);
    const std::int64_t group_id = ins[0]["id"].as<std::int64_t>();
    ctx.db->execSqlSync(
        "INSERT INTO group_members (group_id, user_id, role, state,"
        " key_version_seen, updated_at) VALUES ($1, $2, 'owner', 'active',"
        " 0, $3)",
        group_id, auth->user_id, now);

    callback(json_response(drogon::k201Created,
                           json{{"id", group_id},
                                {"name", name},
                                {"role", "owner"},
                                {"permission_version", 1},
                                {"key_version", 0}}));
}

void ShareGroupController::list_groups(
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
        "SELECT g.id, g.name, g.permission_version, g.key_version,"
        " m.role, m.state, m.key_version_seen,"
        " COALESCE((SELECT allowed FROM group_permissions p"
        "   WHERE p.group_id = g.id AND p.kind = 'files'), 0) AS files_allowed,"
        " COALESCE((SELECT allowed FROM group_permissions p"
        "   WHERE p.group_id = g.id AND p.kind = 'downloads'), 0) AS downloads_allowed,"
        " COALESCE((SELECT allowed FROM group_permissions p"
        "   WHERE p.group_id = g.id AND p.kind = 'dictionary'), 0) AS dictionary_allowed"
        " FROM share_groups g"
        " JOIN group_members m ON m.group_id = g.id"
        " WHERE m.user_id = $1 AND m.state IN ('invited', 'active')"
        " ORDER BY g.id",
        auth->user_id);
    std::map<std::int64_t, std::map<std::string, json>> roster_by_group;
    const auto roster_rows = ctx.db->execSqlSync(
        "SELECT visible.group_id, u.falcon_id, u.nickname, m.role, m.state,"
        " d.id AS device_id, d.name AS device_name,"
        " d.fingerprint AS device_fingerprint"
        " FROM group_members visible"
        " JOIN group_members m ON m.group_id = visible.group_id"
        " JOIN users u ON u.id = m.user_id"
        " LEFT JOIN devices d ON d.user_id = u.id AND d.state = 'bound'"
        " WHERE visible.user_id = $1"
        " AND visible.state IN ('invited', 'active')"
        " AND (visible.role = 'owner' OR visible.state = 'active')"
        " AND m.state IN ('invited', 'active')"
        " ORDER BY visible.group_id, u.falcon_id, d.id",
        auth->user_id);
    for (const auto& row : roster_rows) {
        const std::int64_t group_id = row["group_id"].as<std::int64_t>();
        const std::string falcon_id = row["falcon_id"].as<std::string>();
        json& member = roster_by_group[group_id][falcon_id];
        if (member.is_null()) {
            member = json{{"falcon_id", falcon_id},
                          {"nickname", row["nickname"].as<std::string>()},
                          {"role", row["role"].as<std::string>()},
                          {"state", row["state"].as<std::string>()},
                          {"devices", json::array()}};
        }
        if (!row["device_id"].isNull()) {
            member["devices"].push_back(json{
                {"id", row["device_id"].as<std::int64_t>()},
                {"name", row["device_name"].as<std::string>()},
                {"fingerprint", row["device_fingerprint"].as<std::string>()}});
        }
    }
    json groups = json::array();
    for (const auto& r : rows) {
        json group{
            {"id", r["id"].as<std::int64_t>()},
            {"name", r["name"].as<std::string>()},
            {"role", r["role"].as<std::string>()},
            {"state", r["state"].as<std::string>()},
            {"permission_version",
             r["permission_version"].as<std::int64_t>()},
            {"key_version", r["key_version"].as<std::int64_t>()},
            {"key_version_seen",
             r["key_version_seen"].as<std::int64_t>()}};
        const bool can_view_roster = r["role"].as<std::string>() == "owner"
                                     || r["state"].as<std::string>() == "active";
        if (can_view_roster) {
            group["permissions"] = json{
                {"files", r["files_allowed"].as<std::int64_t>() != 0},
                {"downloads", r["downloads_allowed"].as<std::int64_t>() != 0},
                {"dictionary", r["dictionary_allowed"].as<std::int64_t>() != 0}};
            json roster = json::array();
            const auto members = roster_by_group.find(r["id"].as<std::int64_t>());
            if (members != roster_by_group.end()) {
                for (const auto& member : members->second) {
                    roster.push_back(member.second);
                }
            }
            group["members"] = std::move(roster);
        }
        groups.push_back(std::move(group));
    }
    callback(json_response(drogon::k200OK, json{{"groups", groups}}));
}

void ShareGroupController::add_member(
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

    GroupRow group;
    if (!load_group(ctx, id, group)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "group not found"));
        return;
    }
    if (group.owner_id != auth->user_id) {
        callback(forbidden());
        return;
    }

    const auto body = parse_json_body(req);
    const std::string target_falcon_id =
        body.has_value()
            ? normalize_falcon_id(field_or(*body, "falcon_id"))
            : std::string();
    if (target_falcon_id.empty()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "falcon_id required"));
        return;
    }
    std::int64_t target_id = 0;
    if (!lookup_user(ctx, target_falcon_id, target_id)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "falcon_id not found"));
        return;
    }

    MemberRow existing;
    const bool has_row = load_member(ctx, id, target_id, existing);
    if (has_row && (existing.state == "invited" ||
                    existing.state == "active")) {
        callback(error_response(drogon::k409Conflict, "friend_state",
                                "already a member"));
        return;
    }
    if (!are_friends(ctx, auth->user_id, target_id)) {
        callback(error_response(drogon::k409Conflict, "friend_state",
                                "target must be a friend"));
        return;
    }

    if (has_row) {
        // revoked → 重新邀请（成员变更 → permission_version +1）
        ctx.db->execSqlSync(
            "UPDATE group_members SET state = 'invited', updated_at = $1"
            " WHERE group_id = $2 AND user_id = $3",
            now, id, target_id);
        ctx.db->execSqlSync(
            "UPDATE share_groups SET permission_version ="
            " permission_version + 1 WHERE id = $1",
            id);
        callback(json_response(
            drogon::k201Created,
            json{{"member", json{{"falcon_id", target_falcon_id},
                                 {"state", "invited"}}}}));
        return;
    }

    const auto count_rows = ctx.db->execSqlSync(
        "SELECT COUNT(*) AS n FROM group_members"
        " WHERE group_id = $1 AND state IN ('invited', 'active')",
        id);
    if (count_rows[0]["n"].as<std::int64_t>() >=
        ctx.config.group_max_members) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "group is full"));
        return;
    }

    ctx.db->execSqlSync(
        "INSERT INTO group_members (group_id, user_id, role, state,"
        " key_version_seen, updated_at) VALUES ($1, $2, 'member', 'invited',"
        " 0, $3)",
        id, target_id, now);
    callback(json_response(
        drogon::k201Created,
        json{{"member", json{{"falcon_id", target_falcon_id},
                             {"state", "invited"}}}}));
}

void ShareGroupController::accept_invitation(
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

    GroupRow group;
    if (!load_group(ctx, id, group)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "group not found"));
        return;
    }
    MemberRow member;
    if (!load_member(ctx, id, auth->user_id, member)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "no invitation for this group"));
        return;
    }
    if (member.state != "invited") {
        callback(error_response(drogon::k409Conflict, "friend_state",
                                "not invited"));
        return;
    }

    ctx.db->execSqlSync(
        "UPDATE group_members SET state = 'active', updated_at = $1"
        " WHERE group_id = $2 AND user_id = $3",
        now, id, auth->user_id);
    // 成员变更 → 权限版本递增（F18；他端凭 version 变化刷新）
    ctx.db->execSqlSync(
        "UPDATE share_groups SET permission_version ="
        " permission_version + 1 WHERE id = $1",
        id);
    callback(json_response(drogon::k200OK, json{{"state", "active"}}));
}

void ShareGroupController::remove_member(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback,
    std::int64_t id, const std::string& falcon_id)
{
    ServiceContext& ctx = service_context();
    const std::int64_t now = ctx.clock->now_s();
    drogon::HttpResponsePtr err;
    const auto auth = authenticate_request(ctx, req, err);
    if (!auth) {
        callback(err);
        return;
    }

    GroupRow group;
    if (!load_group(ctx, id, group)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "group not found"));
        return;
    }
    if (group.owner_id != auth->user_id) {
        callback(forbidden());
        return;
    }
    const std::string target_falcon_id = normalize_falcon_id(falcon_id);
    if (target_falcon_id == normalize_falcon_id(auth->falcon_id)) {
        // owner 不可移除自己（§3.6）
        callback(forbidden());
        return;
    }
    std::int64_t target_id = 0;
    if (!lookup_user(ctx, target_falcon_id, target_id)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "falcon_id not found"));
        return;
    }
    MemberRow member;
    if (!load_member(ctx, id, target_id, member)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "not a member"));
        return;
    }
    if (member.state == "revoked") {
        // 幂等重复撤销：不改版本
        callback(no_content_response());
        return;
    }

    ctx.db->execSqlSync(
        "UPDATE group_members SET state = 'revoked', updated_at = $1"
        " WHERE group_id = $2 AND user_id = $3",
        now, id, target_id);
    ctx.db->execSqlSync(
        "UPDATE share_groups SET permission_version ="
        " permission_version + 1 WHERE id = $1",
        id);
    callback(no_content_response());
}

void ShareGroupController::put_permissions(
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

    GroupRow group;
    if (!load_group(ctx, id, group)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "group not found"));
        return;
    }
    if (group.owner_id != auth->user_id) {
        callback(forbidden());
        return;
    }

    const auto body = parse_json_body(req);
    if (!body.has_value() || !body->is_object()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "permissions object required"));
        return;
    }
    static const char* const kinds[] = {"files", "downloads", "dictionary"};
    int provided = 0;
    for (const char* kind : kinds) {
        if (!body->contains(kind)) {
            continue;
        }
        if (!(*body)[kind].is_boolean()) {
            callback(error_response(drogon::k400BadRequest, "invalid_request",
                                    std::string(kind) + " must be boolean"));
            return;
        }
        ++provided;
        ctx.db->execSqlSync(
            "INSERT INTO group_permissions (group_id, kind, allowed)"
            " VALUES ($1, $2, $3) ON CONFLICT (group_id, kind)"
            " DO UPDATE SET allowed = EXCLUDED.allowed",
            id, std::string(kind),
            (*body)[kind].get<bool>() ? 1 : 0);
    }
    if (provided == 0) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "no known permission kind provided"));
        return;
    }

    ctx.db->execSqlSync(
        "UPDATE share_groups SET permission_version ="
        " permission_version + 1 WHERE id = $1",
        id);
    const auto rows = ctx.db->execSqlSync(
        "SELECT permission_version FROM share_groups WHERE id = $1 LIMIT 1",
        id);
    callback(json_response(
        drogon::k200OK,
        json{{"permission_version",
              rows[0]["permission_version"].as<std::int64_t>()}}));
}

void ShareGroupController::create_key_version(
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

    GroupRow group;
    if (!load_group(ctx, id, group)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "group not found"));
        return;
    }
    if (group.owner_id != auth->user_id) {
        callback(forbidden());
        return;
    }

    const auto recipients = recipients_of(ctx, id);
    if (recipients.empty()) {
        callback(error_response(drogon::k409Conflict, "no_key_recipients",
                                "group has no active bound devices"));
        return;
    }

    const auto body = parse_json_body(req);
    if (!body.has_value() || !body->is_object() ||
        !body->contains("device_id") ||
        !(*body)["device_id"].is_number_integer()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "bound owner device_id is required"));
        return;
    }
    const std::int64_t leader_device_id =
        (*body)["device_id"].get<std::int64_t>();
    if (leader_device_id <= 0) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "device_id must be a positive integer"));
        return;
    }
    const auto owner_device = ctx.db->execSqlSync(
        "SELECT id FROM devices WHERE id = $1 AND user_id = $2"
        " AND state = 'bound' LIMIT 1",
        leader_device_id, auth->user_id);
    if (owner_device.empty()) {
        callback(forbidden());
        return;
    }

    // 已有未完成的新版本 → 返回原版本与当前 recipient 清单。桌面端可能
    // 在本地安全存储或上传 wraps 时失败；允许它恢复同一 epoch。桌面端
    // 从 OS keychain 读回已保存的组密钥并重新包装当前 recipient 清单。
    const auto pending = ctx.db->execSqlSync(
        "SELECT key_version FROM group_keys"
        " WHERE group_id = $1 AND key_version > $2"
        " ORDER BY key_version DESC LIMIT 1",
        id, group.key_version);
    if (std::none_of(recipients.begin(), recipients.end(),
                     [&](const Recipient& recipient) {
                         return recipient.device_id == leader_device_id;
                     })) {
        callback(forbidden());
        return;
    }

    std::int64_t new_version = pending.empty()
        ? group.key_version + 1
        : pending[0]["key_version"].as<std::int64_t>();
    if (pending.empty()) {
        ctx.db->execSqlSync(
            "INSERT INTO group_keys (group_id, key_version, created_by,"
            " created_at) VALUES ($1, $2, $3, $4)"
            " ON CONFLICT (group_id, key_version) DO NOTHING",
            id, new_version, auth->user_id, now);
        const auto created = ctx.db->execSqlSync(
            "SELECT key_version FROM group_keys WHERE group_id = $1"
            " AND key_version > $2 ORDER BY key_version DESC LIMIT 1",
            id, group.key_version);
        if (created.empty()) {
            callback(error_response(drogon::k409Conflict,
                                    "key_rotation_conflict",
                                    "could not create pending key version"));
            return;
        }
        new_version = created[0]["key_version"].as<std::int64_t>();
    }

    // First writer claims an unowned epoch. A different live leader must
    // wait; revoking the old device permits a new bound owner device to take
    // over the same epoch and rewrap the complete current recipient set.
    ctx.db->execSqlSync(
        "INSERT INTO group_key_rotation_leases"
        " (group_id, key_version, device_id, created_at)"
        " VALUES ($1, $2, $3, $4)"
        " ON CONFLICT (group_id, key_version) DO NOTHING",
        id, new_version, leader_device_id, now);
    auto lease = ctx.db->execSqlSync(
        "SELECT device_id FROM group_key_rotation_leases"
        " WHERE group_id = $1 AND key_version = $2 LIMIT 1",
        id, new_version);
    if (!lease.empty() &&
        lease[0]["device_id"].as<std::int64_t>() != leader_device_id) {
        ctx.db->execSqlSync(
            "UPDATE group_key_rotation_leases"
            " SET device_id = $1, created_at = $2"
            " WHERE group_id = $3 AND key_version = $4"
            " AND NOT EXISTS (SELECT 1 FROM devices old_leader"
            " WHERE old_leader.id = group_key_rotation_leases.device_id"
            " AND old_leader.state = 'bound')",
            leader_device_id, now, id, new_version);
        lease = ctx.db->execSqlSync(
            "SELECT device_id FROM group_key_rotation_leases"
            " WHERE group_id = $1 AND key_version = $2 LIMIT 1",
            id, new_version);
    }
    if (lease.empty() ||
        lease[0]["device_id"].as<std::int64_t>() != leader_device_id) {
        callback(error_response(drogon::k409Conflict,
                                "key_rotation_in_progress",
                                "another bound owner device leads this rotation"));
        return;
    }

    json list = json::array();
    for (const auto& r : recipients) {
        list.push_back(json{{"device_id", r.device_id},
                            {"x25519_pub", x25519_wire(r.x25519_hex)}});
    }
    callback(json_response(drogon::k201Created,
                           json{{"key_version", new_version},
                                {"recipients", list}}));
}

void ShareGroupController::distribute_wraps(
    const drogon::HttpRequestPtr& req,
    std::function<void(const drogon::HttpResponsePtr&)>&& callback,
    std::int64_t id, std::int64_t version)
{
    ServiceContext& ctx = service_context();
    drogon::HttpResponsePtr err;
    const auto auth = authenticate_request(ctx, req, err);
    if (!auth) {
        callback(err);
        return;
    }

    GroupRow group;
    if (!load_group(ctx, id, group)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "group not found"));
        return;
    }
    if (group.owner_id != auth->user_id) {
        callback(forbidden());
        return;
    }
    const auto body = parse_json_body(req);
    if (!body.has_value() || !body->is_object() ||
        !body->contains("rotation_device_id") ||
        !(*body)["rotation_device_id"].is_number_integer()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "rotation_device_id is required"));
        return;
    }
    const std::int64_t leader_device_id =
        (*body)["rotation_device_id"].get<std::int64_t>();
    if (leader_device_id <= 0) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "rotation_device_id must be positive"));
        return;
    }
    const auto owner_device = ctx.db->execSqlSync(
        "SELECT id FROM devices WHERE id = $1 AND user_id = $2"
        " AND state = 'bound' LIMIT 1",
        leader_device_id, auth->user_id);
    if (owner_device.empty()) {
        callback(forbidden());
        return;
    }
    const auto lease = ctx.db->execSqlSync(
        "SELECT device_id FROM group_key_rotation_leases"
        " WHERE group_id = $1 AND key_version = $2 LIMIT 1",
        id, version);
    if (lease.empty() ||
        lease[0]["device_id"].as<std::int64_t>() != leader_device_id) {
        callback(error_response(drogon::k409Conflict,
                                "key_rotation_leader_changed",
                                "this device no longer leads the rotation"));
        return;
    }
    const auto key_rows = ctx.db->execSqlSync(
        "SELECT key_version FROM group_keys"
        " WHERE group_id = $1 AND key_version = $2 LIMIT 1",
        id, version);
    if (key_rows.empty()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "unknown key version"));
        return;
    }

    if (!body->contains("wraps") ||
        !(*body)["wraps"].is_array()) {
        callback(error_response(drogon::k400BadRequest, "invalid_request",
                                "wraps array required"));
        return;
    }

    const auto recipients = recipients_of(ctx, id);
    std::map<std::int64_t, std::string> submitted;
    for (const auto& item : (*body)["wraps"]) {
        if (!item.is_object() || !item.contains("device_id") ||
            !item["device_id"].is_number_integer() ||
            !item.contains("wrapped_key") ||
            !item["wrapped_key"].is_string() ||
            item["wrapped_key"].get<std::string>().empty()) {
            callback(error_response(drogon::k400BadRequest, "invalid_request",
                                    "each wrap needs device_id and"
                                    " non-empty wrapped_key"));
            return;
        }
        const std::int64_t device_id =
            item["device_id"].get<std::int64_t>();
        const bool is_recipient = std::any_of(
            recipients.begin(), recipients.end(),
            [&](const Recipient& r) { return r.device_id == device_id; });
        if (!is_recipient) {
            callback(error_response(drogon::k400BadRequest, "invalid_request",
                                    "device is not a current recipient"));
            return;
        }
        const auto inserted = submitted.emplace(
            device_id, item["wrapped_key"].get<std::string>());
        if (!inserted.second) {
            callback(error_response(drogon::k400BadRequest, "invalid_request",
                                    "duplicate device_id in wraps"));
            return;
        }
    }
    if (submitted.size() != recipients.size()) {
        callback(error_response(drogon::k409Conflict, "incomplete_key_wraps",
                                "wraps must cover every current recipient"));
        return;
    }
    for (const auto& recipient : recipients) {
        if (submitted.find(recipient.device_id) == submitted.end()) {
            callback(error_response(drogon::k409Conflict, "incomplete_key_wraps",
                                    "recipient set changed; refresh recipients"));
            return;
        }
    }

    for (const auto& [device_id, wrapped_key] : submitted) {
        const auto write = ctx.db->execSqlSync(
            "INSERT INTO group_key_wraps (group_id, key_version, device_id,"
            " wrapped_key) SELECT $1, $2, $3, $4 WHERE EXISTS ("
            " SELECT 1 FROM group_key_rotation_leases l"
            " JOIN devices d ON d.id = l.device_id"
            " WHERE l.group_id = $1 AND l.key_version = $2"
            " AND l.device_id = $5 AND d.state = 'bound')"
            " ON CONFLICT (group_id, key_version, device_id)"
            " DO UPDATE SET wrapped_key = EXCLUDED.wrapped_key"
            " WHERE EXISTS (SELECT 1 FROM group_key_rotation_leases l"
            " JOIN devices d ON d.id = l.device_id"
            " WHERE l.group_id = $1 AND l.key_version = $2"
            " AND l.device_id = $5 AND d.state = 'bound')",
            id, version, device_id, wrapped_key, leader_device_id);
        if (write.affectedRows() == 0) {
            callback(error_response(drogon::k409Conflict,
                                    "key_rotation_leader_changed",
                                    "this device no longer leads the rotation"));
            return;
        }
    }

    // 重查当前 recipient 集合，避免两阶段之间成员/设备发生变化时
    // 把尚未覆盖完整的 key epoch 提前标记为生效。
    const auto current_recipients = recipients_of(ctx, id);
    bool effective = !current_recipients.empty() &&
                     current_recipients.size() == submitted.size();
    for (const auto& recipient : current_recipients) {
        if (submitted.find(recipient.device_id) == submitted.end()) {
            effective = false;
            break;
        }
        const auto covered = ctx.db->execSqlSync(
            "SELECT 1 FROM group_key_wraps"
            " WHERE group_id = $1 AND key_version = $2 AND device_id = $3"
            " LIMIT 1",
            id, version, recipient.device_id);
        if (covered.empty()) {
            effective = false;
            break;
        }
    }
    const auto current_lease = ctx.db->execSqlSync(
        "SELECT 1 FROM group_key_rotation_leases l"
        " JOIN devices d ON d.id = l.device_id"
        " WHERE l.group_id = $1 AND l.key_version = $2"
        " AND l.device_id = $3 AND d.state = 'bound' LIMIT 1",
        id, version, leader_device_id);
    if (current_lease.empty()) {
        callback(error_response(drogon::k409Conflict,
                                "key_rotation_leader_changed",
                                "this device no longer leads the rotation"));
        return;
    }
    if (effective) {
        // 所有当前 active bound 设备都已有包装 → 该版本生效
        ctx.db->execSqlSync(
            "UPDATE share_groups SET key_version = $1"
            " WHERE id = $2 AND key_version < $1 AND EXISTS ("
            " SELECT 1 FROM group_key_rotation_leases l"
            " JOIN devices d ON d.id = l.device_id"
            " WHERE l.group_id = $2 AND l.key_version = $1"
            " AND l.device_id = $3 AND d.state = 'bound')",
            version, id, leader_device_id);
        const auto finalized = ctx.db->execSqlSync(
            "SELECT key_version FROM share_groups WHERE id = $1 LIMIT 1", id);
        effective = !finalized.empty() &&
                    finalized[0]["key_version"].as<std::int64_t>() >= version;
        if (!effective) {
            callback(error_response(drogon::k409Conflict,
                                    "key_rotation_leader_changed",
                                    "rotation leadership changed before activation"));
            return;
        }
    }
    callback(json_response(drogon::k200OK,
                           json{{"distributed", submitted.size()},
                                {"effective", effective}}));
}

void ShareGroupController::get_current_key(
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

    GroupRow group;
    if (!load_group(ctx, id, group)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "group not found"));
        return;
    }
    MemberRow member;
    if (!load_member(ctx, id, auth->user_id, member) ||
        member.state != "active") {
        // 非成员 / revoked / invited 一律 403（泛化，不泄露成员关系）
        callback(forbidden());
        return;
    }
    if (group.key_version <= 0) {
        callback(forbidden()); // 尚无已生效组密钥
        return;
    }

    // Return the copy for the requesting bound device. The optional query is
    // retained for older clients; new desktop clients always specify it so a
    // multi-device account never unwraps another device's envelope.
    const std::string requested_device = req->getParameter("device_id");
    std::int64_t device_id = 0;
    if (!requested_device.empty()) {
        const auto parsed = std::from_chars(
            requested_device.data(),
            requested_device.data() + requested_device.size(), device_id);
        if (parsed.ec != std::errc{} ||
            parsed.ptr != requested_device.data() + requested_device.size() ||
            device_id <= 0) {
            callback(error_response(drogon::k400BadRequest, "invalid_request",
                                    "device_id must be a positive integer"));
            return;
        }
    }
    const auto rows = ctx.db->execSqlSync(
        "SELECT w.device_id, w.key_version, w.wrapped_key"
        " FROM group_key_wraps w JOIN devices d ON d.id = w.device_id"
        " WHERE w.group_id = $1 AND w.key_version = $2"
        "   AND d.user_id = $3 AND d.state = 'bound'"
        "   AND ($4 = 0 OR d.id = $4)"
        " ORDER BY d.id LIMIT 1",
        id, group.key_version, auth->user_id, device_id);
    if (rows.empty()) {
        callback(forbidden());
        return;
    }
    callback(json_response(
        drogon::k200OK,
        json{{"device_id", rows[0]["device_id"].as<std::int64_t>()},
             {"key_version", rows[0]["key_version"].as<std::int64_t>()},
             {"wrapped_key", rows[0]["wrapped_key"].as<std::string>()}}));
}

void ShareGroupController::delete_group(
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

    GroupRow group;
    if (!load_group(ctx, id, group)) {
        callback(error_response(drogon::k404NotFound, "not_found",
                                "group not found"));
        return;
    }
    if (group.owner_id != auth->user_id) {
        callback(forbidden());
        return;
    }

    ctx.db->execSqlSync("DELETE FROM group_key_wraps WHERE group_id = $1", id);
    ctx.db->execSqlSync(
        "DELETE FROM group_key_rotation_leases WHERE group_id = $1", id);
    ctx.db->execSqlSync("DELETE FROM group_keys WHERE group_id = $1", id);
    ctx.db->execSqlSync("DELETE FROM group_permissions WHERE group_id = $1",
                        id);
    ctx.db->execSqlSync("DELETE FROM group_members WHERE group_id = $1", id);
    ctx.db->execSqlSync("DELETE FROM share_groups WHERE id = $1", id);
    callback(no_content_response());
}

} // namespace falcon::accountd
