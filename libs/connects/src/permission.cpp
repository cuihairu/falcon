#include <falcon/connects/permission.hpp>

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

std::string pair_key(const GroupPublicKey& issuer,
                     const GroupPublicKey& subject) {
    return key_of(issuer) + ":" + key_of(subject);
}

bool is_zero(const GroupPublicKey& public_key) {
    return std::all_of(public_key.begin(), public_key.end(),
                       [](std::uint8_t byte) { return byte == 0; });
}

bool valid_capabilities(Capability capabilities) {
    const auto bits = static_cast<std::uint32_t>(capabilities);
    const auto known = static_cast<std::uint32_t>(kKnownCapabilities);
    return bits != 0 && (bits & ~known) == 0;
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

std::vector<std::uint8_t> record_body(const PermissionRecord& record) {
    std::vector<std::uint8_t> out;
    out.reserve(4 + 8 + 1 + 2 * kIdentityKeyBytes + 4);
    append_u32(out, record.version);
    append_u64(out, record.sequence);
    out.push_back(static_cast<std::uint8_t>(record.kind));
    out.insert(out.end(), record.issuer_public_key.begin(),
               record.issuer_public_key.end());
    out.insert(out.end(), record.subject_public_key.begin(),
               record.subject_public_key.end());
    append_u32(out, static_cast<std::uint32_t>(record.capabilities));
    return out;
}  // GCOVR_EXCL_LINE

}  // namespace

bool make_permission_record(const DeviceIdentity& issuer,
                            PermissionRecordKind kind,
                            const GroupPublicKey& subject_public_key,
                            Capability capabilities,
                            std::uint64_t sequence,
                            PermissionRecord& out) {
    if (sequence == 0 || is_zero(subject_public_key)) return false;
    if (kind == PermissionRecordKind::kGrant) {
        if (!valid_capabilities(capabilities)) return false;
    } else if (kind == PermissionRecordKind::kRevoke) {
        if (capabilities != Capability::kNone) return false;
    } else {
        return false;
    }

    out.version = kPermissionRecordVersion;
    out.sequence = sequence;
    out.kind = kind;
    out.issuer_public_key = issuer.public_key;
    out.subject_public_key = subject_public_key;
    out.capabilities = capabilities;
    const auto body = record_body(out);
    return identity_sign(issuer, body.data(), body.size(), out.signature);
}

bool verify_permission_record(const PermissionRecord& record) {
    if (record.version != kPermissionRecordVersion || record.sequence == 0
        || is_zero(record.issuer_public_key)
        || is_zero(record.subject_public_key)) {
        return false;
    }
    if (record.kind == PermissionRecordKind::kGrant) {
        if (!valid_capabilities(record.capabilities)) return false;
    } else if (record.kind == PermissionRecordKind::kRevoke) {
        if (record.capabilities != Capability::kNone) return false;
    } else {
        return false;
    }
    const auto body = record_body(record);
    return identity_verify(record.issuer_public_key, body.data(), body.size(),
                           record.signature);
}

bool PermissionStore::apply(const PermissionRecord& record,
                            const GroupRoster& roster) {
    if (!verify_permission_record(record)
        || !roster.is_member(record.issuer_public_key)) {
        return false;
    }
    const std::string key =
        pair_key(record.issuer_public_key, record.subject_public_key);
    const auto seen = grants_.find(key);
    if (seen != grants_.end() && record.sequence <= seen->second.sequence) {
        return false;
    }
    if (record.kind == PermissionRecordKind::kRevoke) {
        grants_[key] = Grant{Capability::kNone, record.sequence};
    } else {
        grants_[key] = Grant{record.capabilities, record.sequence};
    }
    return true;
}

bool PermissionStore::authorize(const GroupPublicKey& issuer,
                                const GroupPublicKey& subject,
                                Capability required) const {
    if (static_cast<std::uint32_t>(required) == 0) return false;
    const auto it = grants_.find(pair_key(issuer, subject));
    if (it == grants_.end()) return false;
    return has_capability(it->second.capabilities, required);
}

PermissionHub::PermissionHub(const std::vector<DeviceIdentity>& identities)
    : group_(identities), next_sequence_(identities.size(), 1) {
    nodes_.reserve(identities.size());
    for (const auto& identity : identities) {
        nodes_.push_back(Node{identity, PermissionStore{}, {}});
    }
}

PermissionHub::Node* PermissionHub::find_node(
    const GroupPublicKey& public_key) {
    auto it = std::find_if(nodes_.begin(), nodes_.end(),
                           [&](Node& node) {
                               return node.identity.public_key == public_key;
                           });
    return it == nodes_.end() ? nullptr : &*it;
}

const PermissionHub::Node* PermissionHub::find_node(
    const GroupPublicKey& public_key) const {
    auto it = std::find_if(nodes_.begin(), nodes_.end(),
                           [&](const Node& node) {
                               return node.identity.public_key == public_key;
                           });
    return it == nodes_.end() ? nullptr : &*it;
}

bool PermissionHub::issue(const GroupPublicKey& issuer,
                          const GroupPublicKey& subject,
                          PermissionRecordKind kind,
                          Capability capabilities,
                          PermissionRecord& out) {
    auto* node = find_node(issuer);
    if (!node || !group_.is_online(issuer)
        || !group_.roster(issuer).is_member(subject)) {
        return false;
    }
    const std::size_t index = static_cast<std::size_t>(node - nodes_.data());
    PermissionRecord record;
    if (!make_permission_record(node->identity, kind, subject, capabilities,
                                next_sequence_[index], record)) {
        return false;
    }
    if (!apply_record(issuer, record)) return false;
    ++next_sequence_[index];
    out = record;
    return true;
}

bool PermissionHub::grant(const GroupPublicKey& issuer,
                          const GroupPublicKey& subject,
                          Capability capabilities,
                          PermissionRecord& out) {
    return issue(issuer, subject, PermissionRecordKind::kGrant,
                 capabilities, out);
}

bool PermissionHub::revoke(const GroupPublicKey& issuer,
                           const GroupPublicKey& subject,
                           PermissionRecord& out) {
    return issue(issuer, subject, PermissionRecordKind::kRevoke,
                 Capability::kNone, out);
}

bool PermissionHub::apply_record(const GroupPublicKey& target_key,
                                 const PermissionRecord& record) {
    auto* target = find_node(target_key);
    const std::string key =
        pair_key(record.issuer_public_key, record.subject_public_key);
    if (!target || !group_.is_online(target_key)
        || !target->store.apply(record, group_.roster(target_key))) {
        return false;
    }
    ++target->versions[key];
    for (auto& node : nodes_) {
        if (&node == target || !group_.is_online(node.identity.public_key)) {
            continue;
        }
        if (node.store.apply(record, group_.roster(node.identity.public_key))) {
            ++node.versions[key];
        }
    }
    return true;
}

bool PermissionHub::authorize(const GroupPublicKey& issuer,
                              const GroupPublicKey& subject,
                              Capability required) const {
    if (!group_.can_sync(issuer, subject)) return false;
    const auto* node = find_node(issuer);
    return node != nullptr
           && node->store.authorize(issuer, subject, required);
}

std::uint64_t PermissionHub::permission_version(
    const GroupPublicKey& issuer, const GroupPublicKey& subject) const {
    const auto* node = find_node(issuer);
    if (!node) return 0;
    const auto it = node->versions.find(pair_key(issuer, subject));
    return it == node->versions.end() ? 0 : it->second;
}

}  // namespace falcon::connects
