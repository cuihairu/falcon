/**
 * @file pairing_types_test.cpp
 * @brief DLC-073 pairing display codes, Crockford decoding and code board tests.
 */

#include <falcon/connects/device_types.hpp>

#include <gtest/gtest.h>

#include <array>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

namespace falcon::net {
namespace {

TEST(PairingTypesTest, ErrorMessagesCoverEveryCode) {
    EXPECT_EQ(pairing_error_message(PairingError::kOk), "ok");
    EXPECT_EQ(pairing_error_message(PairingError::kBadCodeFormat), "pairing code format is invalid");
    EXPECT_EQ(pairing_error_message(PairingError::kNoLiveSession), "no pairing session for this code");
    EXPECT_EQ(pairing_error_message(PairingError::kExpired), "pairing code expired");
    EXPECT_EQ(pairing_error_message(PairingError::kAlreadyUsed), "pairing code already used");
    EXPECT_EQ(pairing_error_message(PairingError::kAttemptsExhausted), "too many failed attempts; code locked");
    EXPECT_EQ(pairing_error_message(PairingError::kAbortedByPeer), "peer aborted the pairing");
    EXPECT_EQ(pairing_error_message(PairingError::kBadFrame), "malformed protocol frame");
    EXPECT_EQ(pairing_error_message(PairingError::kBadVersion), "protocol version mismatch");
    EXPECT_EQ(pairing_error_message(PairingError::kWrongState), "unexpected frame for current pairing state");
    EXPECT_EQ(pairing_error_message(PairingError::kReplay), "pairing session already finished");
    EXPECT_EQ(pairing_error_message(PairingError::kInvalidPoint), "peer share is not a valid curve point");
    EXPECT_EQ(pairing_error_message(PairingError::kIdentitySharedSecret), "shared secret collapsed to identity");
    EXPECT_EQ(pairing_error_message(PairingError::kConfirmationFailed), "key confirmation failed (wrong code?)");
    EXPECT_EQ(pairing_error_message(PairingError::kIdentityRejected), "peer identity signature rejected");
    EXPECT_EQ(pairing_error_message(PairingError::kCrypto), "cryptographic operation failed");
    EXPECT_EQ(pairing_error_message(static_cast<PairingError>(999)), "unknown pairing error");
}

TEST(PairingTypesTest, CodeBoardNormalizationExpiryAndAttempts) {
    std::int64_t now = 1000;
    PairingCodeBoard::Policy policy;
    policy.ttl_seconds = 10;
    policy.max_attempts = 2;
    PairingCodeBoard board(policy, [&] { return now; });

    board.issue("   ");
    std::string normalized;
    EXPECT_EQ(board.admit("!!!", normalized), PairingError::kBadCodeFormat);
    EXPECT_EQ(board.admit("ABCDEFGH", normalized), PairingError::kNoLiveSession);

    board.issue("ab-12 cd");
    EXPECT_EQ(board.admit("AB12CD", normalized), PairingError::kOk);
    EXPECT_EQ(normalized, "AB12CD");
    EXPECT_TRUE(board.is_live("ab12cd"));

    board.register_failure("AB12CD");
    board.register_failure("MISSING");
    EXPECT_EQ(board.admit("AB12CD", normalized), PairingError::kOk);
    board.register_failure("AB12CD");
    EXPECT_EQ(board.admit("AB12CD", normalized), PairingError::kAttemptsExhausted);
    EXPECT_FALSE(board.is_live("AB12CD"));

    board.issue("FRESH1");
    now = 1011;
    EXPECT_EQ(board.admit("FRESH1", normalized), PairingError::kExpired);
    EXPECT_EQ(board.admit("FRESH1", normalized), PairingError::kExpired);
    board.consume("FRESH1");
    board.consume("MISSING");
    EXPECT_EQ(board.admit("FRESH1", normalized), PairingError::kAlreadyUsed);
    now = 1000;
    EXPECT_EQ(board.admit("FRESH1", normalized), PairingError::kAlreadyUsed);

    // Re-issue refreshes the deadline of an existing window.
    now = 1005;
    board.issue("FRESH1");
    now = 1009;
    EXPECT_EQ(board.admit("FRESH1", normalized), PairingError::kOk);

    PairingCodeBoard clamped(PairingCodeBoard::Policy{0, -5}, [&] { return now; });
    clamped.issue("CLAMP");
    EXPECT_EQ(clamped.admit("CLAMP", normalized), PairingError::kAttemptsExhausted);
    now += 2;
    EXPECT_EQ(clamped.admit("CLAMP", normalized), PairingError::kExpired);

    PairingCodeBoard default_board;
    default_board.issue("DEFAULT");
    EXPECT_EQ(default_board.admit("default", normalized), PairingError::kOk);
}

int ref_decode(char c) {
    const std::string alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    const char upper = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (upper == 'O') return 0;
    if (upper == 'I' || upper == 'L') return 1;
    const auto pos = alphabet.find(upper);
    return pos == std::string::npos ? -1 : static_cast<int>(pos);
}

std::string make_code(const std::string& body10) {
    const std::string alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    uint32_t sum = 0;
    for (char c : body10) sum = (sum * 32u + static_cast<uint32_t>(ref_decode(c))) % 991u;
    const uint8_t check = static_cast<uint8_t>(sum % 32u);
    return "FLCN-" + body10.substr(0, 5) + "-" + body10.substr(5, 5) + "-" +
           std::string(1, alphabet[check >> 3]) + alphabet[(check & 0x07) << 2];
}

TEST(PairingTypesTest, DisplayCodeRoundTripAndCrockfordAlphabet) {
    std::array<uint8_t, kDeviceIdBytes> key{};
    for (std::size_t i = 0; i < key.size(); ++i) key[i] = static_cast<uint8_t>(i * 17 + 3);
    const std::string display = device_display_code(key);
    EXPECT_EQ(display.size(), 19u);
    EXPECT_EQ(display.substr(0, 5), "FLCN-");
    EXPECT_EQ(display[10], '-');
    EXPECT_EQ(display[16], '-');

    std::array<uint8_t, 16> prefix{};
    ASSERT_TRUE(parse_display_code(display, prefix));
    for (std::size_t i = 0; i < 6; ++i) EXPECT_EQ(prefix[i], key[i]);
    EXPECT_TRUE(parse_display_code("  flcn " + display.substr(5, 5) + " " +
                                   display.substr(11, 5) + " " + display.substr(17, 2), prefix));

    // Every Crockford symbol and its O/I/L aliases must decode in body and checksum.
    const std::string alphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    for (char symbol : alphabet) {
        const std::string body(10, symbol);
        ASSERT_TRUE(parse_display_code(make_code(body), prefix)) << symbol;
    }
    for (const char* alias : {"O", "I", "L", "o", "i", "l"}) {
        const std::string body(10, *alias);
        ASSERT_TRUE(parse_display_code(make_code(body), prefix)) << alias;
    }

    EXPECT_FALSE(parse_display_code("", prefix));
    EXPECT_FALSE(parse_display_code("FLCN-SHORT", prefix));
    EXPECT_FALSE(parse_display_code(make_code("ABCDEFGHJK") + "Z", prefix));
    const std::string valid = make_code("0123456789");
    EXPECT_FALSE(parse_display_code(valid.substr(0, 19) + "U", prefix));
    EXPECT_FALSE(parse_display_code("FLCN-!!!!!!!!!!-!!", prefix));
}

} // namespace
} // namespace falcon::net
