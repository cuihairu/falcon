#include <falcon/connects/group.hpp>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace falcon::connects {
namespace {

std::string key_of(const GroupPublicKey& public_key) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(public_key.size() * 2);
    for (auto byte : public_key) {
        out += digits[byte >> 4];
        out += digits[byte & 0x0F];
    }
    return out;
}  // GCOVR_EXCL_LINE

bool is_zero(const GroupPublicKey& public_key) {
    return std::all_of(public_key.begin(), public_key.end(),
                       [](std::uint8_t byte) { return byte == 0; });
}

void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

void append_u64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

std::vector<std::uint8_t> record_body(const GroupRecord& record) {
    std::vector<std::uint8_t> out;
    out.reserve(4 + 8 + 1 + 2 * kIdentityKeyBytes);
    append_u32(out, record.version);
    append_u64(out, record.sequence);
    out.push_back(static_cast<std::uint8_t>(record.kind));
    out.insert(out.end(), record.issuer_public_key.begin(),
               record.issuer_public_key.end());
    out.insert(out.end(), record.subject_public_key.begin(),
               record.subject_public_key.end());
    return out;
}  // GCOVR_EXCL_LINE

bool contains(const std::vector<GroupPublicKey>& members,
              const GroupPublicKey& public_key) {
    return std::find(members.begin(), members.end(), public_key)
           != members.end();
}

}  // namespace

bool make_group_record(const DeviceIdentity& issuer, GroupRecordKind kind,
                       const GroupPublicKey& subject_public_key,
                       std::uint64_t sequence, GroupRecord& out) {
    if (sequence == 0 || is_zero(subject_public_key)
        || (kind != GroupRecordKind::kAdd && kind != GroupRecordKind::kRemove)) {
        return false;
    }
    out.version = kGroupRecordVersion;
    out.sequence = sequence;
    out.kind = kind;
    out.issuer_public_key = issuer.public_key;
    out.subject_public_key = subject_public_key;
    const auto body = record_body(out);
    return identity_sign(issuer, body.data(), body.size(), out.signature);
}

bool verify_group_record(const GroupRecord& record) {
    if (record.version != kGroupRecordVersion || record.sequence == 0
        || (record.kind != GroupRecordKind::kAdd
            && record.kind != GroupRecordKind::kRemove)
        || is_zero(record.issuer_public_key)
        || is_zero(record.subject_public_key)) {
        return false;
    }
    const auto body = record_body(record);
    return identity_verify(record.issuer_public_key, body.data(), body.size(),
                           record.signature);
}

GroupRoster::GroupRoster(GroupPublicKey local_public_key)
    : local_public_key_(local_public_key) {
    members_.push_back(local_public_key_);
}

bool GroupRoster::bootstrap(
    const std::vector<GroupPublicKey>& initial_members) {
    for (const auto& member : initial_members) {
        if (is_zero(member) || contains(members_, member)) continue;
        members_.push_back(member);
    }
    return true;
}

bool GroupRoster::apply(const GroupRecord& record) {
    if (!verify_group_record(record) || !is_member(record.issuer_public_key)) {
        return false;
    }
    const std::string issuer_key = key_of(record.issuer_public_key);
    const auto seen = last_sequence_.find(issuer_key);
    if (seen != last_sequence_.end() && record.sequence <= seen->second) {
        return false;  // 重放或乱序
    }
    last_sequence_[issuer_key] = record.sequence;

    if (record.kind == GroupRecordKind::kAdd) {
        if (!contains(members_, record.subject_public_key)) {
            members_.push_back(record.subject_public_key);
        }
        return true;
    }
    members_.erase(
        std::remove(members_.begin(), members_.end(), record.subject_public_key),
        members_.end());
    return true;
}

bool GroupRoster::is_member(const GroupPublicKey& public_key) const {
    return contains(members_, public_key);
}

bool GroupRoster::is_local(const GroupPublicKey& public_key) const {
    return public_key == local_public_key_;
}

bool GroupRoster::can_sync(const GroupPublicKey& public_key) const {
    return is_local(public_key) || is_member(public_key);
}

std::vector<GroupPublicKey> GroupRoster::members() const {
    return members_;
}

GroupMembershipHub::GroupMembershipHub(
    const std::vector<DeviceIdentity>& identities) {
    nodes_.reserve(identities.size());
    for (const auto& identity : identities) {
        nodes_.push_back(Node{identity, GroupRoster(identity.public_key), true, 1});
    }
    std::vector<GroupPublicKey> all;
    all.reserve(identities.size());
    for (const auto& node : nodes_) all.push_back(node.identity.public_key);
    for (auto& node : nodes_) node.roster.bootstrap(all);
}

GroupMembershipHub::Node* GroupMembershipHub::find_node(
    const GroupPublicKey& public_key) {
    auto it = std::find_if(nodes_.begin(), nodes_.end(),
                           [&](Node& node) {
                               return node.identity.public_key == public_key;
                           });
    return it == nodes_.end() ? nullptr : &*it;
}

const GroupMembershipHub::Node* GroupMembershipHub::find_node(
    const GroupPublicKey& public_key) const {
    auto it = std::find_if(nodes_.begin(), nodes_.end(),
                           [&](const Node& node) {
                               return node.identity.public_key == public_key;
                           });
    return it == nodes_.end() ? nullptr : &*it;
}

bool GroupMembershipHub::set_online(const GroupPublicKey& public_key,
                                    bool online) {
    auto* node = find_node(public_key);
    if (!node) return false;
    node->online = online;
    return true;
}

bool GroupMembershipHub::is_online(const GroupPublicKey& public_key) const {
    const auto* node = find_node(public_key);
    return node != nullptr && node->online;
}

bool GroupMembershipHub::issue_removal(const GroupPublicKey& issuer,
                                       const GroupPublicKey& subject,
                                       GroupRecord& out) {
    auto* node = find_node(issuer);
    if (!node || !node->online) return false;
    GroupRecord record;
    if (!make_group_record(node->identity, GroupRecordKind::kRemove, subject,
                           node->next_sequence, record)) {
        return false;
    }
    if (!apply_record(issuer, record)) return false;
    ++node->next_sequence;
    out = record;
    return true;
}

bool GroupMembershipHub::apply_record(const GroupPublicKey& target_key,
                                      const GroupRecord& record) {
    auto* target = find_node(target_key);
    if (!target || !target->online || !target->roster.apply(record)) {
        return false;
    }
    for (auto& node : nodes_) {
        if (&node == target || !node.online) continue;
        node.roster.apply(record);  // 序号去重，重复同步无副作用
    }
    return true;
}

std::size_t GroupMembershipHub::broadcast_sync(
    const GroupPublicKey& from, const std::vector<std::uint8_t>& payload) {
    auto* sender = find_node(from);
    if (!sender || !sender->online || !sender->roster.is_member(from)) return 0;

    std::size_t delivered = 0;
    for (auto& node : nodes_) {
        if (&node == sender || !node.online) continue;
        if (!sender->roster.can_sync(node.identity.public_key)) continue;
        if (!node.roster.can_sync(from)) continue;
        deliveries_.push_back(
            GroupSyncDelivery{from, node.identity.public_key, payload});
        ++delivered;
    }
    return delivered;
}

bool GroupMembershipHub::can_sync(const GroupPublicKey& from,
                                  const GroupPublicKey& to) const {
    const auto* sender = find_node(from);
    const auto* receiver = find_node(to);
    return sender && receiver && sender->online && receiver->online
           && sender->roster.can_sync(to) && receiver->roster.can_sync(from);
}

const GroupRoster& GroupMembershipHub::roster(
    const GroupPublicKey& public_key) const {
    const auto* node = find_node(public_key);
    if (!node) {
        static const GroupRoster empty(GroupPublicKey{});
        return empty;
    }
    return node->roster;
}

std::size_t GroupMembershipHub::delivery_count(
    const GroupPublicKey& to) const {
    return std::count_if(deliveries_.begin(), deliveries_.end(),
                         [&](const GroupSyncDelivery& delivery) {
                             return delivery.to == to;
                         });
}

}  // namespace falcon::connects
