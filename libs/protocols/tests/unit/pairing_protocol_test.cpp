//! One-time-code pairing orchestration (DDC-004): both-side key
//! confirmation over a real SPAKE2 loopback, Ed25519 identity exchange,
//! and the one-time-code semantics — wrong code / expired window /
//! replayed code / exhausted attempts all fail closed.
//!
//! The loopback driver pumps real protocol frames between an initiator
//! and a responder instance, exactly as a transport (RPC relay, DDC
//! signaling channel) would; the scrypt stretching is exercised for real
//! (each exchange costs ~2 x 60ms, acceptable for the handful of cases).

#include <falcon/protocols/net/pairing_protocol.hpp>
#include <falcon/protocols/net/spake2.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

using falcon::net::kFrameAbort;
using falcon::net::kFrameConfirmA;
using falcon::net::kFrameConfirmB;
using falcon::net::kFrameIdentityA;
using falcon::net::kFrameIdentityB;
using falcon::net::kFramePA;
using falcon::net::kFramePB;
using falcon::net::kPairingIdentityPayloadBytes;
using falcon::net::kPairingProtocolVersion;
using falcon::net::PairingCodeBoard;
using falcon::net::PairingError;
using falcon::net::PairingExchange;
using falcon::net::PairingIdentityKey;
using falcon::net::pairing_error_message;
using falcon::net::normalize_pairing_code;

PairingIdentityKey identity_from_seed(uint8_t seed_byte)
{
    std::array<uint8_t, 32> seed{};
    seed.fill(seed_byte);
    falcon::net::DeviceIdentity id;
    if (!falcon::net::ed25519_keypair_from_seed(seed, id)) {
        ADD_FAILURE() << "ed25519_keypair_from_seed failed";
        return {};
    }
    PairingIdentityKey key;
    key.public_key = id.public_key;
    key.secret_key = id.secret_key;
    return key;
}

/// The initiator accepts code @p code_a, the responder code @p code_b.
struct ExchangePair {
    std::unique_ptr<PairingExchange> a;
    std::unique_ptr<PairingExchange> b;
    std::int64_t now = 1000;
    int ttl = 120;

    explicit ExchangePair(const std::string& code_a, const std::string& code_b)
    {
        PairingExchange::Config ca;
        ca.code = code_a;
        ca.identity = identity_from_seed(0xA1);
        ca.ttl_seconds = ttl;
        ca.now = [this] { return now; };
        PairingExchange::Config cb = ca;
        cb.code = code_b;
        cb.identity = identity_from_seed(0xB2);
        PairingError e = PairingError::kOk;
        a = PairingExchange::initiator(ca, &e);
        b = PairingExchange::responder(cb, &e);
    }

    explicit ExchangePair(const std::string& code)
        : ExchangePair(code, code)
    {
    }
};

/// Pump frames between the two sides until both reach a terminal state
/// (or the hop budget runs out — a protocol livelock would show up here).
void drive_exchange(PairingExchange& a, PairingExchange& b)
{
    std::deque<std::vector<uint8_t>> to_a;
    std::deque<std::vector<uint8_t>> to_b;
    for (auto& f : a.start()) {
        to_b.push_back(f);
    }
    for (auto& f : b.start()) {
        to_a.push_back(f);
    }
    int hops = 0;
    while ((!a.is_finished() || !b.is_finished()) && hops++ < 32) {
        if (!to_b.empty()) {
            const std::vector<uint8_t> frame = to_b.front();
            to_b.pop_front();
            for (auto& out : b.feed(frame)) {
                to_a.push_back(out);
            }
        } else if (!to_a.empty()) {
            const std::vector<uint8_t> frame = to_a.front();
            to_a.pop_front();
            for (auto& out : a.feed(frame)) {
                to_b.push_back(out);
            }
        } else {
            break;
        }
    }
}

std::vector<uint8_t> raw_frame(uint8_t type, const std::vector<uint8_t>& payload)
{
    std::vector<uint8_t> wire;
    wire.push_back(type);
    wire.push_back(kPairingProtocolVersion);
    wire.insert(wire.end(), payload.begin(), payload.end());
    return wire;
}

TEST(NormalizePairingCodeTest, ToleratesCaseSeparatorsAndWhitespace)
{
    EXPECT_EQ(normalize_pairing_code("abcd-2345"), "ABCD2345");
    EXPECT_EQ(normalize_pairing_code(" ab cd 23 45 "), "ABCD2345");
    EXPECT_EQ(normalize_pairing_code("AbCd\t2345\r\n"), "ABCD2345");
    EXPECT_EQ(normalize_pairing_code("---"), "");
    EXPECT_EQ(normalize_pairing_code(""), "");
}

TEST(NormalizePairingCodeTest, ErrorMessageCoversEveryError)
{
    // Every enum value maps to a non-empty human-readable reason (the RPC
    // layer returns these verbatim — DDC-005).
    for (int e = 0; e <= static_cast<int>(PairingError::kCrypto); ++e) {
        EXPECT_FALSE(pairing_error_message(static_cast<PairingError>(e)).empty())
            << "error " << e;
    }
}

TEST(PairingCodeBoardTest, IssueAdmitConsumeLifecycle)
{
    std::int64_t now = 1000;
    PairingCodeBoard board({}, [&now] { return now; });

    std::string normalized;
    // unknown code
    EXPECT_EQ(board.admit("ZZZZ9999", normalized), PairingError::kNoLiveSession);

    board.issue("ABCD-2345");
    // admission tolerates lowercase / missing dashes
    ASSERT_EQ(board.admit("abcd 2345", normalized), PairingError::kOk);
    EXPECT_EQ(normalized, "ABCD2345");
    EXPECT_TRUE(board.is_live("ABCD2345"));

    // within TTL
    now += 119;
    EXPECT_EQ(board.admit("ABCD2345", normalized), PairingError::kOk);

    // consume → replay fails forever
    board.consume(normalized);
    EXPECT_EQ(board.admit("ABCD2345", normalized), PairingError::kAlreadyUsed);
    EXPECT_FALSE(board.is_live("ABCD2345"));
}

TEST(PairingCodeBoardTest, ExpiredWindowIsRejected)
{
    std::int64_t now = 1000;
    PairingCodeBoard board({}, [&now] { return now; });
    board.issue("ABCD2345");
    std::string normalized;
    now += 121; // ttl = 120
    EXPECT_EQ(board.admit("ABCD2345", normalized), PairingError::kExpired);
    EXPECT_FALSE(board.is_live("ABCD2345"));

    // re-issue refreshes the deadline (and the attempt counter)
    board.issue("ABCD2345");
    EXPECT_EQ(board.admit("ABCD2345", normalized), PairingError::kOk);
}

TEST(PairingCodeBoardTest, AttemptsLockoutBlocksOnlineGuessing)
{
    PairingCodeBoard::Policy policy;
    policy.max_attempts = 3;
    PairingCodeBoard board(policy, [] { return 1000; });
    board.issue("ABCD2345");
    std::string normalized;
    ASSERT_EQ(board.admit("ABCD2345", normalized), PairingError::kOk);

    board.register_failure(normalized);
    EXPECT_EQ(board.admit("ABCD2345", normalized), PairingError::kOk);
    board.register_failure(normalized);
    EXPECT_EQ(board.admit("ABCD2345", normalized), PairingError::kOk);
    board.register_failure(normalized);
    EXPECT_EQ(board.admit("ABCD2345", normalized), PairingError::kAttemptsExhausted);
    EXPECT_FALSE(board.is_live("ABCD2345"));

    // blank / empty typed codes are a format error, not a session error
    EXPECT_EQ(board.admit("--", normalized), PairingError::kBadCodeFormat);
}

// --- full protocol loopback -------------------------------------------------

TEST(PairingExchangeTest, HappyPathBothSidesCompleteWithMatchingKeys)
{
    ExchangePair pair("GK4M-2WXQ-9R7T");
    ASSERT_TRUE(pair.a);
    ASSERT_TRUE(pair.b);
    drive_exchange(*pair.a, *pair.b);

    const falcon::net::PairingResult ra = pair.a->poll();
    const falcon::net::PairingResult rb = pair.b->poll();
    EXPECT_TRUE(pair.a->is_finished());
    EXPECT_TRUE(pair.b->is_finished());
    ASSERT_TRUE(ra.completed) << pairing_error_message(ra.error);
    ASSERT_TRUE(rb.completed) << pairing_error_message(rb.error);

    // Same session key on both sides
    EXPECT_EQ(ra.session_key, rb.session_key);
    EXPECT_EQ(ra.session_key.size(), falcon::net::kPairingSessionKeyBytes);

    // Cross-swapped peer identities
    EXPECT_EQ(ra.peer_public_key, identity_from_seed(0xB2).public_key);
    EXPECT_EQ(rb.peer_public_key, identity_from_seed(0xA1).public_key);

    // poll() is sticky
    EXPECT_EQ(pair.a->poll().completed, true);
    EXPECT_EQ(pair.a->poll().session_key, ra.session_key);

    // No lingering farewell frame after success
    EXPECT_TRUE(pair.a->abort_frame().empty());
    EXPECT_TRUE(pair.b->abort_frame().empty());
}

TEST(PairingExchangeTest, WrongCodeFailsKeyConfirmation)
{
    ExchangePair pair("GK4M2WXQ9R7T", "GK4M2WXQ9R7U"); // last symbol differs
    ASSERT_TRUE(pair.a);
    ASSERT_TRUE(pair.b);
    drive_exchange(*pair.a, *pair.b);

    // The responder is the first to check a confirmation tag → it reports
    // the mismatch; the initiator learns of it via the peer abort frame.
    const falcon::net::PairingResult rb = pair.b->poll();
    const falcon::net::PairingResult ra = pair.a->poll();
    EXPECT_FALSE(ra.completed);
    EXPECT_FALSE(rb.completed);
    EXPECT_EQ(rb.error, PairingError::kConfirmationFailed);
    EXPECT_EQ(ra.error, PairingError::kAbortedByPeer);
}

TEST(PairingExchangeTest, ExpiredExchangeIsRefused)
{
    ExchangePair pair("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair.a);
    ASSERT_TRUE(pair.b);

    const auto frames = pair.a->start();
    ASSERT_EQ(frames.size(), 1u);
    pair.now += pair.ttl + 1; // deadline passed before any frame is fed
    const auto replies = pair.b->feed(frames[0]);
    EXPECT_EQ(pair.b->poll().error, PairingError::kExpired);
    ASSERT_EQ(replies.size(), 1u); // abort frame
    EXPECT_EQ(replies[0][0], kFrameAbort);

    // The initiator handles the abort — but its own deadline has passed
    // too (shared clock), and a local expiry is checked before the frame
    // type, so it reports kExpired rather than kAbortedByPeer.
    pair.a->feed(replies[0]);
    EXPECT_EQ(pair.a->poll().error, PairingError::kExpired);
}

TEST(PairingExchangeTest, ReplayedAndReorderedFramesAreRejected)
{
    ExchangePair pair("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair.a);
    ASSERT_TRUE(pair.b);

    const auto p_a = pair.a->start();
    ASSERT_EQ(p_a.size(), 1u);
    ASSERT_EQ(p_a[0][0], kFramePA);

    // First pA is accepted (reply = pB), a replayed pA is not
    const auto p_b = pair.b->feed(p_a[0]);
    ASSERT_FALSE(p_b.empty());
    EXPECT_EQ(p_b[0][0], kFramePB);
    const auto dup = pair.b->feed(p_a[0]);
    EXPECT_EQ(dup.size(), 1u);
    EXPECT_EQ(dup[0][0], kFrameAbort);
    EXPECT_EQ(pair.b->poll().error, PairingError::kWrongState);

    // Out-of-order delivery on the initiator: cA before pB
    ExchangePair pair2("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair2.a);
    ASSERT_EQ(pair2.a->start().size(), 1u);
    const auto c_early = pair2.a->feed(raw_frame(kFrameConfirmA, {}));
    ASSERT_EQ(c_early.size(), 1u);
    EXPECT_EQ(c_early[0][0], kFrameAbort);
    EXPECT_EQ(pair2.a->poll().error, PairingError::kWrongState);
}

TEST(PairingExchangeTest, FrameAfterCompletionIsReplay)
{
    ExchangePair pair("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair.a);
    ASSERT_TRUE(pair.b);
    drive_exchange(*pair.a, *pair.b);
    ASSERT_TRUE(pair.b->poll().completed);

    // Any frame — even a genuine one — hits a consumed session: ignored
    // with no reply, and the sticky completed result is untouched
    const auto p_a = raw_frame(kFramePA,
                               std::vector<uint8_t>(falcon::net::kSpake2ShareBytes, 0x04));
    const auto replies = pair.b->feed(p_a);
    EXPECT_TRUE(replies.empty());
    EXPECT_TRUE(pair.b->poll().completed);
}

TEST(PairingExchangeTest, PeerAbortIsTerminal)
{
    ExchangePair pair("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair.a);
    ASSERT_TRUE(pair.b);
    ASSERT_EQ(pair.a->start().size(), 1u);

    const auto replies = pair.a->feed(raw_frame(kFrameAbort, {}));
    EXPECT_EQ(pair.a->poll().error, PairingError::kAbortedByPeer);
    EXPECT_FALSE(pair.a->poll().completed);
    EXPECT_TRUE(replies.empty()) << "no retaliation frame after peer abort";
}

TEST(PairingExchangeTest, BadVersionIsRejected)
{
    ExchangePair pair("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair.a);
    ASSERT_TRUE(pair.b);
    ASSERT_EQ(pair.a->start().size(), 1u);

    std::vector<uint8_t> wire = raw_frame(kFramePA, std::vector<uint8_t>(65, 0x04));
    wire[1] = kPairingProtocolVersion + 1;
    const auto replies = pair.a->feed(wire);
    EXPECT_EQ(pair.a->poll().error, PairingError::kBadVersion);
    ASSERT_EQ(replies.size(), 1u);
    EXPECT_EQ(replies[0][0], kFrameAbort);
}

TEST(PairingExchangeTest, MalformedFramesAreRejected)
{
    ExchangePair pair("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair.a);
    ASSERT_EQ(pair.a->start().size(), 1u);
    // Empty / undersized wire bytes are a frame-format error
    const auto empty = pair.a->feed({});
    EXPECT_EQ(pair.a->poll().error, PairingError::kBadFrame);
    EXPECT_EQ(empty.size(), 1u);
    EXPECT_EQ(empty[0][0], kFrameAbort);

    // A well-formed frame of an unknown type is a sequencing violation
    ExchangePair pair2("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair2.a);
    ASSERT_EQ(pair2.a->start().size(), 1u);
    const auto unknown = pair2.a->feed(raw_frame(0x7F, {}));
    EXPECT_EQ(pair2.a->poll().error, PairingError::kWrongState);
    EXPECT_EQ(unknown.size(), 1u);
}

TEST(PairingExchangeTest, TamperedIdentityIsRejected)
{
    ExchangePair pair("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair.a);
    ASSERT_TRUE(pair.b);

    // Drive manually so the identityB frame can be corrupted in flight
    const auto p_a = pair.a->start();
    ASSERT_EQ(p_a.size(), 1u);
    const auto p_b = pair.b->feed(p_a[0]);
    ASSERT_EQ(p_b.size(), 1u);
    const auto ca = pair.a->feed(p_b[0]);
    ASSERT_EQ(ca.size(), 1u); // cA
    const auto cb = pair.b->feed(ca[0]);
    ASSERT_EQ(cb.size(), 2u); // cB + identityB
    EXPECT_EQ(cb[0][0], kFrameConfirmB);
    EXPECT_EQ(cb[1][0], kFrameIdentityB);
    EXPECT_EQ(cb[1].size(), 2u + kPairingIdentityPayloadBytes);

    // The initiator consumes cB first (identityA queued), then the
    // corrupted identityB arrives
    ASSERT_EQ(pair.a->feed(cb[0]).size(), 1u); // identityA out
    std::vector<uint8_t> tampered = cb[1];
    tampered[2 + 5] ^= 0x01; // flip a pubkey bit
    const auto replies = pair.a->feed(tampered);
    EXPECT_EQ(pair.a->poll().error, PairingError::kIdentityRejected);
    EXPECT_FALSE(pair.a->poll().completed);
    ASSERT_EQ(replies.size(), 1u);
    EXPECT_EQ(replies[0][0], kFrameAbort);

    // Mirror direction: a fabricated identityA is refused by the responder
    // (drive to kResponderWaitIdentityA, then feed garbage)
    ExchangePair pair2("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair2.a);
    ASSERT_TRUE(pair2.b);
    const auto p_a2 = pair2.a->start();
    ASSERT_EQ(p_a2.size(), 1u);
    const auto p_b2 = pair2.b->feed(p_a2[0]);
    ASSERT_EQ(p_b2.size(), 1u);
    const auto ca2 = pair2.a->feed(p_b2[0]);
    ASSERT_EQ(ca2.size(), 1u);
    const auto cb2 = pair2.b->feed(ca2[0]);
    ASSERT_EQ(cb2.size(), 2u);
    const auto id_replies = pair2.b->feed(raw_frame(
        kFrameIdentityA,
        std::vector<uint8_t>(kPairingIdentityPayloadBytes, 0x11)));
    EXPECT_EQ(pair2.b->poll().error, PairingError::kIdentityRejected);
    EXPECT_FALSE(pair2.b->poll().completed);
    ASSERT_EQ(id_replies.size(), 1u);
    EXPECT_EQ(id_replies[0][0], kFrameAbort);
}

TEST(PairingExchangeTest, InitiatorAbortsSendFarewellFrame)
{
    ExchangePair pair("GK4M2WXQ9R7T");
    ASSERT_TRUE(pair.a);
    ASSERT_TRUE(pair.b);
    ASSERT_EQ(pair.a->start().size(), 1u);

    // The initiator walks away: its farewell frame reaches the responder
    const auto farewell = pair.a->abort_frame();
    ASSERT_EQ(farewell.size(), 1u);
    EXPECT_EQ(farewell[0][0], kFrameAbort);
    const auto replies = pair.b->feed(farewell[0]);
    EXPECT_EQ(pair.b->poll().error, PairingError::kAbortedByPeer);
    EXPECT_TRUE(replies.empty());

    // abort_frame is idempotent
    EXPECT_TRUE(pair.a->abort_frame().empty());
}

TEST(PairingExchangeTest, EmptyCodeIsRejectedAtFactory)
{
    PairingExchange::Config config;
    config.code = "  --  ";
    config.identity = identity_from_seed(0x11);
    PairingError e = PairingError::kOk;
    EXPECT_EQ(PairingExchange::initiator(config, &e), nullptr);
    EXPECT_EQ(e, PairingError::kBadCodeFormat);
    e = PairingError::kOk;
    EXPECT_EQ(PairingExchange::responder(config, &e), nullptr);
    EXPECT_EQ(e, PairingError::kBadCodeFormat);
}

} // namespace
