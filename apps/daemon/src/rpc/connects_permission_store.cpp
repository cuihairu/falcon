#include "rpc/connects_permission_store.hpp"

#include <cctype>
#include <chrono>
#include <random>
#include <stdexcept>

namespace falcon::daemon::rpc {
namespace {

std::string to_hex(const std::uint8_t* data, std::size_t len)
{
    static const char* kHex = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHex[data[i] >> 4]);
        out.push_back(kHex[data[i] & 0x0f]);
    }
    return out;
}

bool from_hex(const std::string& hex, std::uint8_t* out, std::size_t len)
{
    if (hex.size() != len * 2) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (std::size_t i = 0; i < len; ++i) {
        const int hi = nib(hex[i * 2]);
        const int lo = nib(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<std::uint8_t>((hi << 4) | lo);
    }
    return true;
}

} // namespace

ConnectsPermissionStore::ConnectsPermissionStore(std::function<std::int64_t()> now)
    : now_(now ? std::move(now)
               : [] {
                     return std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
                 })
    , roster_(falcon::connects::GroupPublicKey{})
{
    // Drop-in for the legacy store: issue with a per-instance random identity
    // until the owner injects its persistent one via set_identity().
    std::array<std::uint8_t, 32> seed{};
    for (auto& byte : seed) {
        byte = static_cast<std::uint8_t>(std::random_device{}() & 0xff);
    }
    falcon::connects::DeviceIdentity identity;
    if (falcon::connects::identity_from_seed(seed, identity)) {
        identity_ = identity;
        roster_ = falcon::connects::GroupRoster(identity.public_key);
        roster_.bootstrap({identity.public_key});
    }
}

void ConnectsPermissionStore::set_identity(falcon::connects::DeviceIdentity identity)
{
    std::lock_guard<std::mutex> lock(mutex_);
    identity_ = identity;
    roster_ = falcon::connects::GroupRoster(identity.public_key);
    roster_.bootstrap({identity.public_key});
}

std::string ConnectsPermissionStore::norm_id(const std::string& value)
{
    std::string out = value;
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

falcon::connects::GroupPublicKey ConnectsPermissionStore::key_from_device_id(
    const std::string& device_id)
{
    falcon::connects::GroupPublicKey key{};
    from_hex(norm_id(device_id), key.data(), key.size());
    return key;
}

falcon::connects::Capability ConnectsPermissionStore::to_connect_capability(
    falcon::net::DeviceCapability capability)
{
    switch (capability) {
        case falcon::net::DeviceCapability::kSync:
            return falcon::connects::Capability::kSync;
        case falcon::net::DeviceCapability::kFileTransfer:
            return falcon::connects::Capability::kFileTransfer;
        case falcon::net::DeviceCapability::kNasTaskManage:
            return falcon::connects::Capability::kTaskControl;
        case falcon::net::DeviceCapability::kStorageBrowse:
            return falcon::connects::Capability::kStorageBrowse;
    }
    return falcon::connects::Capability::kNone;
}

bool ConnectsPermissionStore::issue_record_locked(
    falcon::connects::PermissionRecordKind kind,
    const falcon::connects::GroupPublicKey& subject,
    falcon::connects::Capability capability)
{
    falcon::connects::PermissionRecord record;
    if (!falcon::connects::make_permission_record(
            identity_, kind, subject, capability, next_sequence_, record)) {
        return false;
    }
    if (!store_.apply(record, roster_)) {
        return false;
    }
    ++next_sequence_;
    return true;
}

falcon::net::PermissionChange ConnectsPermissionStore::grant(
    const std::string& peer_id, falcon::net::DeviceCapability capability,
    const std::string& actor_id)
{
    const std::string peer = norm_id(peer_id);
    const std::string actor = norm_id(actor_id);
    if (peer.empty() || actor.empty()) {
        throw std::invalid_argument("peer and actor are required");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const GrantKey key{peer, capability};
    if (grants_.count(key) != 0) {
        throw std::invalid_argument("capability already granted to peer");
    }
    if (!issue_record_locked(falcon::connects::PermissionRecordKind::kGrant,
                             key_from_device_id(peer),
                             to_connect_capability(capability))) {
        throw std::runtime_error("failed to sign permission grant record");
    }
    falcon::net::DeviceGrant entry;
    entry.peer_id = peer;
    entry.capability = capability;
    entry.granted_at = now_();
    entry.granted_by = actor;
    grants_[key] = entry;
    version_ += 1;

    falcon::net::PermissionChange change;
    change.op = falcon::net::PermissionChange::Op::kGrant;
    change.peer_id = peer;
    change.capability = capability;
    change.version = version_;
    change.actor_id = actor;
    change.at = entry.granted_at;
    return change;
}

falcon::net::PermissionChange ConnectsPermissionStore::revoke(
    const std::string& peer_id, falcon::net::DeviceCapability capability,
    const std::string& actor_id)
{
    const std::string peer = norm_id(peer_id);
    const std::string actor = norm_id(actor_id);
    if (peer.empty() || actor.empty()) {
        throw std::invalid_argument("peer and actor are required");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const GrantKey key{peer, capability};
    if (grants_.count(key) == 0) {
        throw std::invalid_argument("capability not granted to peer");
    }
    // connects kRevoke records carry kNone capabilities by contract.
    if (!issue_record_locked(falcon::connects::PermissionRecordKind::kRevoke,
                             key_from_device_id(peer),
                             falcon::connects::Capability::kNone)) {
        throw std::runtime_error("failed to sign permission revoke record");
    }
    const auto at = now_();
    grants_.erase(key);
    version_ += 1;

    falcon::net::PermissionChange change;
    change.op = falcon::net::PermissionChange::Op::kRevoke;
    change.peer_id = peer;
    change.capability = capability;
    change.version = version_;
    change.actor_id = actor;
    change.at = at;
    return change;
}

bool ConnectsPermissionStore::check(const std::string& peer_id,
                                    falcon::net::DeviceCapability capability) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    // Exact capability match, default deny; revocation applies immediately.
    return grants_.count(GrantKey{norm_id(peer_id), capability}) != 0;
}

falcon::net::ApplyPermissionStatus ConnectsPermissionStore::apply_remote_change(
    const falcon::net::PermissionChange& change)
{
    if (change.version <= 0 || change.actor_id.empty()) {
        return falcon::net::ApplyPermissionStatus::kMalformed;
    }
    if (change.op != falcon::net::PermissionChange::Op::kGrant
            && change.op != falcon::net::PermissionChange::Op::kRevoke) {
        return falcon::net::ApplyPermissionStatus::kMalformed;
    }
    falcon::net::PermissionChange normalized = change;
    normalized.peer_id = norm_id(change.peer_id);
    normalized.actor_id = norm_id(change.actor_id);
    if (normalized.peer_id.empty()) {
        return falcon::net::ApplyPermissionStatus::kMalformed;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (change.version <= version_) {
        return falcon::net::ApplyPermissionStatus::kDuplicate;
    }
    if (change.version > version_ + 1) {
        return falcon::net::ApplyPermissionStatus::kGap;
    }
    const GrantKey key{normalized.peer_id, normalized.capability};
    const bool present = grants_.count(key) != 0;
    if (change.op == falcon::net::PermissionChange::Op::kGrant ? present : !present) {
        return falcon::net::ApplyPermissionStatus::kMalformed;
    }

    if (change.op == falcon::net::PermissionChange::Op::kGrant) {
        falcon::net::DeviceGrant entry;
        entry.peer_id = normalized.peer_id;
        entry.capability = normalized.capability;
        entry.granted_at = change.at;
        entry.granted_by = normalized.actor_id;
        grants_[key] = entry;
    } else {
        grants_.erase(key);
    }
    version_ = change.version;
    return falcon::net::ApplyPermissionStatus::kApplied;
}

std::vector<falcon::net::DeviceGrant> ConnectsPermissionStore::grants() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<falcon::net::DeviceGrant> out;
    out.reserve(grants_.size());
    for (const auto& [_, grant] : grants_) out.push_back(grant);
    return out;
}

ConnectsPermissionStore::Snapshot ConnectsPermissionStore::snapshot() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    Snapshot out;
    out.version = version_;
    out.grants.reserve(grants_.size());
    for (const auto& [_, grant] : grants_) out.grants.push_back(grant);
    return out;
}

void ConnectsPermissionStore::import_snapshot(const Snapshot& snap)
{
    std::lock_guard<std::mutex> lock(mutex_);
    grants_.clear();
    for (const auto& grant : snap.grants) {
        grants_[GrantKey{grant.peer_id, grant.capability}] = grant;
    }
    version_ = snap.version;
}

} // namespace falcon::daemon::rpc
