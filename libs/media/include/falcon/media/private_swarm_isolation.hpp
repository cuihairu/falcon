/**
 * @file private_swarm_isolation.hpp
 * @brief MED-023 private Swarm isolation across apps sharing the same digest
 *
 * Announces and resolves verified chunks only inside an exact
 * (tenant, app, swarm) scope. Two apps in the same tenant/swarm that publish
 * identical content digests never observe or coalesce each other's sources;
 * announcement requires MED-001 chunk verification plus MED-007 share grant,
 * and resolution requires a MED-007 read grant for the requester's app.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include <falcon/media/content_manifest.hpp>
#include <falcon/media/media_access_policy.hpp>
#include <falcon/media/swarm_source.hpp>

namespace falcon::media {

struct PrivateSwarmScope {
    std::string tenant_id;
    std::string app_id;
    std::string swarm_id;
};

struct PrivateSwarmChunkKey {
    std::string content_digest_hex;
    std::string chunk_sha256;
    ContentVersion content_version = 0;
    ChunkIndex chunk_index = 0;

    bool operator<(const PrivateSwarmChunkKey& other) const {
        return std::tie(content_digest_hex, chunk_sha256, content_version,
                        chunk_index) <
               std::tie(other.content_digest_hex, other.chunk_sha256,
                        other.content_version, other.chunk_index);
    }
};

struct PrivateSwarmDecision {
    bool allowed = false;
    std::string reason_code = "not_evaluated";
    std::string isolation_key;
    std::string content_id;
    std::string node_id;
    std::uint64_t expires_at_epoch = 0;
};

std::string private_swarm_scope_key(const PrivateSwarmScope& scope);
std::string private_swarm_isolation_key(const PrivateSwarmScope& scope,
                                        const PrivateSwarmChunkKey& chunk);

class PrivateSwarmIsolationGate {
public:
    using ManifestLookup = std::function<const ContentManifest*(
        const std::string& content_id, ContentVersion version)>;

    PrivateSwarmIsolationGate(const MediaAccessRegistry& access,
                              ManifestLookup manifests);

    /// Returns "ok" or a stable denial reason code.
    std::string announce(const PrivateSwarmScope& scope,
                         const std::string& node_id,
                         const std::string& content_digest_hex,
                         const SwarmChunkAccess& chunk,
                         std::uint64_t now_epoch);

    PrivateSwarmDecision resolve(const PrivateSwarmScope& requester,
                                 const PrivateSwarmChunkKey& chunk,
                                 std::uint64_t now_epoch) const;

    std::size_t revoke_node(const PrivateSwarmScope& scope,
                            const std::string& node_id);
    [[nodiscard]] std::size_t announcement_count() const noexcept;
    [[nodiscard]] std::size_t node_binding_count() const noexcept {
        return node_app_.size();
    }

private:
    struct Announcement {
        PrivateSwarmScope scope;
        std::string node_id;
        std::string content_id;
        std::uint64_t expires_at_epoch = 0;
    };
    static MediaIdentity identity_of(const PrivateSwarmScope& scope);

    const MediaAccessRegistry& access_;
    ManifestLookup manifests_;
    std::map<PrivateSwarmChunkKey, std::vector<Announcement>> announcements_;
    std::map<std::string, std::string> node_app_;
};

} // namespace falcon::media
