/**
 * @file nas_claim_signer_test.cpp
 * @brief NAS claim signer wire-format regression (todo NAS-014)
 *
 * Pins the security-critical half of NAS-014 client side: the claim the
 * desktop attaches must verify under the exact semantics of the daemon's
 * strong identity gate (apps/accountd/device_attestation_verifier.cpp):
 * fingerprint = sha256(pub)[0:32], signature = Ed25519 over
 * sha256_hex(nonce), nonce single-use (fresh per claim). These checks are
 * reimplemented here locally against OpenSSL, with no daemon involved.
 */

#include "services/nas_claim_signer.hpp"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/sha.h>

#include <array>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace falcon::desktop {
namespace {

using nlohmann::json;

std::vector<std::uint8_t> seed_from(const char* text) {
    const std::string s(text);
    std::vector<std::uint8_t> out(32);
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<std::uint8_t>(s[i % s.size()]);
    }
    return out;
}

std::string to_hex(const std::uint8_t* data, std::size_t len) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 0x0f]);
    }
    return out;
}

int b64url_value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-') return 62;
    if (c == '_') return 63;
    return -1;
}

std::vector<std::uint8_t> b64url_decode(const std::string& text) {
    std::vector<std::uint8_t> out;
    int accumulator = 0;
    int bits = 0;
    for (char c : text) {
        const int value = b64url_value(c);
        if (value < 0) return {};
        accumulator = (accumulator << 6) | value;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<std::uint8_t>(accumulator >> bits));
        }
    }
    return out;
}

std::string sha256_hex(const std::string& data) {
    std::array<std::uint8_t, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const unsigned char*>(data.data()), data.size(),
           digest.data());
    return to_hex(digest.data(), digest.size());
}

bool ed25519_verify(const std::vector<std::uint8_t>& public_key,
                    const std::vector<std::uint8_t>& signature,
                    const std::string& message) {
    if (public_key.size() != 32 || signature.size() != 64) return false;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) return false;
    EVP_PKEY* key = EVP_PKEY_new_raw_public_key(
        EVP_PKEY_ED25519, nullptr, public_key.data(), public_key.size());
    const bool ok =
        key != nullptr &&
        EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, key) == 1 &&
        EVP_DigestVerify(ctx, signature.data(), signature.size(),
                         reinterpret_cast<const unsigned char*>(message.data()),
                         message.size()) == 1;
    EVP_PKEY_free(key);
    EVP_MD_CTX_free(ctx);
    return ok;
}

struct DecodedClaim {
    json payload;
    std::vector<std::uint8_t> signature;
};

DecodedClaim decode_claim(const std::string& claim) {
    DecodedClaim result;
    const std::string prefix = "claim.";
    if (claim.rfind(prefix, 0) != 0) return result;
    const auto second = claim.find('.', prefix.size());
    if (second == std::string::npos) return result;
    const auto payload_raw = b64url_decode(
        claim.substr(prefix.size(), second - prefix.size()));
    result.payload = json::parse(payload_raw.begin(), payload_raw.end());
    result.signature = b64url_decode(claim.substr(second + 1));
    return result;
}

TEST(NasClaimSigner, RejectsMalformedSeed) {
    NasClaimSigner signer(std::vector<std::uint8_t>{1, 2, 3});
    EXPECT_FALSE(signer.ready());
    EXPECT_TRUE(signer.make_claim().empty());
    EXPECT_TRUE(signer.fingerprint().empty());
    EXPECT_TRUE(signer.daemon_device_id().empty());
}

TEST(NasClaimSigner, ClaimMatchesDaemonVerifierSemantics) {
    NasClaimSigner signer(seed_from("nas-claim-signer-test-seed"));
    ASSERT_TRUE(signer.ready());

    const std::string claim = signer.make_claim();
    ASSERT_FALSE(claim.empty());

    const DecodedClaim decoded = decode_claim(claim);
    ASSERT_TRUE(decoded.payload.is_object());
    ASSERT_EQ(decoded.signature.size(), 64u);

    const std::string public_key_b64 = decoded.payload.at("public_key");
    const auto public_key = b64url_decode(public_key_b64);
    ASSERT_EQ(public_key.size(), 32u);

    // fingerprint = sha256(pub) hex first 32 chars, and matches the payload.
    const std::string expected_fingerprint =
        sha256_hex(std::string(reinterpret_cast<const char*>(public_key.data()),
                               public_key.size()))
            .substr(0, 32);
    EXPECT_EQ(decoded.payload.at("fingerprint"), expected_fingerprint);
    EXPECT_EQ(signer.fingerprint(), expected_fingerprint);

    // device_id = fingerprint padded to 64 hex with zeros.
    EXPECT_EQ(decoded.payload.at("device_id"),
              expected_fingerprint + std::string(32, '0'));
    EXPECT_EQ(signer.daemon_device_id(), decoded.payload.at("device_id"));

    // signature = Ed25519 over sha256_hex(nonce).
    const std::string nonce = decoded.payload.at("nonce");
    ASSERT_FALSE(nonce.empty());
    EXPECT_TRUE(ed25519_verify(public_key, decoded.signature,
                               sha256_hex(nonce)));

    // A signature over any other message must not verify (replay/tamper
    // semantics the daemon relies on).
    EXPECT_FALSE(ed25519_verify(public_key, decoded.signature,
                                sha256_hex(nonce + "x")));
}

TEST(NasClaimSigner, EveryClaimCarriesAFreshNonce) {
    NasClaimSigner signer(seed_from("nas-claim-signer-test-seed"));
    const DecodedClaim first = decode_claim(signer.make_claim());
    const DecodedClaim second = decode_claim(signer.make_claim());
    ASSERT_TRUE(first.payload.is_object());
    ASSERT_TRUE(second.payload.is_object());
    EXPECT_NE(first.payload.at("nonce"), second.payload.at("nonce"));
    EXPECT_NE(first.signature, second.signature);
}

} // namespace
} // namespace falcon::desktop
