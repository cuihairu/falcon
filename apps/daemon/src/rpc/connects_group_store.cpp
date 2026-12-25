#include "rpc/connects_group_store.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <random>
#include <set>
#include <stdexcept>

namespace falcon::daemon::rpc {
namespace {

std::string norm_id(const std::string& value)
{
    std::string out = value;
    for (auto& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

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

std::string random_hex(std::size_t bytes)
{
    static std::random_device rd;
    std::string out;
    out.reserve(bytes * 2);
    for (std::size_t i = 0; i < bytes; ++i) {
        const auto byte = static_cast<std::uint8_t>(rd() & 0xff);
        char pair[3];
        std::snprintf(pair, sizeof(pair), "%02x", byte);
        out.append(pair);
    }
    return out;
}

bool member_present(const falcon::net::DeviceGroupState& state, const std::string& id)
{
    return std::any_of(state.members.begin(), state.members.end(),
                       [&](const falcon::net::GroupMember& m) {
                           return m.device_id == id;
                       });
}

void append_field(std::string& out, const std::string& value)
{
    char len[9];
    std::snprintf(len, sizeof(len), "%08zx", value.size());
    out.append(len);
    out.append(value);
}

void append_i64(std::string& out, std::int64_t value)
{
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(value));
    out.append(buf);
}

} // namespace

ConnectsGroupStore::ConnectsGroupStore(std::function<std::int64_t()> now)
    : now_(now ? std::move(now)
               : [] {
                     return std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
                 })
{
}

void ConnectsGroupStore::set_identity(falcon::connects::DeviceIdentity identity)
{
    std::lock_guard<std::mutex> lock(mutex_);
    identity_ = identity;
}

falcon::connects::GroupPublicKey ConnectsGroupStore::key_from_device_id(
    const std::string& device_id)
{
    falcon::connects::GroupPublicKey key{};
    from_hex(norm_id(device_id), key.data(), key.size());
    return key;
}

std::string ConnectsGroupStore::device_id_from_key(
    const falcon::connects::GroupPublicKey& key)
{
    return to_hex(key.data(), key.size());
}

std::string ConnectsGroupStore::fingerprint(const falcon::net::GroupChange& change) const
{
    falcon::net::GroupChange normalized = change;
    normalized.group_id = norm_id(change.group_id);
    normalized.actor_id = norm_id(change.actor_id);
    normalized.member.device_id = norm_id(change.member.device_id);
    std::string out;
    out.push_back(normalized.op == falcon::net::GroupChange::Op::kAdd ? 'A' : 'R');
    append_field(out, normalized.group_id);
    append_i64(out, normalized.version);
    append_field(out, normalized.member.device_id);
    append_field(out, normalized.member.name);
    append_i64(out, normalized.member.joined_at);
    append_field(out, normalized.member.added_by);
    append_field(out, normalized.actor_id);
    return out;
}

falcon::net::DeviceGroupState ConnectsGroupStore::create_group(
    const std::string& name, const std::string& creator_id,
    const std::string& creator_name)
{
    if (name.empty() || creator_id.empty()) {
        throw std::invalid_argument("group name and creator id are required");
    }
    falcon::net::GroupMember creator;
    creator.device_id = norm_id(creator_id);
    creator.name = creator_name;
    creator.joined_at = now_();
    creator.added_by = creator.device_id;

    std::lock_guard<std::mutex> lock(mutex_);
    std::string group_id;
    do {
        group_id = "dg" + random_hex(8);
    } while (groups_.count(group_id) > 0);

    GroupEntry entry;
    entry.state.group_id = group_id;
    entry.state.name = name;
    entry.state.version = 1;
    entry.state.members.push_back(creator);
    entry.next_sequence = 2;  // 创建即第 1 个版本
    // connects roster: local issuer = store identity; creator is the first member.
    entry.roster = std::make_unique<falcon::connects::GroupRoster>(identity_.public_key);
    entry.roster->bootstrap({identity_.public_key,
                             key_from_device_id(creator.device_id)});
    groups_[group_id] = std::move(entry);
    falcon::net::DeviceGroupState out = groups_[group_id].state;
    return out;
}

bool ConnectsGroupStore::issue_record_locked(GroupEntry& entry,
                                             falcon::connects::GroupRecordKind kind,
                                             const std::string& device_id,
                                             falcon::net::GroupChange& out)
{
    falcon::connects::GroupRecord record;
    if (!falcon::connects::make_group_record(identity_, kind,
                                             key_from_device_id(device_id),
                                             entry.next_sequence, record)) {
        return false;
    }
    if (!entry.roster->apply(record)) {
        return false;
    }
    ++entry.next_sequence;
    return true;
}

falcon::net::GroupChange ConnectsGroupStore::add_member(
    const std::string& group_id, const falcon::net::GroupMember& member,
    const std::string& actor_id)
{
    const std::string actor = norm_id(actor_id);
    falcon::net::GroupMember entry = member;
    entry.device_id = norm_id(entry.device_id);
    if (entry.device_id.empty()) {
        throw std::invalid_argument("member device id is required");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(norm_id(group_id));
    if (it == groups_.end()) {
        throw std::invalid_argument("unknown group: " + group_id);
    }
    GroupEntry& ge = it->second;
    if (actor.empty() || !member_present(ge.state, actor)) {
        throw std::invalid_argument("actor is not a member: " + actor);
    }
    if (member_present(ge.state, entry.device_id)) {
        throw std::invalid_argument("member already in group: " + entry.device_id);
    }
    falcon::net::GroupMember stored = entry;
    if (stored.joined_at == 0) stored.joined_at = now_();
    if (stored.added_by.empty()) stored.added_by = actor;
    ge.state.members.push_back(stored);
    ge.state.version += 1;

    falcon::net::GroupChange change;
    change.op = falcon::net::GroupChange::Op::kAdd;
    change.group_id = ge.state.group_id;
    change.version = ge.state.version;
    change.member = stored;
    change.actor_id = actor;
    if (!issue_record_locked(ge, falcon::connects::GroupRecordKind::kAdd,
                             stored.device_id, change)) {
        // connects 拒绝（签发失败）：回滚内存推进
        ge.state.members.pop_back();
        ge.state.version -= 1;
        throw std::runtime_error("failed to sign group add record");
    }
    last_identity_[it->first] = fingerprint(change);
    return change;
}

falcon::net::GroupChange ConnectsGroupStore::remove_member(
    const std::string& group_id, const std::string& device_id,
    const std::string& actor_id)
{
    const std::string actor = norm_id(actor_id);
    const std::string target = norm_id(device_id);

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(norm_id(group_id));
    if (it == groups_.end()) {
        throw std::invalid_argument("unknown group: " + group_id);
    }
    GroupEntry& ge = it->second;
    if (actor.empty() || !member_present(ge.state, actor)) {
        throw std::invalid_argument("actor is not a member: " + actor);
    }
    if (!member_present(ge.state, target)) {
        throw std::invalid_argument("target is not a member: " + target);
    }
    ge.state.members.erase(
        std::remove_if(ge.state.members.begin(), ge.state.members.end(),
                       [&](const falcon::net::GroupMember& m) {
                           return m.device_id == target;
                       }),
        ge.state.members.end());
    ge.state.version += 1;

    falcon::net::GroupChange change;
    change.op = falcon::net::GroupChange::Op::kRemove;
    change.group_id = ge.state.group_id;
    change.version = ge.state.version;
    change.member.device_id = target;
    change.actor_id = actor;
    if (!issue_record_locked(ge, falcon::connects::GroupRecordKind::kRemove,
                             target, change)) {
        throw std::runtime_error("failed to sign group remove record");
    }
    last_identity_[it->first] = fingerprint(change);

    if (ge.state.members.empty()) {
        last_identity_.erase(it->first);
        groups_.erase(it);
    }
    return change;
}

falcon::net::ApplyChangeStatus ConnectsGroupStore::apply_remote_change(
    const falcon::net::GroupChange& change)
{
    if (change.group_id.empty() || change.version <= 0) {
        return falcon::net::ApplyChangeStatus::kMalformed;
    }
    if (change.op != falcon::net::GroupChange::Op::kAdd
            && change.op != falcon::net::GroupChange::Op::kRemove) {
        return falcon::net::ApplyChangeStatus::kMalformed;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(norm_id(change.group_id));
    if (it == groups_.end()) {
        return falcon::net::ApplyChangeStatus::kUnknownGroup;
    }
    GroupEntry& ge = it->second;
    if (change.version < ge.state.version) {
        return falcon::net::ApplyChangeStatus::kDuplicate;
    }
    if (change.version == ge.state.version) {
        const std::string incoming = fingerprint(change);
        const auto lid = last_identity_.find(it->first);
        if (lid != last_identity_.end() && !lid->second.empty()
                && lid->second != incoming) {
            return falcon::net::ApplyChangeStatus::kFork;
        }
        return falcon::net::ApplyChangeStatus::kDuplicate;
    }
    if (change.version > ge.state.version + 1) {
        return falcon::net::ApplyChangeStatus::kGap;
    }
    if (change.op == falcon::net::GroupChange::Op::kAdd
            && norm_id(change.member.device_id).empty()) {
        return falcon::net::ApplyChangeStatus::kMalformed;
    }
    falcon::net::GroupChange normalized = change;
    normalized.actor_id = norm_id(change.actor_id);
    normalized.member.device_id = norm_id(change.member.device_id);
    if (normalized.actor_id.empty() || normalized.member.device_id.empty()) {
        return falcon::net::ApplyChangeStatus::kMalformed;
    }
    if (!member_present(ge.state, normalized.actor_id)) {
        return falcon::net::ApplyChangeStatus::kMalformed;
    }
    const bool target_present = member_present(ge.state, normalized.member.device_id);
    if (change.op == falcon::net::GroupChange::Op::kAdd ? target_present : !target_present) {
        return falcon::net::ApplyChangeStatus::kMalformed;
    }

    // 远端线协议无签名载荷：旧版本/乱序经上面的版本门挡下，重复投递由
    // 同版本指纹裁决——经门的记录才被允许落入成员表。
    if (change.op == falcon::net::GroupChange::Op::kAdd) {
        ge.state.members.push_back(normalized.member);
    } else {
        ge.state.members.erase(
            std::remove_if(ge.state.members.begin(), ge.state.members.end(),
                           [&](const falcon::net::GroupMember& m) {
                               return m.device_id == normalized.member.device_id;
                           }),
            ge.state.members.end());
    }
    ge.state.version = change.version;
    last_identity_[it->first] = fingerprint(normalized);
    if (ge.state.members.empty()) {
        last_identity_.erase(it->first);
        groups_.erase(it);
    }
    return falcon::net::ApplyChangeStatus::kApplied;
}

bool ConnectsGroupStore::import_snapshot(const falcon::net::DeviceGroupState& state)
{
    if (state.group_id.empty() || state.name.empty() || state.version <= 0
            || state.members.empty()) {
        return false;
    }
    std::set<std::string> seen;
    for (const auto& m : state.members) {
        if (m.device_id.empty()) return false;
        if (!seen.insert(m.device_id).second) return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(norm_id(state.group_id));
    if (it != groups_.end()) {
        if (state.version < it->second.state.version) {
            return false;
        }
        if (state.version == it->second.state.version) {
            // 同版本整表必须逐字节一致——分叉快照不改写（DDC-012 姿态）
            const auto equal = [](const std::vector<falcon::net::GroupMember>& a,
                                const std::vector<falcon::net::GroupMember>& b) {
                if (a.size() != b.size()) return false;
                for (std::size_t i = 0; i < a.size(); ++i) {
                    if (a[i].device_id != b[i].device_id || a[i].name != b[i].name
                        || a[i].joined_at != b[i].joined_at || a[i].added_by != b[i].added_by) {
                        return false;
                    }
                }
                return true;
            };
            return equal(it->second.state.members, state.members);
        }
    }
    GroupEntry entry;
    entry.state = state;
    entry.next_sequence = static_cast<std::uint64_t>(state.version) + 1;
    entry.roster = std::make_unique<falcon::connects::GroupRoster>(identity_.public_key);
    std::vector<falcon::connects::GroupPublicKey> members{identity_.public_key};
    for (const auto& m : state.members) {
        members.push_back(key_from_device_id(m.device_id));
    }
    entry.roster->bootstrap(members);
    groups_[norm_id(state.group_id)] = std::move(entry);
    last_identity_.erase(norm_id(state.group_id));
    return true;
}

std::vector<falcon::net::DeviceGroupState> ConnectsGroupStore::groups() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<falcon::net::DeviceGroupState> out;
    out.reserve(groups_.size());
    for (const auto& [_, entry] : groups_) out.push_back(entry.state);
    return out;
}

bool ConnectsGroupStore::snapshot(const std::string& group_id,
                                  falcon::net::DeviceGroupState& out) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(norm_id(group_id));
    if (it == groups_.end()) return false;
    out = it->second.state;
    return true;
}

std::string ConnectsGroupStore::last_change_identity(const std::string& group_id) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = last_identity_.find(norm_id(group_id));
    return it == last_identity_.end() ? std::string() : it->second;
}

} // namespace falcon::daemon::rpc
