// DLC-073：配对与信任建立回归。
// 验收：无账号两端完成邀请，过期、重放和错误口令均失败，不产生多余成员。
#include <falcon/connects/pairing.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>

namespace connects = falcon::connects;

namespace {

connects::DeviceIdentity make_identity() {
    connects::IdentityLoadResult loaded;
    connects::load_or_create_identity("", loaded);  // 内存身份，不落盘
    return loaded.identity;
}

std::pair<std::shared_ptr<std::int64_t>, std::function<std::int64_t()>>
make_clock(std::int64_t start_ms) {
    auto now = std::make_shared<std::int64_t>(start_ms);
    return {now, [now] { return *now; }};
}

}  // namespace

TEST(ConnectsPairingTest, LoopbackEstablishesTrustWithoutAccount) {
    const auto alice = make_identity();
    const auto bob = make_identity();
    auto [alice_clock, alice_now] = make_clock(1000000);
    auto [bob_clock, bob_now] = make_clock(1000000);
    (void)alice_clock;
    (void)bob_clock;

    connects::PairingInitiator initiator(alice, std::chrono::seconds(10), alice_now);
    connects::PairingResponder responder(bob, bob_now);

    connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation("flcn-ab12-cd34", invitation),
              connects::PairingStatus::kOk);

    connects::PairingResponse response;
    connects::PairingResult responder_result;
    ASSERT_EQ(responder.respond(invitation, "FLCN-AB12-CD34", response,
                                responder_result),
              connects::PairingStatus::kOk);

    connects::PairingResult initiator_result;
    ASSERT_EQ(initiator.complete(response, initiator_result),
              connects::PairingStatus::kOk);
    EXPECT_EQ(initiator_result.session_key, responder_result.session_key);
    EXPECT_EQ(initiator_result.peer_public_key, bob.public_key);
    EXPECT_EQ(responder_result.peer_public_key, alice.public_key);
    EXPECT_FALSE(initiator.is_pending());

    connects::PairingTrustStore alice_trust(alice.public_key);
    connects::PairingTrustStore bob_trust(bob.public_key);
    ASSERT_EQ(alice_trust.size(), 1u);
    ASSERT_EQ(bob_trust.size(), 1u);

    EXPECT_TRUE(alice_trust.establish(initiator_result));
    EXPECT_TRUE(bob_trust.establish(responder_result));
    EXPECT_EQ(alice_trust.size(), 2u);
    EXPECT_EQ(bob_trust.size(), 2u);
    EXPECT_TRUE(alice_trust.is_trusted(bob.public_key));
    EXPECT_TRUE(bob_trust.is_trusted(alice.public_key));

    // 重复建立信任不应新增成员。
    EXPECT_TRUE(alice_trust.establish(initiator_result));
    EXPECT_EQ(alice_trust.size(), 2u);
}

TEST(ConnectsPairingTest, WrongCodeFailsWithoutTrust) {
    const auto alice = make_identity();
    const auto bob = make_identity();
    auto [alice_clock, alice_now] = make_clock(2000000);
    auto [bob_clock, bob_now] = make_clock(2000000);
    (void)alice_clock;
    (void)bob_clock;

    connects::PairingInitiator initiator(alice, std::chrono::seconds(10), alice_now);
    connects::PairingResponder responder(bob, bob_now);
    connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation("correct-horse", invitation),
              connects::PairingStatus::kOk);

    connects::PairingResponse response;
    connects::PairingResult result;
    EXPECT_EQ(responder.respond(invitation, "wrong-battery", response, result),
              connects::PairingStatus::kConfirmationFailed);
    EXPECT_TRUE(initiator.is_pending());

    connects::PairingTrustStore trust(bob.public_key);
    EXPECT_FALSE(trust.establish(result));
    EXPECT_EQ(trust.size(), 1u);
}

TEST(ConnectsPairingTest, ExpiredInvitationFailsWithoutTrust) {
    const auto alice = make_identity();
    const auto bob = make_identity();
    auto [alice_clock, alice_now] = make_clock(3000000);
    auto [bob_clock, bob_now] = make_clock(3000000);

    connects::PairingInitiator initiator(alice, std::chrono::milliseconds(1000),
                                         alice_now);
    connects::PairingResponder responder(bob, bob_now);
    connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation("expiry-code", invitation),
              connects::PairingStatus::kOk);

    *bob_clock += 1001;
    connects::PairingResponse response;
    connects::PairingResult result;
    EXPECT_EQ(responder.respond(invitation, "expiry-code", response, result),
              connects::PairingStatus::kExpired);

    connects::PairingTrustStore trust(bob.public_key);
    EXPECT_FALSE(trust.establish(result));
    EXPECT_EQ(trust.size(), 1u);
}

TEST(ConnectsPairingTest, ReplayedInvitationAndResponseFail) {
    const auto alice = make_identity();
    const auto bob = make_identity();
    auto [alice_clock, alice_now] = make_clock(4000000);
    auto [bob_clock, bob_now] = make_clock(4000000);
    (void)alice_clock;
    (void)bob_clock;

    connects::PairingInitiator initiator(alice, std::chrono::seconds(10), alice_now);
    connects::PairingResponder responder(bob, bob_now);
    connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation("replay-code", invitation),
              connects::PairingStatus::kOk);

    connects::PairingResponse response;
    connects::PairingResult responder_result;
    ASSERT_EQ(responder.respond(invitation, "replay-code", response,
                                responder_result),
              connects::PairingStatus::kOk);

    connects::PairingResponse replayed_response;
    connects::PairingResult replayed_responder_result;
    EXPECT_EQ(responder.respond(invitation, "replay-code", replayed_response,
                                replayed_responder_result),
              connects::PairingStatus::kAlreadyUsed);

    connects::PairingResult initiator_result;
    EXPECT_EQ(initiator.complete(response, initiator_result),
              connects::PairingStatus::kOk);
    connects::PairingResult replayed_initiator_result;
    EXPECT_EQ(initiator.complete(response, replayed_initiator_result),
              connects::PairingStatus::kAlreadyUsed);

    connects::PairingTrustStore trust(alice.public_key);
    EXPECT_TRUE(trust.establish(initiator_result));
    EXPECT_FALSE(trust.establish(replayed_initiator_result));
    EXPECT_EQ(trust.size(), 2u);
}

TEST(ConnectsPairingTest, TamperedResponderIdentityIsRejected) {
    const auto alice = make_identity();
    const auto bob = make_identity();
    auto [alice_clock, alice_now] = make_clock(5000000);
    auto [bob_clock, bob_now] = make_clock(5000000);
    (void)alice_clock;
    (void)bob_clock;

    connects::PairingInitiator initiator(alice, std::chrono::seconds(10), alice_now);
    connects::PairingResponder responder(bob, bob_now);
    connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation("tamper-code", invitation),
              connects::PairingStatus::kOk);

    connects::PairingResponse response;
    connects::PairingResult responder_result;
    ASSERT_EQ(responder.respond(invitation, "tamper-code", response,
                                responder_result),
              connects::PairingStatus::kOk);
    response.responder_public_key = make_identity().public_key;

    connects::PairingResult result;
    EXPECT_EQ(initiator.complete(response, result),
              connects::PairingStatus::kIdentityRejected);

    connects::PairingTrustStore trust(alice.public_key);
    EXPECT_FALSE(trust.establish(result));
    EXPECT_EQ(trust.size(), 1u);
}

TEST(ConnectsPairingTest, RepeatedWrongCodesLockNonce) {
    const auto alice = make_identity();
    const auto bob = make_identity();
    auto [alice_clock, alice_now] = make_clock(6000000);
    auto [bob_clock, bob_now] = make_clock(6000000);
    (void)alice_clock;
    (void)bob_clock;

    connects::PairingInitiator initiator(alice, std::chrono::seconds(10), alice_now);
    connects::PairingResponder responder(bob, bob_now);
    connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation("locked-code", invitation),
              connects::PairingStatus::kOk);

    for (int i = 0; i < 3; ++i) {
        connects::PairingResponse response;
        connects::PairingResult result;
        EXPECT_EQ(responder.respond(invitation, "bad-code", response, result),
                  connects::PairingStatus::kConfirmationFailed);
    }
    connects::PairingResponse response;
    connects::PairingResult result;
    EXPECT_EQ(responder.respond(invitation, "locked-code", response, result),
              connects::PairingStatus::kAlreadyUsed);
}

TEST(ConnectsPairingTest, StatusMessagesAndCodeNormalization) {
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kOk), "ok");
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kBadCodeFormat),
              "invalid pairing code");
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kExpired),
              "pairing invitation expired");
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kAlreadyUsed),
              "pairing nonce already used");
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kConfirmationFailed),
              "pairing confirmation failed");
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kIdentityRejected),
              "device identity rejected");
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kBadVersion),
              "unsupported pairing version");
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kBadFrame),
              "malformed pairing frame");
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kWrongState),
              "unexpected pairing state");
    EXPECT_EQ(connects::pairing_status_message(connects::PairingStatus::kCrypto),
              "cryptographic operation failed");
    EXPECT_EQ(connects::pairing_status_message(static_cast<connects::PairingStatus>(99)),
              "unknown pairing status");
    EXPECT_EQ(connects::normalize_pairing_code(" flcn-ab12 CD34! "), "FLCNAB12CD34");
    EXPECT_TRUE(connects::normalize_pairing_code("  ---  ").empty());

    connects::PairingTrustStore store(make_identity().public_key);
    connects::PairingTrustStore moved(std::move(store));
    connects::PairingTrustStore assigned(make_identity().public_key);
    assigned = std::move(moved);
    EXPECT_FALSE(assigned.establish(connects::PairingResult{}));
}

TEST(ConnectsPairingTest, InitiatorRejectsInvalidStatesAndFrames) {
    const auto alice = make_identity();
    const auto bob = make_identity();
    auto [clock, now] = make_clock(3000000);
    (void)clock;
    connects::PairingInitiator initiator(alice, std::chrono::seconds(10), now);
    connects::PairingInvitation invitation;
    EXPECT_EQ(initiator.create_invitation("!!!", invitation),
              connects::PairingStatus::kBadCodeFormat);

    connects::PairingResult early_result;
    EXPECT_EQ(initiator.complete({}, early_result),
              connects::PairingStatus::kAlreadyUsed);

    ASSERT_EQ(initiator.create_invitation("abcd-1234", invitation),
              connects::PairingStatus::kOk);
    EXPECT_EQ(initiator.create_invitation("abcd-1234", invitation),
              connects::PairingStatus::kWrongState);

    connects::PairingResponder responder(bob, now);
    connects::PairingResponse response;
    connects::PairingResult responder_result;
    ASSERT_EQ(responder.respond(invitation, "ABCD-1234", response, responder_result),
              connects::PairingStatus::kOk);

    auto bad_version = response;
    bad_version.version += 1;
    EXPECT_EQ(initiator.complete(bad_version, early_result),
              connects::PairingStatus::kBadVersion);
    auto bad_nonce = response;
    bad_nonce.nonce[0] ^= 1;
    EXPECT_EQ(initiator.complete(bad_nonce, early_result),
              connects::PairingStatus::kWrongState);
    auto bad_expiry = response;
    bad_expiry.expires_at_ms += 1;
    EXPECT_EQ(initiator.complete(bad_expiry, early_result),
              connects::PairingStatus::kBadFrame);
    auto zero_peer = response;
    zero_peer.responder_public_key.fill(0);
    EXPECT_EQ(initiator.complete(zero_peer, early_result),
              connects::PairingStatus::kBadFrame);
    auto bad_signature = response;
    bad_signature.signature[0] ^= 1;
    EXPECT_EQ(initiator.complete(bad_signature, early_result),
              connects::PairingStatus::kIdentityRejected);
    auto bad_proof = response;
    bad_proof.proof[0] ^= 1;
    EXPECT_EQ(initiator.complete(bad_proof, early_result),
              connects::PairingStatus::kConfirmationFailed);

    // Advance past expiry before completing the still-pending invitation.
    *clock += 20000;
    EXPECT_EQ(initiator.complete(response, early_result),
              connects::PairingStatus::kExpired);
    EXPECT_FALSE(initiator.is_pending());
}

TEST(ConnectsPairingTest, ResponderRejectsMalformedAndReplayedInvitations) {
    const auto alice = make_identity();
    const auto bob = make_identity();
    auto [clock, now] = make_clock(4000000);
    (void)clock;
    connects::PairingInitiator initiator(alice, std::chrono::seconds(10), now);
    connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation("wxyz-9876", invitation),
              connects::PairingStatus::kOk);

    connects::PairingResponder responder(bob, now);
    connects::PairingResponse response;
    connects::PairingResult result;

    auto bad_version = invitation;
    bad_version.version += 1;
    EXPECT_EQ(responder.respond(bad_version, "WXYZ-9876", response, result),
              connects::PairingStatus::kBadVersion);
    auto zero_nonce = invitation;
    zero_nonce.nonce.fill(0);
    EXPECT_EQ(responder.respond(zero_nonce, "WXYZ-9876", response, result),
              connects::PairingStatus::kBadFrame);
    auto zero_key = invitation;
    zero_key.initiator_public_key.fill(0);
    EXPECT_EQ(responder.respond(zero_key, "WXYZ-9876", response, result),
              connects::PairingStatus::kBadFrame);
    EXPECT_EQ(responder.respond(invitation, "WXYZ-9876", response, result),
              connects::PairingStatus::kOk);
    EXPECT_EQ(responder.respond(invitation, "WXYZ-9876", response, result),
              connects::PairingStatus::kAlreadyUsed);

    // Self-pairing and invalid initiator signature are rejected before code use.
    connects::PairingInitiator self_initiator(bob, std::chrono::seconds(10), now);
    connects::PairingInvitation self_invitation;
    ASSERT_EQ(self_initiator.create_invitation("self-0001", self_invitation),
              connects::PairingStatus::kOk);
    EXPECT_EQ(responder.respond(self_invitation, "SELF-0001", response, result),
              connects::PairingStatus::kIdentityRejected);

    // Fresh invitation: tampered signature is rejected before expiry.
    *clock += 20000;
    connects::PairingInitiator late_initiator(alice, std::chrono::seconds(10), now);
    connects::PairingInvitation late;
    ASSERT_EQ(late_initiator.create_invitation("late-0003", late),
              connects::PairingStatus::kOk);
    auto bad_sig = late;
    bad_sig.signature[0] ^= 1;
    EXPECT_EQ(responder.respond(bad_sig, "LATE-0003", response, result),
              connects::PairingStatus::kIdentityRejected);

    *clock += 20000;
    EXPECT_EQ(responder.respond(late, "LATE-0003", response, result),
              connects::PairingStatus::kExpired);
}
