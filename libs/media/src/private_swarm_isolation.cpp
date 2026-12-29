/**
 * @file private_swarm_isolation.cpp
 * @brief MED-023 app-isolated private Swarm announcement and lookup
 */

#include <falcon/media/private_swarm_isolation.hpp>

#include <algorithm>
#include <cstdio>
#include <sstream>
#include <utility>

namespace falcon::media {

namespace {

std::string hex_text(const std::string& raw) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out.push_back(kDigits[c >> 4]);
        out.push_back(kDigits[c & 0x0f]);
    }
    return out;
}

std::string hex64(std::uint64_t value) {
    char buf[17] = {};
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(value));
    return std::string(buf);
}

const char* access_code(MediaAccessDecision decision) noexcept {
    switch (decision) {
        case MediaAccessDecision::Ok: return "ok";
        case MediaAccessDecision::InvalidIdentity: return "invalid_identity";
        case MediaAccessDecision::NoMatchingGrant: return "no_matching_grant";
        case MediaAccessDecision::NoReadGrant: return "no_read_grant";
        case MediaAccessDecision::NoUploadGrant: return "no_upload_grant";
        case MediaAccessDecision::NoShareGrant: return "no_share_grant";
        case MediaAccessDecision::ExpiredGrant: return "grant_expired";
    }
    return "unknown";
}

bool valid_scope(const PrivateSwarmScope& scope) {
    return !scope.tenant_id.empty() && !scope.app_id.empty() &&
           !scope.swarm_id.empty();
}

} // namespace

std::string private_swarm_scope_key(const PrivateSwarmScope& scope) {
    return hex_text(scope.tenant_id) + "|" + hex_text(scope.app_id) + "|" +
           hex_text(scope.swarm_id);
}

std::string private_swarm_isolation_key(const PrivateSwarmScope& scope,
                                        const PrivateSwarmChunkKey& chunk) {
    std::ostringstream out;
    out << private_swarm_scope_key(scope) << '|'
        << hex_text(chunk.content_digest_hex) << '|'
        << hex_text(chunk.chunk_sha256) << '|'
        << hex64(chunk.content_version) << '|'
        << hex64(chunk.chunk_index);
    return out.str();
}

MediaIdentity PrivateSwarmIsolationGate::identity_of(
    const PrivateSwarmScope& scope) {
    return MediaIdentity{scope.tenant_id, scope.app_id, scope.app_id};
}

PrivateSwarmIsolationGate::PrivateSwarmIsolationGate(
    const MediaAccessRegistry& access, ManifestLookup manifests)
    : access_(access), manifests_(std::move(manifests)) {}

std::string PrivateSwarmIsolationGate::announce(
    const PrivateSwarmScope& scope, const std::string& node_id,
    const std::string& content_digest_hex, const SwarmChunkAccess& chunk,
    std::uint64_t now_epoch) {
    if (!valid_scope(scope) || node_id.empty() ||
        content_digest_hex.empty() || chunk.content_id.empty()) {
        return "invalid_announcement";
    }
    if (chunk.expires_at_epoch <= now_epoch) return "announcement_expired";
    const std::string scope_key = private_swarm_scope_key(scope);
    const std::string node_key = hex_text(scope.tenant_id) + "|" +
                                 hex_text(scope.swarm_id) + "|" +
                                 hex_text(node_id);
    const auto bound = node_app_.find(node_key);
    if (bound != node_app_.end() && bound->second != scope.app_id) {
        return "node_app_conflict";
    }
    const auto* manifest = manifests_ ? manifests_(chunk.content_id,
                                                    chunk.version)
                                      : nullptr;
    if (!manifest) return "unknown_manifest";
    if (!may_announce_chunk(chunk, *manifest, now_epoch)) {
        return "chunk_not_authorized_to_announce";
    }
    const auto share = access_.check_share(identity_of(scope),
                                           chunk.content_id, now_epoch);
    if (!share.ok()) {
        return std::string("share_") + access_code(share.decision);
    }
    node_app_[node_key] = scope.app_id;
    const PrivateSwarmChunkKey key{content_digest_hex, chunk.sha256,
                                   chunk.version, chunk.chunk_index};
    auto& list = announcements_[key];
    Announcement record{scope, node_id, chunk.content_id,
                        chunk.expires_at_epoch};
    const auto exists = std::any_of(
        list.begin(), list.end(), [&](const Announcement& existing) {
            return existing.scope.app_id == scope.app_id &&
                   existing.node_id == node_id &&
                   existing.content_id == chunk.content_id &&
                   existing.expires_at_epoch == chunk.expires_at_epoch;
        });
    if (!exists) list.push_back(std::move(record));
    return "ok";
}

PrivateSwarmDecision PrivateSwarmIsolationGate::resolve(
    const PrivateSwarmScope& requester, const PrivateSwarmChunkKey& chunk,
    std::uint64_t now_epoch) const {
    PrivateSwarmDecision decision;
    decision.isolation_key = private_swarm_isolation_key(requester, chunk);
    if (!valid_scope(requester) || chunk.content_digest_hex.empty() ||
        chunk.chunk_sha256.empty()) {
        decision.reason_code = "invalid_lookup";
        return decision;
    }
    const auto it = announcements_.find(chunk);
    if (it == announcements_.end()) {
        decision.reason_code = "no_scoped_source";
        return decision;
    }
    const std::string requester_scope = private_swarm_scope_key(requester);
    bool scoped_candidate = false;
    for (const auto& ann : it->second) {
        if (private_swarm_scope_key(ann.scope) != requester_scope) {
            continue;
        }
        scoped_candidate = true;
        if (ann.expires_at_epoch <= now_epoch) {
            continue;
        }
        const auto read = access_.check_read(identity_of(requester),
                                             ann.content_id, now_epoch);
        if (!read.ok()) {
            decision.reason_code = std::string("read_") + access_code(read.decision);
            return decision;
        }
        decision.allowed = true;
        decision.reason_code = "ok";
        decision.content_id = ann.content_id;
        decision.node_id = ann.node_id;
        decision.expires_at_epoch = ann.expires_at_epoch;
        return decision;
    }
    decision.reason_code = scoped_candidate ? "announcement_expired"
                                            : "no_scoped_source";
    return decision;
}

std::size_t PrivateSwarmIsolationGate::announcement_count() const noexcept {
    std::size_t count = 0;
    for (const auto& [key, list] : announcements_) {
        count += list.size();
    }
    return count;
}

std::size_t PrivateSwarmIsolationGate::revoke_node(
    const PrivateSwarmScope& scope, const std::string& node_id) {
    const std::string scope_key = private_swarm_scope_key(scope);
    std::size_t removed = 0;
    for (auto& [key, list] : announcements_) {
        const auto before = list.size();
        list.erase(std::remove_if(list.begin(), list.end(),
                                  [&](const Announcement& ann) {
                                      return ann.node_id == node_id &&
                                             private_swarm_scope_key(ann.scope) ==
                                                 scope_key;
                                  }),
                   list.end());
        removed += before - list.size();
    }
    for (auto it = announcements_.begin(); it != announcements_.end();) {
        if (it->second.empty()) it = announcements_.erase(it);
        else ++it;
    }
    const std::string node_key = hex_text(scope.tenant_id) + "|" +
                                 hex_text(scope.swarm_id) + "|" +
                                 hex_text(node_id);
    const auto bound = node_app_.find(node_key);
    if (bound != node_app_.end() && bound->second == scope.app_id) {
        node_app_.erase(bound);
    }
    return removed;
}

} // namespace falcon::media
