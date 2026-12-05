//! Peer punch: payload round-trip, candidate normalization, and a real
//! simultaneous-open punch over an in-memory lossy NAT fabric, plus a
//! live loopback punch over the production UDP hooks.
//!
//! The in-memory fabric (case 3) is the behavioral proof for DDC-002:
//! two sessions, each seeing only the OTHER side's NAT-mapped address,
//! must converge on a direct path within the round budget — the same
//! property a real hole punch needs when neither side can bind a
//! publicly-reachable port.

#include <falcon/protocols/net/peer_punch.hpp>

#include <map>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

using falcon::net::make_probe_payload;
using falcon::net::normalize_candidates;
using falcon::net::parse_probe_payload;
using falcon::net::PunchConfig;
using falcon::net::PunchEndpoint;
using falcon::net::PunchOutcome;
using falcon::net::PunchResult;
using falcon::net::PunchSession;
using falcon::net::ITransportHooks;
using falcon::net::PortMappingRequest;

TEST(PeerPunchTest, ProbePayloadRoundTrip)
{
    const auto payload = make_probe_payload("session-abc", 3);
    EXPECT_EQ(payload.size(), std::size_t(16));
    int round = -1;
    EXPECT_TRUE(parse_probe_payload(payload, "session-abc", round));
    EXPECT_EQ(3, round);
    // Wrong session id must be rejected (cross-talk guard)
    EXPECT_FALSE(parse_probe_payload(payload, "session-other", round));
    // Truncated/garbage payloads must be rejected
    EXPECT_FALSE(parse_probe_payload({}, "session-abc", round));
    auto bad = payload;
    bad[0] = 'X';
    EXPECT_FALSE(parse_probe_payload(bad, "session-abc", round));
}

TEST(PeerPunchTest, NormalizeCandidatesDedupesAndDropsUnroutable)
{
    std::vector<PunchEndpoint> in = {
        {"10.0.0.2", 40000},
        {"10.0.0.2", 40000},   // duplicate
        {"127.0.0.1", 5555},   // loopback: legal, kept
        {"169.254.1.9", 66},   // link-local
        {"10.0.0.3", 0},       // port 0
        {"", 80},              // empty ip
        {"10.0.0.3", 40001},
    };
    const auto out = normalize_candidates(in);
    ASSERT_EQ(std::size_t(3), out.size());
    EXPECT_EQ(std::string("10.0.0.2"), out[0].ip);
    EXPECT_EQ(40000, out[0].port);
    EXPECT_EQ(std::string("10.0.0.3"), out[1].ip);
    EXPECT_EQ(40001, out[1].port);
    EXPECT_EQ(std::string("127.0.0.1"), out[2].ip);
    EXPECT_EQ(5555, out[2].port);
}

/* ------------------------------------------------------------------ */
/* In-memory NAT fabric: two endpoints whose addresses are rewritten    */
/* to public mappings on the wire, so each side only knows the other's  */
/* REFLECTED address — the real punch precondition.                     */
/* ------------------------------------------------------------------ */

struct FabricEndpoint;

struct Fabric {
    std::mutex mutex;
    // public mapping -> owning endpoint
    std::map<std::string, FabricEndpoint*> public_routes;
    int next_public_port = 40000;

    std::string assign_public(FabricEndpoint* owner);
};

struct FabricEndpoint : public ITransportHooks {
    explicit FabricEndpoint(Fabric* fabric_in, std::string name_in)
        : fabric(fabric_in), name(std::move(name_in))
    {
        local.ip = "192.168.1." + std::to_string(10 + counter++);
        local.port = static_cast<uint16_t>(50000 + counter);
    }

    bool send_to(const PunchEndpoint& to, const std::vector<uint8_t>& payload) override
    {
        std::lock_guard<std::mutex> lock(fabric->mutex);
        sent += 1;
        const auto it = fabric->public_routes.find(to.ip + ":" + std::to_string(to.port));
        if (it == fabric->public_routes.end()) {
            return false; // no route = dropped by the internet
        }
        auto* peer = it->second;
        FabricEndpoint* sender = this;
        // The receiver sees the sender's PUBLIC mapping, not LAN address;
        // the probe queues into the PEER's inbox, not the sender's own.
        peer->pending.push_back({sender->mapped, payload, name});
        return true;
    }

    bool try_recv(PunchEndpoint& from, std::vector<uint8_t>& payload) override
    {
        std::lock_guard<std::mutex> lock(fabric->mutex);
        if (pending_blocked || pending.empty()) {
            return false;
        }
        const auto item = pending.front();
        pending.erase(pending.begin());
        from = item.from;
        payload = item.data;
        received += 1;
        return true;
    }

    PunchEndpoint local_endpoint() const override { return local; }

    struct Queued {
        PunchEndpoint from;
        std::vector<uint8_t> data;
        std::string via;
    };

    Fabric* fabric;
    std::string name;
    PunchEndpoint local;
    PunchEndpoint mapped; // NAT mapping (ip 203.0.113.x, port assigned)
    std::vector<Queued> pending;
    bool pending_blocked = false; // black-hole mode: recv returns nothing
    int sent = 0;
    int received = 0;

    static int counter;
};
int FabricEndpoint::counter = 0;

std::string Fabric::assign_public(FabricEndpoint* owner)
{
    const int port = next_public_port++;
    const std::string ip = "203.0.113." + std::to_string(1 + port % 200);
    owner->mapped = {ip, static_cast<uint16_t>(port)};
    const std::string key = ip + ":" + std::to_string(port);
    public_routes[key] = owner;
    return key;
}

TEST(PeerPunchTest, TwoSessionsPunchThroughNatFabric)
{
    Fabric fabric;
    // Canonical endpoint objects: the SESSION uses THESE (move into
    // PunchSession via unique_ptr copies would fork state — the route
    // table must point at the same object the session reads).
    auto alice_hooks = std::make_unique<FabricEndpoint>(&fabric, "alice");
    auto bob_hooks = std::make_unique<FabricEndpoint>(&fabric, "bob");
    FabricEndpoint* alice_ptr = alice_hooks.get();
    FabricEndpoint* bob_ptr = bob_hooks.get();
    fabric.assign_public(alice_ptr);
    fabric.assign_public(bob_ptr);

    PunchConfig config;
    config.max_rounds = 6;
    config.probes_per_candidate = 2;
    config.round_interval_ms = 20;
    config.total_timeout_ms = 3000;

    // Each side knows ONLY the other's public (reflected) address — the
    // address list a real pairing channel would carry.
    std::vector<PunchEndpoint> alice_peer = {bob_ptr->mapped};
    std::vector<PunchEndpoint> bob_peer = {alice_ptr->mapped};

    PunchSession alice(config, std::move(alice_hooks), "pair-42");
    PunchSession bob(config, std::move(bob_hooks), "pair-42");

    PunchResult alice_result;
    PunchResult bob_result;
    std::thread thread_b([&] { bob_result = bob.punch(bob_peer); });
    alice_result = alice.punch(alice_peer);
    thread_b.join();

    ASSERT_EQ(PunchOutcome::kDirect, alice_result.outcome) << alice_result.error;
    ASSERT_EQ(PunchOutcome::kDirect, bob_result.outcome) << bob_result.error;
    // Alice reached Bob at his PUBLIC mapping; Bob saw Alice's packet too.
    EXPECT_EQ(bob_ptr->mapped, alice_result.remote);
    EXPECT_EQ(alice_ptr->mapped, bob_result.remote);
    EXPECT_GT(alice_result.probes_sent, 0);
    EXPECT_GT(bob_ptr->received, 0);
    EXPECT_GT(alice_ptr->received, 0);
}

TEST(PeerPunchTest, PunchFailsBoundedWhenInternetBlackholes)
{
    Fabric fabric;
    auto solo_hooks = std::make_unique<FabricEndpoint>(&fabric, "solo");
    FabricEndpoint* solo_ptr = solo_hooks.get();
    fabric.assign_public(solo_ptr);

    PunchConfig config;
    config.max_rounds = 2;
    config.probes_per_candidate = 1;
    config.round_interval_ms = 5;
    config.total_timeout_ms = 300;

    // Candidate points at a route that exists but its owner never recv's
    // (black-holed peer): bounded failure, exact probe accounting.
    FabricEndpoint dead_hooks(&fabric, "dead");
    fabric.assign_public(&dead_hooks);
    dead_hooks.pending_blocked = true;

    PunchSession solo(config, std::move(solo_hooks), "pair-43");
    const PunchResult result = solo.punch({dead_hooks.mapped});
    EXPECT_EQ(PunchOutcome::kFailed, result.outcome);
    EXPECT_EQ(2, result.rounds);
    EXPECT_EQ(2, result.probes_sent); // 1 candidate x 1 probe x 2 rounds
    EXPECT_FALSE(result.error.empty());
    (void)solo_ptr;
}

TEST(PeerPunchTest, PunchFailsFastWithoutRoutableCandidates)
{
    PunchConfig config;
    config.total_timeout_ms = 500;
    struct NullHooks : ITransportHooks {
        bool send_to(const PunchEndpoint&, const std::vector<uint8_t>&) override { return false; }
        bool try_recv(PunchEndpoint&, std::vector<uint8_t>&) override { return false; }
        PunchEndpoint local_endpoint() const override { return {"10.0.0.9", 1}; }
    };
    PunchSession session(config, std::make_unique<NullHooks>(), "pair-45");
    // Wildcard and link-local are filtered; empty list = fast fail.
    const PunchResult result = session.punch({{"0.0.0.0", 9}, {"169.254.1.9", 66}});
    EXPECT_EQ(PunchOutcome::kFailed, result.outcome);
    EXPECT_EQ(std::string("no routable candidates"), result.error);
}

/* ------------------------------------------------------------------ */
/* Production UDP hooks: real loopback punch (same-host two sockets).   */
/* ------------------------------------------------------------------ */

TEST(PeerPunchTest, ProductionUdpHooksLoopbackPunch)
{
    auto a = falcon::net::make_udp_hooks("127.0.0.1", 0);
    auto b = falcon::net::make_udp_hooks("127.0.0.1", 0);
    ASSERT_NE(nullptr, a);
    ASSERT_NE(nullptr, b);

    PunchConfig config;
    config.max_rounds = 5;
    config.probes_per_candidate = 2;
    config.round_interval_ms = 20;
    config.total_timeout_ms = 2000;

    PunchSession session_a(config, std::move(a), "loop-1");
    PunchSession session_b(config, std::move(b), "loop-1");

    PunchResult result_b;
    std::thread thread_b([&] { result_b = session_b.punch({session_a.local_endpoint()}); });
    const PunchResult result_a = session_a.punch({session_b.local_endpoint()});
    thread_b.join();

    EXPECT_EQ(PunchOutcome::kDirect, result_a.outcome) << result_a.error;
    EXPECT_EQ(PunchOutcome::kDirect, result_b.outcome) << result_b.error;
    EXPECT_EQ(session_b.local_endpoint().port, result_a.remote.port);
}

/* ------------------------------------------------------------------ */
/* DDC-002a: UPnP/NAT-PMP mapping as a third candidate source.          */
/* A fake IGD backend installs/uninstalls the fabric route, so the      */
/* mapped candidate is the ONLY path to Alice — punch proving the       */
/* mapping was actually used for connectivity, lease teardown proving   */
/* the exit-time cleanup.                                               */
/* ------------------------------------------------------------------ */

struct FakeIgdBackend : public falcon::net::IPortMappingBackend {
    Fabric* fabric;
    FabricEndpoint* owner;      // route target (Alice's punch socket)
    std::string external_ip;    // empty = gateway does not report it
    uint16_t external_port;
    bool fail_add = false;
    PortMappingRequest last_add;
    PortMappingRequest last_remove;
    uint16_t last_remove_external = 0;
    int remove_count = 0;

    FakeIgdBackend(Fabric* fabric_in, FabricEndpoint* owner_in,
                   std::string ip_in, uint16_t port_in)
        : fabric(fabric_in), owner(owner_in),
          external_ip(std::move(ip_in)), external_port(port_in) {}

    std::string name() const override { return "upnp"; }

    bool add(const PortMappingRequest& req, uint16_t& out_external_port,
             std::string& out_external_ip, std::string& /*error*/) override
    {
        if (fail_add) {
            return false;
        }
        last_add = req;
        out_external_port = external_port;
        out_external_ip = external_ip;
        // IGD installs the external->internal route; the punch socket is
        // reachable from the internet ONLY while this route exists.
        fabric->public_routes[external_ip + ":" + std::to_string(external_port)] = owner;
        owner->mapped = {external_ip, external_port};
        return true;
    }

    bool remove(const PortMappingRequest& req, uint16_t external_port_in,
                std::string& /*error*/) override
    {
        last_remove = req;
        last_remove_external = external_port_in;
        remove_count += 1;
        fabric->public_routes.erase(external_ip + ":" + std::to_string(external_port_in));
        return true;
    }
};

TEST(PeerPunchTest, MappedCandidateCarriesDirectPathAndCleansUpOnExit)
{
    Fabric fabric;
    auto alice_hooks = std::make_unique<FabricEndpoint>(&fabric, "alice");
    auto bob_hooks = std::make_unique<FabricEndpoint>(&fabric, "bob");
    FabricEndpoint* alice_ptr = alice_hooks.get();
    FabricEndpoint* bob_ptr = bob_hooks.get();
    fabric.assign_public(bob_ptr); // Bob's side is open; Alice gets NO
                                   // reflection route — only the mapping.

    auto* igd = new FakeIgdBackend(&fabric, alice_ptr, "203.0.113.9", 55999);
    std::vector<std::unique_ptr<falcon::net::IPortMappingBackend>> backends;
    backends.emplace_back(igd);
    falcon::net::PortMapper mapper(std::move(backends));

    falcon::net::PortMapping lease;
    const auto mapped =
        falcon::net::map_local_port_for_punch(mapper, alice_ptr->local.port, lease);
    ASSERT_TRUE(mapped.has_value());
    ASSERT_TRUE(lease.valid());
    EXPECT_EQ(std::string("203.0.113.9"), mapped->ip);
    EXPECT_EQ(55999, mapped->port);
    EXPECT_EQ(std::string("upnp"), lease.backend());
    // aria2 posture: expected external port 0 (= local port), UDP, punch desc
    EXPECT_EQ(alice_ptr->local.port, igd->last_add.internal_port);
    EXPECT_EQ(0, igd->last_add.external_port);
    EXPECT_EQ(falcon::net::PortMappingProtocol::kUdp, igd->last_add.protocol);
    EXPECT_EQ(std::string("falcon punch"), igd->last_add.description);
    // Route installed and bound to Alice's punch socket.
    ASSERT_EQ(alice_ptr, fabric.public_routes.at("203.0.113.9:55999"));

    PunchConfig config;
    config.max_rounds = 6;
    config.probes_per_candidate = 2;
    config.round_interval_ms = 20;
    config.total_timeout_ms = 3000;

    std::vector<PunchEndpoint> alice_peer = {bob_ptr->mapped};
    std::vector<PunchEndpoint> bob_peer = {*mapped};

    PunchSession alice(config, std::move(alice_hooks), "pair-ddc2a");
    PunchSession bob(config, std::move(bob_hooks), "pair-ddc2a");

    PunchResult bob_result;
    std::thread thread_b([&] { bob_result = bob.punch(bob_peer); });
    const PunchResult alice_result = alice.punch(alice_peer);
    thread_b.join();

    // Alice was reachable ONLY via the mapped external endpoint — both
    // sides converging on kDirect proves the mapping carried the path.
    EXPECT_EQ(PunchOutcome::kDirect, alice_result.outcome) << alice_result.error;
    EXPECT_EQ(PunchOutcome::kDirect, bob_result.outcome) << bob_result.error;
    EXPECT_EQ(*mapped, bob_result.remote);

    // Exit-time cleanup: releasing the lease removes the route.
    lease.release();
    EXPECT_EQ(1, igd->remove_count);
    EXPECT_EQ(alice_ptr->local.port, igd->last_remove.internal_port);
    EXPECT_EQ(55999, igd->last_remove_external);
    EXPECT_FALSE(lease.valid());
    // Route gone: a probe to the mapped endpoint is now dropped...
    EXPECT_FALSE(bob_ptr->send_to(*mapped, make_probe_payload("pair-ddc2a", 0)));
    // ...and release is idempotent (no second remove).
    lease.release();
    EXPECT_EQ(1, igd->remove_count);
}

TEST(PeerPunchTest, GatewayDownYieldsNoCandidateAndPunchStillWorks)
{
    Fabric fabric;
    auto alice_hooks = std::make_unique<FabricEndpoint>(&fabric, "alice");
    auto bob_hooks = std::make_unique<FabricEndpoint>(&fabric, "bob");
    FabricEndpoint* alice_ptr = alice_hooks.get();
    FabricEndpoint* bob_ptr = bob_hooks.get();
    fabric.assign_public(alice_ptr);
    fabric.assign_public(bob_ptr);

    auto* igd = new FakeIgdBackend(&fabric, alice_ptr, "203.0.113.9", 55999);
    igd->fail_add = true;
    std::vector<std::unique_ptr<falcon::net::IPortMappingBackend>> backends;
    backends.emplace_back(igd);
    falcon::net::PortMapper mapper(std::move(backends));

    falcon::net::PortMapping lease;
    const auto mapped =
        falcon::net::map_local_port_for_punch(mapper, alice_ptr->local.port, lease);
    EXPECT_FALSE(mapped.has_value());
    EXPECT_FALSE(lease.valid());

    // Mapping absence must not break the ordinary punch path.
    PunchConfig config;
    config.max_rounds = 4;
    config.probes_per_candidate = 2;
    config.round_interval_ms = 20;
    config.total_timeout_ms = 2000;

    std::vector<PunchEndpoint> alice_peer = {bob_ptr->mapped};
    std::vector<PunchEndpoint> bob_peer = {alice_ptr->mapped};

    PunchSession alice(config, std::move(alice_hooks), "pair-ddc2a-b");
    PunchSession bob(config, std::move(bob_hooks), "pair-ddc2a-b");

    PunchResult bob_result;
    std::thread thread_b([&] { bob_result = bob.punch(bob_peer); });
    const PunchResult alice_result = alice.punch(alice_peer);
    thread_b.join();

    EXPECT_EQ(PunchOutcome::kDirect, alice_result.outcome) << alice_result.error;
    EXPECT_EQ(PunchOutcome::kDirect, bob_result.outcome) << bob_result.error;
    EXPECT_EQ(0, igd->remove_count); // nothing was ever mapped
}

TEST(PeerPunchTest, MappingWithoutExternalIpIsReleasedInPlace)
{
    Fabric fabric;
    auto alice_hooks = std::make_unique<FabricEndpoint>(&fabric, "alice");
    FabricEndpoint* alice_ptr = alice_hooks.get();

    // Gateway accepts the mapping but does not report the external address:
    // the candidate would be unusable, so the helper must not leave the
    // useless mapping dangling behind an invalid handle.
    auto* igd = new FakeIgdBackend(&fabric, alice_ptr, "", 55999);
    std::vector<std::unique_ptr<falcon::net::IPortMappingBackend>> backends;
    backends.emplace_back(igd);
    falcon::net::PortMapper mapper(std::move(backends));

    falcon::net::PortMapping lease;
    const auto mapped =
        falcon::net::map_local_port_for_punch(mapper, alice_ptr->local.port, lease);
    EXPECT_FALSE(mapped.has_value());
    EXPECT_FALSE(lease.valid());
    EXPECT_EQ(1, igd->remove_count);
    EXPECT_TRUE(fabric.public_routes.empty());
}

} // namespace
