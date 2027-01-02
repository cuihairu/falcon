/**
 * @file tenant_scoped_index.cpp
 * @brief SDK-015 exact (tenant, app, swarm) scoped node and resource index
 */

#include <falcon/tenant_scoped_index.hpp>

#include <utility>

namespace falcon {

namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

std::string hex_text(const std::string& raw) {
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out.push_back(kHexDigits[c >> 4]);
        out.push_back(kHexDigits[c & 0x0f]);
    }
    return out;
}  // GCOVR_EXCL_LINE

bool valid_identifier(const std::string& value) {
    return !value.empty() && value.size() <= 256;
}

bool valid_digest_hex(const std::string& value) {
    return !value.empty() && value.size() <= 128 && value.size() % 2 == 0 &&
           value.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

template <typename Map>
std::size_t total_records(const Map& buckets) {
    std::size_t total = 0;
    for (const auto& [key, bucket] : buckets) {
        total += bucket.size();
    }
    return total;
}

} // namespace

bool valid_tenant_scope(const TenantScope& scope) {
    return valid_identifier(scope.tenant_id) &&
           valid_identifier(scope.app_id) &&
           valid_identifier(scope.swarm_id);
}

bool same_tenant_scope(const TenantScope& a, const TenantScope& b) {
    return a.tenant_id == b.tenant_id && a.app_id == b.app_id &&
           a.swarm_id == b.swarm_id;
}

std::string encode_tenant_scope(const TenantScope& scope) {
    return hex_text(scope.tenant_id) + "|" + hex_text(scope.app_id) + "|" +
           hex_text(scope.swarm_id);
}

bool TenantScopedIndex::register_node(const TenantScope& scope,
                                      const IndexedNode& node,
                                      std::string& error) {
    if (!valid_tenant_scope(scope)) {
        error = "invalid_tenant_scope";
        return false;
    }
    if (!valid_identifier(node.node_id) || !valid_identifier(node.endpoint) ||
        !valid_digest_hex(node.digest_hex) || node.expires_at_epoch == 0) {
        error = "invalid_node";
        return false;
    }
    const std::string scope_key = encode_tenant_scope(scope);
    const auto bound = node_scope_.find(node.node_id);
    if (bound != node_scope_.end() && bound->second != scope_key) {
        error = "node_scope_conflict";
        return false;
    }
    const auto id_key = std::make_pair(scope_key, node.node_id);
    const auto previous = node_digest_.find(id_key);
    if (previous != node_digest_.end() && previous->second != node.digest_hex) {
        auto bucket = nodes_.find(std::make_pair(scope_key, previous->second));
        if (bucket != nodes_.end()) bucket->second.erase(node.node_id);
    }
    nodes_[std::make_pair(scope_key, node.digest_hex)][node.node_id] = node;
    node_scope_[node.node_id] = scope_key;
    node_digest_[id_key] = node.digest_hex;
    error.clear();
    return true;
}

bool TenantScopedIndex::unregister_node(const TenantScope& scope,
                                        const std::string& node_id,
                                        std::string& error) {
    if (!valid_tenant_scope(scope)) {
        error = "invalid_tenant_scope";
        return false;
    }
    const std::string scope_key = encode_tenant_scope(scope);
    const auto id_key = std::make_pair(scope_key, node_id);
    const auto found = node_digest_.find(id_key);
    if (found == node_digest_.end()) {
        error = "unknown_node";
        return false;
    }
    const auto bucket = nodes_.find(std::make_pair(scope_key, found->second));
    if (bucket != nodes_.end()) {
        bucket->second.erase(node_id);
        if (bucket->second.empty()) nodes_.erase(bucket);
    }
    node_digest_.erase(found);
    node_scope_.erase(node_id);
    error.clear();
    return true;
}

bool TenantScopedIndex::publish_resource(const TenantScope& scope,
                                         const IndexedResource& resource,
                                         std::string& error) {
    if (!valid_tenant_scope(scope)) {
        error = "invalid_tenant_scope";
        return false;
    }
    if (!valid_identifier(resource.resource_id) ||
        !valid_identifier(resource.content_id) ||
        !valid_digest_hex(resource.digest_hex)) {
        error = "invalid_resource";
        return false;
    }
    const std::string scope_key = encode_tenant_scope(scope);
    const auto id_key = std::make_pair(scope_key, resource.resource_id);
    const auto previous = resource_digest_.find(id_key);
    if (previous != resource_digest_.end() &&
        previous->second != resource.digest_hex) {
        auto bucket = resources_.find(std::make_pair(scope_key, previous->second));
        if (bucket != resources_.end()) bucket->second.erase(resource.resource_id);
    }
    resources_[std::make_pair(scope_key, resource.digest_hex)][resource.resource_id] =
        resource;
    resource_digest_[id_key] = resource.digest_hex;
    error.clear();
    return true;
}

bool TenantScopedIndex::revoke_resource(const TenantScope& scope,
                                        const std::string& resource_id,
                                        std::string& error) {
    if (!valid_tenant_scope(scope)) {
        error = "invalid_tenant_scope";
        return false;
    }
    const std::string scope_key = encode_tenant_scope(scope);
    const auto id_key = std::make_pair(scope_key, resource_id);
    const auto found = resource_digest_.find(id_key);
    if (found == resource_digest_.end()) {
        error = "unknown_resource";
        return false;
    }
    const auto bucket = resources_.find(std::make_pair(scope_key, found->second));
    if (bucket != resources_.end()) {
        bucket->second.erase(resource_id);
        if (bucket->second.empty()) resources_.erase(bucket);
    }
    resource_digest_.erase(found);
    error.clear();
    return true;
}

std::vector<IndexedNode> TenantScopedIndex::query_nodes(
    const TenantScope& scope, const std::string& digest_hex,
    std::uint64_t now_epoch) const {
    if (!valid_tenant_scope(scope) || !valid_digest_hex(digest_hex)) return {};
    const auto bucket = nodes_.find(
        std::make_pair(encode_tenant_scope(scope), digest_hex));
    if (bucket == nodes_.end()) return {};
    std::vector<IndexedNode> result;
    for (const auto& [id, node] : bucket->second) {
        if (node.expires_at_epoch > now_epoch) result.push_back(node);
    }
    return result;
}

std::vector<IndexedResource> TenantScopedIndex::query_resources(
    const TenantScope& scope, const std::string& digest_hex) const {
    if (!valid_tenant_scope(scope) || !valid_digest_hex(digest_hex)) return {};
    const auto bucket = resources_.find(
        std::make_pair(encode_tenant_scope(scope), digest_hex));
    if (bucket == resources_.end()) return {};
    std::vector<IndexedResource> result;
    for (const auto& [id, resource] : bucket->second) {
        result.push_back(resource);
    }
    return result;
}

bool TenantScopedIndex::hit(const TenantScope& scope,
                            const std::string& digest_hex,
                            std::uint64_t now_epoch) const {
    return !query_nodes(scope, digest_hex, now_epoch).empty() ||
           !query_resources(scope, digest_hex).empty();
}

bool TenantScopedIndex::node_bound_to_scope(const std::string& node_id,
                                            const TenantScope& scope) const {
    if (!valid_tenant_scope(scope)) return false;
    const auto bound = node_scope_.find(node_id);
    return bound != node_scope_.end() &&
           bound->second == encode_tenant_scope(scope);
}

std::size_t TenantScopedIndex::prune_expired_nodes(std::uint64_t now_epoch) {
    std::size_t removed = 0;
    for (auto it = nodes_.begin(); it != nodes_.end();) {
        const auto scope_key = it->first.first;
        auto& bucket = it->second;
        for (auto node_it = bucket.begin(); node_it != bucket.end();) {
            if (node_it->second.expires_at_epoch <= now_epoch) {
                const std::string node_id = node_it->first;
                node_scope_.erase(node_id);
                node_digest_.erase(std::make_pair(scope_key, node_id));
                node_it = bucket.erase(node_it);
                ++removed;
            } else {
                ++node_it;
            }
        }
        if (bucket.empty()) {
            it = nodes_.erase(it);
        } else {
            ++it;
        }
    }
    return removed;
}

std::size_t TenantScopedIndex::node_count() const noexcept {
    return total_records(nodes_);
}

std::size_t TenantScopedIndex::resource_count() const noexcept {
    return total_records(resources_);
}

} // namespace falcon
