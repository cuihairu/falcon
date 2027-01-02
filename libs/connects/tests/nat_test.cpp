// DLC-075：NAT 探测与中继回退回归。
// 验收：模拟直连失败后建立中继且消息只送达一次，直连可用时中继不可用不阻断传输。
#include <falcon/connects/channel.hpp>
#include <falcon/connects/nat.hpp>
#include <falcon/connects/pairing.hpp>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace connects = falcon::connects;

namespace {

connects::DeviceIdentity make_identity() {
    connects::IdentityLoadResult loaded;
    connects::load_or_create_identity("", loaded);
    return loaded.identity;
}

struct PairedDevices {
    connects::DeviceIdentity alice;
    connects::DeviceIdentity bob;
    connects::PairingResult alice_result;
    connects::PairingResult bob_result;
};

PairedDevices pair_devices() {
    PairedDevices paired;
    paired.alice = make_identity();
    paired.bob = make_identity();
    connects::PairingInitiator initiator(paired.alice, std::chrono::seconds(10));
    connects::PairingResponder responder(paired.bob);
    connects::PairingInvitation invitation;
    if (initiator.create_invitation("nat-code", invitation)
        != connects::PairingStatus::kOk) {
        return paired;
    }
    connects::PairingResponse response;
    if (responder.respond(invitation, "nat-code", response, paired.bob_result)
        != connects::PairingStatus::kOk) {
        return paired;
    }
    initiator.complete(response, paired.alice_result);
    return paired;
}

std::vector<std::uint8_t> payload() {
    return std::vector<std::uint8_t>{0x00, 0x01, 0xFE, 0xFF, 0x2A};
}

}  // namespace

TEST(ConnectsNatTest, DirectFailureFallsBackToRelayExactlyOnce) {
    int direct_probes = 0;
    int direct_sends = 0;
    int relay_probes = 0;
    int relay_sends = 0;
    std::vector<std::uint8_t> delivered;

    connects::TransportEndpoint direct{
        connects::TransportKind::kDirect,
        "direct:192.168.1.2:6800",
        [&] {
            ++direct_probes;
            return connects::ProbeResult{false, "symmetric NAT blocked"};
        },
        [&](const std::vector<std::uint8_t>&) {
            ++direct_sends;
            return true;
        },
    };
    connects::TransportEndpoint relay{
        connects::TransportKind::kRelay,
        "relay:203.0.113.9:6800",
        [&] {
            ++relay_probes;
            return connects::ProbeResult{true, "relay established"};
        },
        [&](const std::vector<std::uint8_t>& bytes) {
            ++relay_sends;
            delivered = bytes;
            return true;
        },
    };

    connects::NatFallbackConnector connector(direct, relay);
    const auto result = connector.send_once(payload());
    EXPECT_TRUE(result.delivered);
    EXPECT_EQ(result.transport, connects::TransportKind::kRelay);
    EXPECT_EQ(direct_probes, 1);
    EXPECT_EQ(direct_sends, 0);
    EXPECT_EQ(relay_probes, 1);
    EXPECT_EQ(relay_sends, 1);
    EXPECT_EQ(delivered, payload());
}

TEST(ConnectsNatTest, DirectAvailableSkipsUnavailableRelay) {
    int direct_sends = 0;
    int relay_probes = 0;
    connects::TransportEndpoint direct{
        connects::TransportKind::kDirect,
        "direct:10.0.0.2:6800",
        [&] { return connects::ProbeResult{true, "UDP punch succeeded"}; },
        [&](const std::vector<std::uint8_t>&) {
            ++direct_sends;
            return true;
        },
    };
    connects::TransportEndpoint relay{
        connects::TransportKind::kRelay,
        "relay:unavailable",
        [&] {
            ++relay_probes;
            return connects::ProbeResult{false, "relay offline"};
        },
        [&](const std::vector<std::uint8_t>&) { return true; },
    };

    connects::NatFallbackConnector connector(direct, relay);
    const auto result = connector.send_once(payload());
    EXPECT_TRUE(result.delivered);
    EXPECT_EQ(result.transport, connects::TransportKind::kDirect);
    EXPECT_EQ(direct_sends, 1);
    EXPECT_EQ(relay_probes, 0) << "直连可用时不应探测中继";
}

TEST(ConnectsNatTest, NoAvailableTransportFailsWithoutSending) {
    int direct_sends = 0;
    int relay_sends = 0;
    connects::TransportEndpoint direct{
        connects::TransportKind::kDirect,
        "direct",
        [&] { return connects::ProbeResult{false, "blocked"}; },
        [&](const std::vector<std::uint8_t>&) {
            ++direct_sends;
            return true;
        },
    };
    connects::TransportEndpoint relay{
        connects::TransportKind::kRelay,
        "relay",
        [&] { return connects::ProbeResult{false, "offline"}; },
        [&](const std::vector<std::uint8_t>&) {
            ++relay_sends;
            return true;
        },
    };

    connects::NatFallbackConnector connector(direct, relay);
    const auto result = connector.send_once(payload());
    EXPECT_FALSE(result.delivered);
    EXPECT_EQ(result.transport, connects::TransportKind::kNone);
    EXPECT_EQ(direct_sends, 0);
    EXPECT_EQ(relay_sends, 0);
}

TEST(ConnectsNatTest, DirectSendFailureDoesNotRetryViaRelay) {
    int relay_probes = 0;
    int relay_sends = 0;
    connects::TransportEndpoint direct{
        connects::TransportKind::kDirect,
        "direct",
        [&] { return connects::ProbeResult{true, "probe ok"}; },
        [&](const std::vector<std::uint8_t>&) { return false; },
    };
    connects::TransportEndpoint relay{
        connects::TransportKind::kRelay,
        "relay",
        [&] {
            ++relay_probes;
            return connects::ProbeResult{true, "ready"};
        },
        [&](const std::vector<std::uint8_t>&) {
            ++relay_sends;
            return true;
        },
    };

    connects::NatFallbackConnector connector(direct, relay);
    const auto result = connector.send_once(payload());
    EXPECT_FALSE(result.delivered);
    EXPECT_NE(result.reason.find("duplicate"), std::string::npos);
    EXPECT_EQ(relay_probes, 0);
    EXPECT_EQ(relay_sends, 0);
}

TEST(ConnectsNatTest, RelayFallbackWorksOverBoundDeviceChannel) {
    const auto paired = pair_devices();
    const auto alice_config =
        connects::make_channel_config(paired.alice, paired.alice_result);
    const auto bob_config =
        connects::make_channel_config(paired.bob, paired.bob_result);
    auto [relay_a, relay_b] =
        connects::make_loopback_channel_pair(alice_config, bob_config);
    ASSERT_NE(relay_a, nullptr);
    ASSERT_NE(relay_b, nullptr);

    std::vector<std::uint8_t> received;
    int receive_calls = 0;
    relay_b->set_data_handler([&](const std::vector<std::uint8_t>& bytes) {
        ++receive_calls;
        received = bytes;
    });

    connects::TransportEndpoint direct{
        connects::TransportKind::kDirect,
        "direct:blocked",
        [] { return connects::ProbeResult{false, "NAT blocked"}; },
        [](const std::vector<std::uint8_t>&) { return false; },
    };
    connects::TransportEndpoint relay{
        connects::TransportKind::kRelay,
        "relay:channel",
        [&] {
            return connects::ProbeResult{relay_a->is_open(),
                                         "bound channel is open"};
        },
        [&](const std::vector<std::uint8_t>& bytes) {
            return relay_a->send(bytes);
        },
    };

    connects::NatFallbackConnector connector(direct, relay);
    const auto result = connector.send_once(payload());
    EXPECT_TRUE(result.delivered);
    EXPECT_EQ(result.transport, connects::TransportKind::kRelay);
    EXPECT_EQ(receive_calls, 1);
    EXPECT_EQ(received, payload());
}

TEST(ConnectsNatTest, MissingSendersAndFailedRelaySendReportFailure) {
    const connects::TransportEndpoint direct_no_send{
        connects::TransportKind::kDirect, "direct:no-sender",
        [] { return connects::ProbeResult{true, "direct reachable"}; },
        nullptr,
    };
    const connects::TransportEndpoint relay_no_send{
        connects::TransportKind::kRelay, "relay:no-sender",
        [] { return connects::ProbeResult{true, "relay reachable"}; },
        nullptr,
    };
    connects::NatFallbackConnector missing_direct(direct_no_send, relay_no_send);
    const auto direct_result = missing_direct.send_once(payload());
    EXPECT_FALSE(direct_result.delivered);
    EXPECT_NE(direct_result.reason.find("direct route selected"), std::string::npos);

    const connects::TransportEndpoint direct_blocked{
        connects::TransportKind::kDirect, "direct:blocked",
        [] { return connects::ProbeResult{false, "NAT blocked"}; },
        nullptr,
    };
    connects::NatFallbackConnector missing_relay(direct_blocked, relay_no_send);
    const auto relay_result = missing_relay.send_once(payload());
    EXPECT_FALSE(relay_result.delivered);
    EXPECT_NE(relay_result.reason.find("relay route selected"), std::string::npos);

    const connects::TransportEndpoint relay_failing{
        connects::TransportKind::kRelay, "relay:failing",
        [] { return connects::ProbeResult{true, "relay reachable"}; },
        [](const std::vector<std::uint8_t>&) { return false; },
    };
    connects::NatFallbackConnector failing_relay(direct_blocked, relay_failing);
    const auto failed_result = failing_relay.send_once(payload());
    EXPECT_FALSE(failed_result.delivered);
    EXPECT_NE(failed_result.reason.find("relay send failed"), std::string::npos);
}
