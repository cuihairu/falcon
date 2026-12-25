// ============================================================================
// Trusted transfer interface (LAN-002 prerequisite): with the daemon's
// strong identity gate set, falcon.transferFrame requires a valid signed
// device claim, and the reply route is bound to the verified device identity
// (resolved from the device ledger) instead of the sender's self-reported
// base. Transport-level routing semantics and the HTTP-layer refusal are
// both pinned here; the verifier seam itself is faked, its real form is
// covered by falcon_accountd_tests.
// ============================================================================

#include "json_rpc_server_coverage_test_common.hpp"
#include "rpc/rpc_transfer_transport.hpp"

namespace {

using falcon::daemon::rpc::JsonRpcServer;
using falcon::daemon::rpc::JsonRpcServerConfig;
using falcon::daemon::rpc::RpcTransferTransport;
using falcon::daemon::rpc::RpcDispatchOutcome;

using PostFrameFn = std::function<RpcDispatchOutcome(
    const std::string& endpoint, const std::string& frame_hex,
    const std::string& self_endpoint)>;

/// Minimal transport rig: reply frames are recorded, the ledger maps
/// "dev-b" to its real endpoint.
struct TransportRig {
    std::vector<std::string> posted_to;
    std::vector<std::vector<std::uint8_t>> sunk;
    RpcTransferTransport transport;

    TransportRig() : transport(make_deps()) {}

private:
    RpcTransferTransport::Deps make_deps() {
        RpcTransferTransport::Deps deps;
        deps.self_endpoint = "a-base";
        deps.resolve_endpoint = [](const std::string& device_id) {
            return device_id == "dev-b" ? std::string("10.0.0.9:6800")
                                        : std::string{};
        };
        deps.post_frame = [this](const std::string& endpoint,
                                 const std::string&,
                                 const std::string&) {
            posted_to.push_back(endpoint);
            return nlohmann::json{{"accepted", true}};
        };
        deps.inbound_sink = [this](const std::vector<std::uint8_t>& f) {
            sunk.push_back(f);
        };
        return deps;
    }
};

std::vector<std::uint8_t> offer_frame(const char* id) {
    return falcon::daemon::rpc::make_transfer_frame(
        0x01, json{{"id", id}, {"name", "a.bin"}, {"size", 1},
                   {"sha256", std::string(64, 'a')}, {"chunk", 65536}});
}

TEST(TransferIdentityRoute, VerifiedInboundRouteResolvesViaLedgerNotSelfReport) {
    TransportRig rig;
    // An OFFER arrives with a verified identity and a lying self-reported
    // base; the reply must go to the ledger address of the verified device.
    ASSERT_TRUE(rig.transport.accept_inbound("evil-base",
                                             offer_frame("t1"), "dev-b"));
    ASSERT_EQ(rig.sunk.size(), 1u);

    const auto ack = falcon::daemon::rpc::make_transfer_frame(
        0x02, json{{"id", "t1"}, {"ok", true}});
    EXPECT_TRUE(rig.transport.transport().send(ack));
    ASSERT_EQ(rig.posted_to.size(), 1u);
    EXPECT_EQ(rig.posted_to.front(), "10.0.0.9:6800");
}

TEST(TransferIdentityRoute, VerifiedRouteWithoutLedgerResolutionDrops) {
    TransportRig rig;
    ASSERT_TRUE(rig.transport.accept_inbound("evil-base",
                                             offer_frame("t2"), "dev-unknown"));
    const auto ack = falcon::daemon::rpc::make_transfer_frame(
        0x02, json{{"id", "t2"}, {"ok", true}});
    // No ledger address for the verified device: the frame must not leave,
    // and the self-reported base is never used as a fallback.
    EXPECT_FALSE(rig.transport.transport().send(ack));
    EXPECT_TRUE(rig.posted_to.empty());
}

TEST(TransferIdentityRoute, UnverifiedInboundRouteKeepsSelfReportedBase) {
    TransportRig rig;
    ASSERT_TRUE(rig.transport.accept_inbound("b-base", offer_frame("t3")));
    const auto ack = falcon::daemon::rpc::make_transfer_frame(
        0x02, json{{"id", "t3"}, {"ok", true}});
    // Without the identity gate the historical behavior is unchanged.
    EXPECT_TRUE(rig.transport.transport().send(ack));
    ASSERT_EQ(rig.posted_to.size(), 1u);
    EXPECT_EQ(rig.posted_to.front(), "b-base");
}

// ============================================================================
// HTTP layer: falcon.transferFrame behind the strong identity gate.
// ============================================================================

struct TransferIdentityHttpRig {
    falcon::DownloadEngine engine;
    std::unique_ptr<JsonRpcServer> server;
    std::unique_ptr<TransportRig> transport_rig;
    std::map<std::string, std::string> verified;  // claim header -> fingerprint
    int verify_calls = 0;

    TransferIdentityHttpRig() {
        engine.register_handler(std::make_unique<StubHandler>());
        JsonRpcServerConfig cfg;
        cfg.listen_port = 0;
        cfg.secret.clear();
        cfg.bind_address = "127.0.0.1";
        server = std::make_unique<JsonRpcServer>(&engine, cfg);
        EXPECT_TRUE(server->start());
        server->set_strong_identity_verifier(
            [this](const std::string& header) -> std::string {
                ++verify_calls;
                const auto it = verified.find(header);
                return it == verified.end() ? std::string{} : it->second;
            });
        transport_rig = std::make_unique<TransportRig>();
        server->set_transfer_transport(&transport_rig->transport);
    }

    json call_frame(const std::string& device_header,
                    const std::string& frame_id) {
        json params = json::array({hex_of_offer(frame_id), "peer-base"});
        const json req = {{"jsonrpc", "2.0"},
                          {"id", 1},
                          {"method", "falcon.transferFrame"},
                          {"params", params}};
        std::string http = make_http_post(req.dump());
        if (!device_header.empty()) {
            http.replace(http.find("\r\n\r\n"), 0,
                         "\r\nX-Falcon-Device: " + device_header);
        }
        auto full = raw_request(server->port(), http);
        EXPECT_TRUE(full.has_value());
        if (!full) return json();
        auto body = extract_body(*full);
        EXPECT_TRUE(body.has_value());
        if (!body) return json();
        return json::parse(*body);
    }

    static std::string hex_of_offer(const std::string& id) {
        const auto frame = offer_frame(id.c_str());
        static const char* digits = "0123456789abcdef";
        std::string out;
        out.reserve(frame.size() * 2);
        for (std::uint8_t b : frame) {
            out.push_back(digits[b >> 4]);
            out.push_back(digits[b & 0x0f]);
        }
        return out;
    }
};

TEST(TransferIdentityRoute, FrameWithoutClaimIsRefused) {
    TransferIdentityHttpRig rig;
    const json resp = rig.call_frame({}, "t1");
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32002);
    EXPECT_TRUE(rig.transport_rig->sunk.empty());
}

TEST(TransferIdentityRoute, FrameWithUnknownClaimIsRefused) {
    TransferIdentityHttpRig rig;
    const json resp = rig.call_frame("claim.unknown", "t2");
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32002);
    EXPECT_TRUE(rig.transport_rig->sunk.empty());
}

TEST(TransferIdentityRoute, FrameWithValidClaimBindsVerifiedRoute) {
    TransferIdentityHttpRig rig;
    rig.verified["claim.good"] = "dev-b";
    const json resp = rig.call_frame("claim.good", "t3");
    ASSERT_TRUE(resp.contains("result"));
    EXPECT_TRUE(resp["result"].value("accepted", false));
    ASSERT_EQ(rig.transport_rig->sunk.size(), 1u);

    // The reply to that transfer id goes to the ledger endpoint of the
    // verified device, not to the base the peer claimed in the request.
    const auto ack = falcon::daemon::rpc::make_transfer_frame(
        0x02, json{{"id", "t3"}, {"ok", true}});
    EXPECT_TRUE(rig.transport_rig->transport.transport().send(ack));
    ASSERT_EQ(rig.transport_rig->posted_to.size(), 1u);
    EXPECT_EQ(rig.transport_rig->posted_to.front(), "10.0.0.9:6800");
}

} // namespace
