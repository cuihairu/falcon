/**
 * @file device_permission.cpp
 * @brief 按设备授权实现——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "falcon/protocols/net/device_permission.hpp"

#include <cctype>
#include <chrono>
#include <stdexcept>
#include <utility>

namespace falcon::net {
namespace {

std::string norm_id(const std::string& id)
{
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

/// 设备码约定（device_group.hpp）：64 位小写 hex（Ed25519 公钥）
bool is_valid_device_id(const std::string& id)
{
    if (id.size() != 64) {
        return false;
    }
    for (char c : id) {
        if (hex_value(c) < 0) {
            return false;
        }
    }
    return true;
}

bool capability_in_range(DeviceCapability capability)
{
    return capability >= DeviceCapability::kSync
           && capability <= DeviceCapability::kStorageBrowse;
}

} // namespace

/* ------------------------------------------------------------------ */
/* DevicePermissionStore                                               */
/* ------------------------------------------------------------------ */

DevicePermissionStore::DevicePermissionStore(std::function<std::int64_t()> now)
    : now_(now ? std::move(now)
               : [] {
                     return std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
                 })
{
}

PermissionChange DevicePermissionStore::grant(const std::string& peer_id,
                                              DeviceCapability capability,
                                              const std::string& actor_id)
{
    const std::string peer = norm_id(peer_id);
    if (!is_valid_device_id(peer)) {
        throw std::invalid_argument("invalid peer device id: " + peer_id);
    }
    if (!capability_in_range(capability)) {
        throw std::invalid_argument("invalid capability");
    }
    const std::string actor = norm_id(actor_id);
    if (actor.empty()) {
        throw std::invalid_argument("empty actor");
    }

    const std::int64_t at = now_();
    std::lock_guard<std::mutex> lock(mutex_);
    const auto key = std::make_pair(peer, capability);
    if (grants_.count(key) != 0) {
        throw std::invalid_argument("grant already present: " + peer);
    }

    DeviceGrant entry;
    entry.peer_id = peer;
    entry.capability = capability;
    entry.granted_at = at;
    entry.granted_by = actor;
    grants_[key] = entry;
    version_ += 1;

    PermissionChange change;
    change.op = PermissionChange::Op::kGrant;
    change.peer_id = peer;
    change.capability = capability;
    change.version = version_;
    change.actor_id = actor;
    change.at = at;
    return change;
}

PermissionChange DevicePermissionStore::revoke(const std::string& peer_id,
                                               DeviceCapability capability,
                                               const std::string& actor_id)
{
    const std::string peer = norm_id(peer_id);
    if (!is_valid_device_id(peer)) {
        throw std::invalid_argument("invalid peer device id: " + peer_id);
    }
    if (!capability_in_range(capability)) {
        throw std::invalid_argument("invalid capability");
    }
    const std::string actor = norm_id(actor_id);
    if (actor.empty()) {
        throw std::invalid_argument("empty actor");
    }

    const std::int64_t at = now_();
    std::lock_guard<std::mutex> lock(mutex_);
    const auto key = std::make_pair(peer, capability);
    if (grants_.erase(key) == 0) {
        throw std::invalid_argument("grant not present: " + peer);
    }
    version_ += 1;

    PermissionChange change;
    change.op = PermissionChange::Op::kRevoke;
    change.peer_id = peer;
    change.capability = capability;
    change.version = version_;
    change.actor_id = actor;
    change.at = at;
    return change;
}

bool DevicePermissionStore::check(const std::string& peer_id,
                                  DeviceCapability capability) const
{
    // default-deny：peer 非法即拒，不进锁
    if (!is_valid_device_id(norm_id(peer_id))) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return grants_.count(std::make_pair(norm_id(peer_id), capability)) != 0;
}

std::vector<DeviceGrant> DevicePermissionStore::grants() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DeviceGrant> out;
    out.reserve(grants_.size());
    for (const auto& kv : grants_) {
        out.push_back(kv.second);
    }
    return out;
}

ApplyPermissionStatus DevicePermissionStore::apply_remote_change(
    const PermissionChange& change)
{
    // 结构校验在锁外（纯字段）；归一化一份入账副本
    if (change.version <= 0 || change.actor_id.empty()) {
        return ApplyPermissionStatus::kMalformed;
    }
    if (change.op != PermissionChange::Op::kGrant
            && change.op != PermissionChange::Op::kRevoke) {
        return ApplyPermissionStatus::kMalformed;
    }
    if (!capability_in_range(change.capability)) {
        return ApplyPermissionStatus::kMalformed;
    }
    PermissionChange normalized = change;
    normalized.peer_id = norm_id(change.peer_id);
    normalized.actor_id = norm_id(change.actor_id);
    if (!is_valid_device_id(normalized.peer_id)) {
        return ApplyPermissionStatus::kMalformed;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    // 版本门：不高于本地 = 重投/旧包（幂等）；跳档 = 缺前置变更
    if (change.version <= version_) {
        return ApplyPermissionStatus::kDuplicate;
    }
    if (change.version > version_ + 1) {
        return ApplyPermissionStatus::kGap;
    }

    const auto key = std::make_pair(normalized.peer_id, normalized.capability);
    // 链自洽性对当前（变更前）授权表校验；不符不入账不推进版本
    const bool present = grants_.count(key) != 0;
    if (change.op == PermissionChange::Op::kGrant ? present : !present) {
        return ApplyPermissionStatus::kMalformed;
    }

    if (change.op == PermissionChange::Op::kGrant) {
        DeviceGrant entry;
        entry.peer_id = normalized.peer_id;
        entry.capability = normalized.capability;
        entry.granted_at = change.at;
        entry.granted_by = normalized.actor_id;
        grants_[key] = entry;
    } else {
        grants_.erase(key);
    }
    version_ = change.version;
    return ApplyPermissionStatus::kApplied;
}

DevicePermissionStore::Snapshot DevicePermissionStore::snapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    Snapshot out;
    out.version = version_;
    out.grants.reserve(grants_.size());
    for (const auto& kv : grants_) {
        out.grants.push_back(kv.second);
    }
    return out;
}

bool DevicePermissionStore::import_snapshot(const Snapshot& state)
{
    // 结构校验在锁外（纯字段）
    if (state.version < 0) {
        return false;
    }
    if (state.version == 0 && !state.grants.empty()) {
        return false;
    }
    std::map<std::pair<std::string, DeviceCapability>, bool> seen;
    for (const DeviceGrant& grant : state.grants) {
        if (!is_valid_device_id(grant.peer_id)
                || !capability_in_range(grant.capability)) {
            return false;
        }
        const auto key = std::make_pair(grant.peer_id, grant.capability);
        if (!seen.emplace(key, true).second) {
            return false;  // 重复 (peer, capability)
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (state.version <= version_) {
        return false;  // 旧快照/同版本：幂等忽略
    }
    grants_.clear();
    for (const DeviceGrant& grant : state.grants) {
        grants_[std::make_pair(grant.peer_id, grant.capability)] = grant;
    }
    version_ = state.version;
    return true;
}

} // namespace falcon::net
