/**
 * @file tenant_scoped_index.hpp
 * @brief SDK-015 tenant/app/swarm isolation for node and resource indexes
 *
 * Stores swarm nodes and resource entries under an exact, injection-proof
 * (tenant, app, swarm) scope. Even when different scopes publish the exact same
 * content digest, queries in one scope never observe another scope's sources,
 * nodes or hit information.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace falcon {

struct TenantScope {
    std::string tenant_id;
    std::string app_id;
    std::string swarm_id;
};

struct IndexedNode {
    std::string node_id;
    std::string endpoint;
    std::string digest_hex;
    std::uint64_t expires_at_epoch = 0;
    std::uint64_t revision = 0;
};

struct IndexedResource {
    std::string resource_id;
    std::string content_id;
    std::string digest_hex;
    std::uint64_t size_bytes = 0;
    std::uint64_t revision = 0;
};

[[nodiscard]] bool valid_tenant_scope(const TenantScope& scope);
[[nodiscard]] bool same_tenant_scope(const TenantScope& a,
                                     const TenantScope& b);
/// Hex-encoded canonical scope key; distinct ids never collide via delimiters.
[[nodiscard]] std::string encode_tenant_scope(const TenantScope& scope);

class TenantScopedIndex {
public:
    bool register_node(const TenantScope& scope, const IndexedNode& node,
                       std::string& error);
    bool unregister_node(const TenantScope& scope,
                         const std::string& node_id,
                         std::string& error);
    bool publish_resource(const TenantScope& scope,
                          const IndexedResource& resource,
                          std::string& error);
    bool revoke_resource(const TenantScope& scope,
                         const std::string& resource_id,
                         std::string& error);

    [[nodiscard]] std::vector<IndexedNode> query_nodes(
        const TenantScope& scope, const std::string& digest_hex,
        std::uint64_t now_epoch) const;
    [[nodiscard]] std::vector<IndexedResource> query_resources(
        const TenantScope& scope, const std::string& digest_hex) const;
    [[nodiscard]] bool hit(const TenantScope& scope,
                           const std::string& digest_hex,
                           std::uint64_t now_epoch) const;
    [[nodiscard]] bool node_bound_to_scope(const std::string& node_id,
                                           const TenantScope& scope) const;

    std::size_t prune_expired_nodes(std::uint64_t now_epoch);
    [[nodiscard]] std::size_t node_count() const noexcept;
    [[nodiscard]] std::size_t resource_count() const noexcept;

private:
    using DigestKey = std::pair<std::string, std::string>;  // (scope_key, digest)
    std::map<DigestKey, std::map<std::string, IndexedNode>> nodes_;
    std::map<DigestKey, std::map<std::string, IndexedResource>> resources_;
    std::map<std::string, std::string> node_scope_;
    std::map<DigestKey, std::string> node_digest_;
    std::map<DigestKey, std::string> resource_digest_;
};

} // namespace falcon
