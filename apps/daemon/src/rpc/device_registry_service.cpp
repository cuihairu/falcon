/**
 * @file device_registry_service.cpp
 * @brief 设备组注册中心实现——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "rpc/device_registry_service.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace falcon::daemon::rpc {
namespace {

using json = nlohmann::json;

using falcon::net::DeviceCapability;
using falcon::net::DeviceGrant;
using falcon::net::DeviceGroupState;
using falcon::net::DevicePermissionStore;

constexpr const char* kCapabilityNames[] = {
    "sync", "file_transfer", "nas_task_manage", "storage_browse",
};

std::string capability_to_string(DeviceCapability capability)
{
    const int index = static_cast<int>(capability);
    if (index < 0
        || index >= static_cast<int>(sizeof(kCapabilityNames)
                                     / sizeof(kCapabilityNames[0]))) {
        return {};
    }
    return kCapabilityNames[index];
}

/// 未知能力串返回 false（调用方跳过该条目）
bool capability_from_string(const std::string& name, DeviceCapability& out)
{
    for (int i = 0;
         i < static_cast<int>(sizeof(kCapabilityNames) / sizeof(kCapabilityNames[0]));
         ++i) {
        if (name == kCapabilityNames[i]) {
            out = static_cast<DeviceCapability>(i);
            return true;
        }
    }
    return false;
}

json group_to_json(const DeviceGroupState& state)
{
    json item;
    item["group_id"] = state.group_id;
    item["name"] = state.name;
    item["version"] = state.version;
    item["members"] = json::array();
    for (const auto& member : state.members) {
        json m;
        m["device_id"] = member.device_id;
        m["name"] = member.name;
        m["joined_at"] = member.joined_at;
        m["added_by"] = member.added_by;
        item["members"].push_back(std::move(m));
    }
    return item;
}

/// 结构非法（缺关键字段）返回 false——调用方跳过该组
bool group_from_json(const json& item, DeviceGroupState& out)
{
    if (!item.is_object()) {
        return false;
    }
    out = DeviceGroupState{};
    out.group_id = item.value("group_id", std::string{});
    out.name = item.value("name", std::string{});
    out.version = item.value("version", std::int64_t{0});
    if (out.group_id.empty() || out.version < 0) {
        return false;
    }
    if (!item.contains("members") || !item["members"].is_array()) {
        return false;
    }
    for (const auto& m : item["members"]) {
        if (!m.is_object()) {
            return false;
        }
        falcon::net::GroupMember member;
        member.device_id = m.value("device_id", std::string{});
        member.name = m.value("name", std::string{});
        member.joined_at = m.value("joined_at", std::int64_t{0});
        member.added_by = m.value("added_by", std::string{});
        if (member.device_id.empty()) {
            return false;
        }
        out.members.push_back(std::move(member));
    }
    return true;
}

json grant_to_json(const DeviceGrant& grant)
{
    json item;
    item["peer_id"] = grant.peer_id;
    item["capability"] = capability_to_string(grant.capability);
    item["granted_at"] = grant.granted_at;
    item["granted_by"] = grant.granted_by;
    return item;
}

/// 结构非法（缺字段/未知能力串）返回 false
bool grant_from_json(const json& item, DeviceGrant& out)
{
    if (!item.is_object()) {
        return false;
    }
    out = DeviceGrant{};
    out.peer_id = item.value("peer_id", std::string{});
    if (out.peer_id.empty()) {
        return false;
    }
    if (!capability_from_string(item.value("capability", std::string{}),
                                out.capability)) {
        return false;
    }
    out.granted_at = item.value("granted_at", std::int64_t{0});
    out.granted_by = item.value("granted_by", std::string{});
    return true;
}

json permission_snapshot_to_json(const ConnectsPermissionStore::Snapshot& snap)
{
    json item;
    item["version"] = snap.version;
    item["grants"] = json::array();
    for (const auto& grant : snap.grants) {
        item["grants"].push_back(grant_to_json(grant));
    }
    return item;
}

} // namespace

DeviceRegistryService::DeviceRegistryService(std::string store_path,
                                             std::function<std::int64_t()> now)
    : store_path_(std::move(store_path))
    , now_(now ? std::move(now)
               : [] {
                     return std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
                 })
    , groups_(now_)
    , permissions_(now_)
{
    // DLC-107d: signing identity for locally issued group records (connects).
    falcon::connects::IdentityLoadResult identity_result;
    if (falcon::connects::load_or_create_identity(store_path_ + ".identity",
                                                  identity_result)) {
        groups_.set_identity(identity_result.identity);
        permissions_.set_identity(identity_result.identity);
    }
    load();
}

DeviceGroupState DeviceRegistryService::create_group(const std::string& name,
                                                     const std::string& creator_id,
                                                     const std::string& creator_name)
{
    DeviceGroupState state = groups_.create_group(name, creator_id, creator_name);
    save();
    return state;
}

falcon::net::GroupChange DeviceRegistryService::add_member(
    const std::string& group_id, const falcon::net::GroupMember& member,
    const std::string& actor_id)
{
    falcon::net::GroupChange change = groups_.add_member(group_id, member, actor_id);
    save();
    return change;
}

falcon::net::GroupChange DeviceRegistryService::remove_member(
    const std::string& group_id, const std::string& device_id,
    const std::string& actor_id)
{
    falcon::net::GroupChange change =
        groups_.remove_member(group_id, device_id, actor_id);
    save();
    return change;
}

falcon::net::ApplyChangeStatus DeviceRegistryService::apply_group_change(
    const falcon::net::GroupChange& change)
{
    const falcon::net::ApplyChangeStatus status = groups_.apply_remote_change(change);
    if (status == falcon::net::ApplyChangeStatus::kApplied) {
        save();
    }
    return status;
}

bool DeviceRegistryService::import_group_snapshot(const DeviceGroupState& state)
{
    if (!groups_.import_snapshot(state)) {
        return false;
    }
    save();
    return true;
}

std::vector<DeviceGroupState> DeviceRegistryService::groups() const
{
    return groups_.groups();
}

bool DeviceRegistryService::group_snapshot(const std::string& group_id,
                                           DeviceGroupState& out) const
{
    return groups_.snapshot(group_id, out);
}

falcon::net::PermissionChange DeviceRegistryService::grant(
    const std::string& peer_id, DeviceCapability capability,
    const std::string& actor_id)
{
    falcon::net::PermissionChange change =
        permissions_.grant(peer_id, capability, actor_id);
    save();
    return change;
}

falcon::net::PermissionChange DeviceRegistryService::revoke(
    const std::string& peer_id, DeviceCapability capability,
    const std::string& actor_id)
{
    falcon::net::PermissionChange change =
        permissions_.revoke(peer_id, capability, actor_id);
    save();
    return change;
}

bool DeviceRegistryService::check_permission(const std::string& peer_id,
                                             DeviceCapability capability) const
{
    return permissions_.check(peer_id, capability);
}

falcon::net::ApplyPermissionStatus DeviceRegistryService::apply_permission_change(
    const falcon::net::PermissionChange& change)
{
    const falcon::net::ApplyPermissionStatus status =
        permissions_.apply_remote_change(change);
    if (status == falcon::net::ApplyPermissionStatus::kApplied) {
        save();
    }
    return status;
}

std::vector<DeviceGrant> DeviceRegistryService::grants() const
{
    return permissions_.grants();
}

bool DeviceRegistryService::save()
{
    std::lock_guard<std::mutex> lock(file_mutex_);
    save_locked();
    return true;
}

void DeviceRegistryService::load()
{
    // 仅构造路径调用（store 不可赋值：内部持互斥）；此时无并发
    std::ifstream in(store_path_);
    if (!in) {
        return;  // 无台账 = 尚无组与授权
    }
    json doc;
    try {
        doc = json::parse(in);
    } catch (const json::exception&) {
        return;  // 半截 JSON 按空注册中心（损坏不致命）
    }
    if (!doc.is_object()) {
        return;
    }
    if (doc.contains("groups") && doc["groups"].is_array()) {
        for (const auto& item : doc["groups"]) {
            DeviceGroupState state;
            if (group_from_json(item, state)) {
                groups_.import_snapshot(state);  // 结构校验失败幂等跳过
            }
        }
    }
    if (doc.contains("permissions") && doc["permissions"].is_object()) {
        const json& perms = doc["permissions"];
        ConnectsPermissionStore::Snapshot snap;
        snap.version = perms.value("version", std::int64_t{0});
        if (perms.contains("grants") && perms["grants"].is_array()) {
            for (const auto& item : perms["grants"]) {
                DeviceGrant grant;
                if (grant_from_json(item, grant)) {
                    snap.grants.push_back(std::move(grant));
                }
            }
        }
        permissions_.import_snapshot(snap);
    }
}

void DeviceRegistryService::save_locked()
{
    const std::filesystem::path path(store_path_);
    if (path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    json doc;
    doc["version"] = 1;
    doc["groups"] = json::array();
    for (const auto& state : groups_.groups()) {
        doc["groups"].push_back(group_to_json(state));
    }
    doc["permissions"] = permission_snapshot_to_json(permissions_.snapshot());
    std::ofstream out(store_path_, std::ofstream::trunc);
    if (!out) {
        return;  // 落盘失败不回滚内存态（下次变更再试，同 falcon-pairing 姿态）
    }
    out << doc.dump(2);
}

} // namespace falcon::daemon::rpc
