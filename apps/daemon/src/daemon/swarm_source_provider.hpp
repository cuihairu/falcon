#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace falcon {

namespace swarm {
class SwarmClient;  // forward: the QueryFn factory lives in swarm_announcer.cpp
}  // namespace swarm

namespace daemon {

/**
 * @brief P2SP query-source provider (§10.4 query injection + §10.5 NAT
 *        filter + §11 degradation).
 *
 * Queries the rendezvous service by whole-file sha256 and produces the URL
 * list injected into the V1 multi-source puller's candidate pool
 * (P2SP-S3-001, set_pull_source_provider seam):
 *   - node source -> http://<advertise addr>/by-sha256/<hex> (§10.3 data
 *     service); filters: advertise absent / addr empty or missing ':' /
 *     direct == false (not directly reachable behind NAT) are skipped; the
 *     node's own id is skipped (never pull from self);
 *   - url source -> passed through (http/https only).
 *
 * Degradation (§11): an unreachable rendezvous must never amplify into
 * download failures — consecutive query failures suppress further queries
 * with exponential backoff (30s x 2^n, capped at 300s); sources_for returns
 * an empty list while suppressed (no network traffic). Any single success
 * clears the suppression. Every failure surface collapses to an empty list.
 *
 * Thread safety: sources_for may be called concurrently (backoff state
 * mutex-guarded).
 */
class SwarmSourceProvider {
public:
    /// Query seam: sha256_hex is lowercase 64-hex; return 0 = success
    /// (result carries {sha256, sources:[...]}), non-zero = failure. The
    /// host adapts SwarmClient::query (see make_swarm_source_provider).
    using QueryFn =
        std::function<int(const std::string& sha256_hex, nlohmann::json* result)>;

    SwarmSourceProvider(QueryFn query, std::string own_node_id);

    /// Query sources for the hash and produce the URL list (deduped). Any
    /// failure (suppressed / query error / response shape mismatch)
    /// returns an empty list.
    std::vector<std::string> sources_for(const std::string& sha256_hex);

    /// Backoff observation (tests): suppression release time. 0 = clear.
    std::chrono::steady_clock::time_point suppressed_until() const;

    /// Backoff observation (tests): consecutive failure count. 0 = none.
    std::uint32_t consecutive_failures() const;

    /**
     * @brief Pure function: parse a query result into the URL list
     *        (zero network, zero state).
     * @param result  the JSON SwarmClient::query filled on success
     *                ({sha256, sources})
     * @param sha256_hex this task's whole-file hash (node-source URL path)
     * @param own_node_id this node's id (equal entries are skipped — never
     *        pull from self)
     *
     * Shape tolerance: non-object result / non-array sources / unknown
     * entry type / missing fields are all silently skipped (query-plane
     * failures were collapsed by the QueryFn layer; parse takes what it
     * can get).
     */
    static std::vector<std::string> parse_sources(const nlohmann::json& result,
                                                  const std::string& sha256_hex,
                                                  const std::string& own_node_id);

    /// Node-source usability (§10.5): advertise object present, addr
    /// non-empty and containing ':' (ip:port form), direct == true. Nodes
    /// behind NAT are not usable as data sources.
    static bool node_source_usable(const nlohmann::json& source);

private:
    QueryFn query_;
    std::string own_node_id_;
    mutable std::mutex mutex_;
    std::uint32_t consecutive_failures_ = 0;
    std::chrono::steady_clock::time_point suppressed_until_{};
};

/// Factory (defined in swarm_announcer.cpp — SwarmClient's complete type
/// and the key assembly both live there): adapts a SwarmClient into a
/// QueryFn + node_id pair. Returns nullptr when client is null.
std::shared_ptr<SwarmSourceProvider> make_swarm_source_provider(
    std::shared_ptr<falcon::swarm::SwarmClient> client);

}  // namespace daemon
}  // namespace falcon
