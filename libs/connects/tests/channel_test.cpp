// DLC-074：设备通道与直接连接回归。
// 验收：两端回环互传固定负载并验证字节一致，断开后无残留读写回调。
#include <falcon/connects/channel.hpp>
#include <falcon/connects/pairing.hpp>

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <vector>

namespace connects = falcon::connects;

namespace {

struct PairedDevices {
    connects::DeviceIdentity alice;
    connects::DeviceIdentity bob;
    connects::PairingResult alice_result;
    connects::PairingResult bob_result;
};

connects::DeviceIdentity make_identity() {
    connects::IdentityLoadResult loaded;
    connects::load_or_create_identity("", loaded);
    return loaded.identity;
}

PairedDevices pair_devices() {
    PairedDevices paired;
    paired.alice = make_identity();
    paired.bob = make_identity();

    connects::PairingInitiator initiator(paired.alice, std::chrono::seconds(10));
    connects::PairingResponder responder(paired.bob);
    connects::PairingInvitation invitation;
    if (initiator.create_invitation("channel-code", invitation)
        != connects::PairingStatus::kOk) {
        return paired;
    }
    connects::PairingResponse response;
    if (responder.respond(invitation, "channel-code", response, paired.bob_result)
        != connects::PairingStatus::kOk) {
        return paired;
    }
    initiator.complete(response, paired.alice_result);
    return paired;
}

std::vector<std::uint8_t> fixed_payload(std::size_t size) {
    std::vector<std::uint8_t> payload;
    payload.reserve(size);
    for (std::size_t i = 0; i < size; ++i) {
        payload.push_back(static_cast<std::uint8_t>((i * 37 + 11) % 256));
    }
    return payload;
}

}  // namespace

TEST(ConnectsChannelTest, LoopbackTransfersFixedPayloadByteForByte) {
    const auto paired = pair_devices();
    const auto alice_config =
        connects::make_channel_config(paired.alice, paired.alice_result);
    const auto bob_config =
        connects::make_channel_config(paired.bob, paired.bob_result);
    auto [alice, bob] =
        connects::make_loopback_channel_pair(alice_config, bob_config);
    ASSERT_NE(alice, nullptr);
    ASSERT_NE(bob, nullptr);
    ASSERT_TRUE(alice->is_open());
    ASSERT_TRUE(bob->is_open());
    EXPECT_EQ(alice->peer_public_key(), paired.bob.public_key);
    EXPECT_EQ(bob->peer_public_key(), paired.alice.public_key);

    std::vector<std::uint8_t> at_bob;
    std::vector<std::uint8_t> at_alice;
    alice->set_data_handler([&](const std::vector<std::uint8_t>& payload) {
        at_alice = payload;
    });
    bob->set_data_handler([&](const std::vector<std::uint8_t>& payload) {
        at_bob = payload;
    });

    const auto payload = fixed_payload(64 * 1024 + 7);
    ASSERT_TRUE(alice->send(payload));
    EXPECT_EQ(at_bob, payload);
    ASSERT_TRUE(bob->send(payload));
    EXPECT_EQ(at_alice, payload);
}

TEST(ConnectsChannelTest, CloseRemovesAllReadWriteCallbacks) {
    const auto paired = pair_devices();
    auto [alice, bob] = connects::make_loopback_channel_pair(
        connects::make_channel_config(paired.alice, paired.alice_result),
        connects::make_channel_config(paired.bob, paired.bob_result));
    ASSERT_NE(alice, nullptr);
    ASSERT_NE(bob, nullptr);

    int data_at_alice = 0;
    int data_at_bob = 0;
    int close_at_alice = 0;
    int close_at_bob = 0;
    alice->set_data_handler([&](const std::vector<std::uint8_t>&) { ++data_at_alice; });
    bob->set_data_handler([&](const std::vector<std::uint8_t>&) { ++data_at_bob; });
    alice->set_close_handler([&] { ++close_at_alice; });
    bob->set_close_handler([&] { ++close_at_bob; });

    const auto payload = fixed_payload(32);
    ASSERT_TRUE(alice->close());
    EXPECT_EQ(close_at_alice, 1);
    EXPECT_EQ(close_at_bob, 1);
    EXPECT_FALSE(alice->is_open());
    EXPECT_FALSE(bob->is_open());
    EXPECT_EQ(alice->state(), connects::ChannelState::kClosed);

    EXPECT_FALSE(alice->send(payload));
    EXPECT_FALSE(bob->send(payload));
    EXPECT_EQ(data_at_alice, 0);
    EXPECT_EQ(data_at_bob, 0);

    // 关闭后重新注册 handler 也不得复活读写回调。
    alice->set_data_handler([&](const std::vector<std::uint8_t>&) { ++data_at_alice; });
    bob->set_data_handler([&](const std::vector<std::uint8_t>&) { ++data_at_bob; });
    EXPECT_FALSE(bob->send(payload));
    EXPECT_EQ(data_at_alice, 0);
    EXPECT_EQ(data_at_bob, 0);

    EXPECT_FALSE(bob->close());
    EXPECT_EQ(close_at_alice, 1);
    EXPECT_EQ(close_at_bob, 1);
}

TEST(ConnectsChannelTest, MismatchedPairingBindingsCannotOpen) {
    const auto first = pair_devices();
    const auto second = pair_devices();
    auto [alice, bob] = connects::make_loopback_channel_pair(
        connects::make_channel_config(first.alice, first.alice_result),
        connects::make_channel_config(second.bob, second.bob_result));
    EXPECT_EQ(alice, nullptr);
    EXPECT_EQ(bob, nullptr);

    const auto self = connects::make_channel_config(first.alice, first.bob_result);
    EXPECT_TRUE((self.local_public_key == std::array<std::uint8_t, 32>{}));
}

TEST(ConnectsChannelTest, DestructionClosesLinkOnce) {
    const auto paired = pair_devices();
    int close_at_alice = 0;
    int close_at_bob = 0;
    {
        auto [alice, bob] = connects::make_loopback_channel_pair(
            connects::make_channel_config(paired.alice, paired.alice_result),
            connects::make_channel_config(paired.bob, paired.bob_result));
        ASSERT_NE(alice, nullptr);
        ASSERT_NE(bob, nullptr);
        alice->set_close_handler([&] { ++close_at_alice; });
        bob->set_close_handler([&] { ++close_at_bob; });
    }
    EXPECT_EQ(close_at_alice, 1);
    EXPECT_EQ(close_at_bob, 1);
}

TEST(ConnectsChannelTest, MoveAssignmentClosesPreviousLinkAndZeroKeysCannotPair) {
    const auto paired = pair_devices();
    const auto alice_config =
        connects::make_channel_config(paired.alice, paired.alice_result);
    const auto bob_config =
        connects::make_channel_config(paired.bob, paired.bob_result);

    auto [first, first_peer] =
        connects::make_loopback_channel_pair(alice_config, bob_config);
    auto [second, second_peer] =
        connects::make_loopback_channel_pair(alice_config, bob_config);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    int closed_first = 0;
    first->set_close_handler([&] { ++closed_first; });
    connects::DeviceChannel moved(std::move(*first));
    EXPECT_TRUE(moved.is_open());
    *first = std::move(moved);  // self-assignment through a moved-from slot
    *first = std::move(*second);  // closes the old link before taking ownership
    EXPECT_EQ(closed_first, 1);
    EXPECT_TRUE(first->is_open());
    EXPECT_FALSE(second->is_open());
    EXPECT_EQ(first->config().session_key, alice_config.session_key);

    connects::DeviceChannelConfig zero = alice_config;
    zero.session_key.fill(0);
    auto [bad_a, bad_b] = connects::make_loopback_channel_pair(zero, zero);
    EXPECT_EQ(bad_a, nullptr);
    EXPECT_EQ(bad_b, nullptr);

    // Matching bindings with a zero session key must also be rejected.
    connects::DeviceChannelConfig zero_bob = bob_config;
    zero_bob.session_key.fill(0);
    auto [bad_local, bad_peer] =
        connects::make_loopback_channel_pair(zero, zero_bob);
    EXPECT_EQ(bad_local, nullptr);
    EXPECT_EQ(bad_peer, nullptr);

    // A moved-from channel has no callbacks; registering them is a safe no-op.
    connects::DeviceChannel closed(std::move(*first));
    EXPECT_FALSE(first->is_open());
    first->set_close_handler([] {});
    first->set_data_handler([](const std::vector<std::uint8_t>&) {});
    first->send({0x01});
    EXPECT_TRUE(closed.is_open());
    closed.close();
}

TEST(ConnectsChannelTest, ThrowingCloseHandlerDoesNotEscapeMoveAssignment) {
    const auto paired = pair_devices();
    const auto alice_config =
        connects::make_channel_config(paired.alice, paired.alice_result);
    const auto bob_config =
        connects::make_channel_config(paired.bob, paired.bob_result);

    auto [first, first_peer] =
        connects::make_loopback_channel_pair(alice_config, bob_config);
    auto [second, second_peer] =
        connects::make_loopback_channel_pair(alice_config, bob_config);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    first->set_close_handler([] { throw std::runtime_error("close failed"); });

    // noexcept move-assignment must swallow the throw from close().
    *first = std::move(*second);
    EXPECT_TRUE(first->is_open());
    EXPECT_FALSE(second->is_open());
}
