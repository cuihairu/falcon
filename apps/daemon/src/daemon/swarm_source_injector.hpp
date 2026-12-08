#pragma once

#include <falcon/pull/segmented_puller.hpp>

#include <nlohmann/json.hpp>

#include <functional>
#include <string>

namespace falcon::daemon {

/**
 * @brief Inbound rendezvous notification -> live pull source injection
 *        (P2SP-S3-003; design p2sp-segmented-pull.md §3 "dynamic mid-download
 *        source joining").
 *
 * The daemon forwards every WS notification
 * (SwarmClient::set_notification_handler) here. A
 * `falcon.swarm.onResourceAdded` frame whose sha256 matches the resources a
 * sharded pull is fetching has its `sources` array mapped to fetch URLs with
 * the same §10.5 filters as the query plane (SwarmSourceProvider::
 * parse_sources — node sources expanded to http://<addr>/by-sha256/<hex>,
 * url sources passed through http/https only, own node skipped, NAT /
 * direct=false filtered); each URL is then offered to the puller's live
 * registry through the InjectFn seam (production:
 * SegmentedPuller::add_source_for_resource) and the puller's own EWMA/trial
 * scheduler consumes it on the next dispatch round.
 *
 * Boundary (§3): only announcements that land while a pull is running are
 * injected; in-flight shards are never migrated. A lost notification is not
 * fatal — the task-start query already seeded the pool and the puller's
 * per-shard source switching keeps progress moving. Zero network here (the
 * registry is in-memory), so the whole decide-and-route step is unit-testable
 * with a recording InjectFn.
 *
 * Thread safety: handle_notification runs on the SwarmClient subscriber
 * thread; InjectFn must be thread-safe
 * (SegmentedPuller::add_source_for_resource is).
 */
class SwarmSourceInjector {
public:
    /// Production wires this to SegmentedPuller::add_source_for_resource;
    /// tests record calls. Returns the number of running pulls that accepted
    /// the source (0 = no pull for that resource, or the URL was already in
    /// its pool).
    using InjectFn =
        std::function<int(const std::string& sha256_hex,
                          const falcon::protocols::PullSource& source)>;

    SwarmSourceInjector(std::string own_node_id, InjectFn inject);

    /// Handle one inbound notification. Returns the number of (pull, source)
    /// injections performed; 0 for any other method, malformed params, a
    /// non-sha256 hash, or no matching pull.
    int handle_notification(const std::string& method,
                            const nlohmann::json& params);

    /// The one notification method that carries a source list (§8.5).
    static constexpr char kResourceAdded[] = "falcon.swarm.onResourceAdded";

private:
    std::string own_node_id_;
    InjectFn inject_;
};

}  // namespace falcon::daemon