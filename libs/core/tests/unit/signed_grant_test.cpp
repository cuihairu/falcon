/**
 * @file signed_grant_test.cpp
 * @brief SDK-014 signed authorization grant verification tests
 *
 * Uses RFC 8032 Ed25519 test vector #1 seed/public key so signatures are real.
 */

#include <falcon/signed_grant.hpp>

#include <gtest/gtest.h>

#include <limits>
#include <string>
#include <vector>

namespace falcon {
namespace {

// RFC 8032 section 7.1, TEST 1 raw 32-byte private seed and public key.
constexpr const char* kSeedHex =
    "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";
constexpr const char* kPubHex =
    "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
// Deterministic second key pair by flipping one bit of the seed/pubkey shape;
// the exact public key is derived at runtime from the seed via a real signature
// check against itself. Use a distinct issuer name instead of a second key.

SignedGrantClaim make_claim(const std::string& nonce = "nonce-1") {
    SignedGrantClaim claim;
    claim.issuer = "control-plane";
    claim.subject = "app-1";
    claim.audience = "sdk-runtime";
    claim.scope = "download";
    claim.organization_id = "org-a";
    claim.nonce = nonce;
    claim.issued_at_epoch = 1000;
    claim.expires_at_epoch = 2000;
    return claim;
}

SignedGrantDocument sign_claim(const SignedGrantClaim& claim,
                               const std::string& seed_hex = kSeedHex) {
    SignedGrantDocument doc;
    doc.payload = encode_signed_grant_payload(claim);
    doc.signature_hex = sign_signed_grant_payload(doc.payload, seed_hex);
    return doc;
}

SignedGrantVerifier make_verifier(std::string& error) {
    SignedGrantVerifier verifier;
    GrantIssuerKey key;
    key.issuer = "control-plane";
    key.public_key_hex = kPubHex;
    EXPECT_TRUE(verifier.add_issuer(key, error)) << error;
    return verifier;
}

TEST(SignedGrantTest, RealEd25519SignatureRoundTrip) {
    std::string error;
    auto verifier = make_verifier(error);
    const auto doc = sign_claim(make_claim());
    ASSERT_FALSE(doc.signature_hex.empty());
    SignedGrantClaim out;
    ASSERT_TRUE(verifier.verify(doc, "sdk-runtime", 1500, out, error)) << error;
    EXPECT_EQ(out.issuer, "control-plane");
    EXPECT_EQ(out.subject, "app-1");
    EXPECT_EQ(out.audience, "sdk-runtime");
    EXPECT_EQ(out.scope, "download");
    EXPECT_EQ(out.organization_id, "org-a");
    EXPECT_EQ(out.nonce, "nonce-1");
    EXPECT_EQ(out.issued_at_epoch, 1000u);
    EXPECT_EQ(out.expires_at_epoch, 2000u);
}

TEST(SignedGrantTest, WrongAudienceIsRejected) {
    std::string error;
    auto verifier = make_verifier(error);
    const auto doc = sign_claim(make_claim());
    SignedGrantClaim out;
    EXPECT_FALSE(verifier.verify(doc, "other-service", 1500, out, error));
    EXPECT_EQ(error, "wrong_audience");
    EXPECT_TRUE(verifier.verify(doc, "sdk-runtime", 1500, out, error)) << error;
}

TEST(SignedGrantTest, ExpiredAndNotYetValidGrantsAreRejected) {
    std::string error;
    auto verifier = make_verifier(error);
    const auto doc = sign_claim(make_claim());
    SignedGrantClaim out;
    EXPECT_FALSE(verifier.verify(doc, "sdk-runtime", 999, out, error));
    EXPECT_EQ(error, "grant_not_yet_valid");
    EXPECT_FALSE(verifier.verify(doc, "sdk-runtime", 2000, out, error));
    EXPECT_EQ(error, "grant_expired");
    EXPECT_FALSE(verifier.verify(doc, "sdk-runtime", 3000, out, error));
    EXPECT_EQ(error, "grant_expired");
    EXPECT_TRUE(verifier.verify(doc, "sdk-runtime", 1000, out, error)) << error;
}

TEST(SignedGrantTest, TamperedPayloadSignatureAndUnknownIssuerAreRejected) {
    std::string error;
    auto verifier = make_verifier(error);
    const auto doc = sign_claim(make_claim("tamper-1"));

    SignedGrantClaim forged = make_claim("tamper-2");
    forged.scope = "upload";
    SignedGrantDocument tampered;
    tampered.payload = encode_signed_grant_payload(forged);
    tampered.signature_hex = doc.signature_hex;
    SignedGrantClaim out;
    EXPECT_FALSE(verifier.verify(tampered, "sdk-runtime", 1500, out, error));
    EXPECT_EQ(error, "signature_verification_failed");

    SignedGrantDocument bad_sig = doc;
    bad_sig.signature_hex.back() = (bad_sig.signature_hex.back() == 'a') ? 'b' : 'a';
    EXPECT_FALSE(verifier.verify(bad_sig, "sdk-runtime", 1500, out, error));
    EXPECT_EQ(error, "signature_verification_failed");

    SignedGrantClaim foreign = make_claim("tamper-3");
    foreign.issuer = "untrusted-plane";
    const auto foreign_doc = sign_claim(foreign);
    EXPECT_FALSE(verifier.verify(foreign_doc, "sdk-runtime", 1500, out, error));
    EXPECT_EQ(error, "unknown_issuer");
}

TEST(SignedGrantTest, MalformedPayloadAndInvalidKeysFailClosed) {
    std::string error;
    SignedGrantVerifier verifier;
    GrantIssuerKey key;
    key.issuer = "control-plane";
    key.public_key_hex = "abcd";
    EXPECT_FALSE(verifier.add_issuer(key, error));
    EXPECT_EQ(error, "invalid_public_key");
    key.public_key_hex = kPubHex;
    key.valid_from_epoch = 2000;
    key.valid_until_epoch = 1000;
    EXPECT_FALSE(verifier.add_issuer(key, error));
    EXPECT_EQ(error, "invalid_key_window");
    key.valid_from_epoch = 0;
    key.valid_until_epoch = std::numeric_limits<std::uint64_t>::max();
    ASSERT_TRUE(verifier.add_issuer(key, error)) << error;
    EXPECT_FALSE(verifier.add_issuer(key, error));
    EXPECT_EQ(error, "duplicate_issuer_key");

    const auto doc = sign_claim(make_claim());
    SignedGrantClaim out;
    const std::vector<std::string> bad_payloads = {
        "", "V1|garbage", doc.payload.substr(0, doc.payload.size() - 1),
        doc.payload + "|extra"};
    for (const auto& bad : bad_payloads) {
        SignedGrantDocument malformed{bad, doc.signature_hex};
        EXPECT_FALSE(verifier.verify(malformed, "sdk-runtime", 1500, out, error));
        EXPECT_EQ(error, "malformed_grant");
    }
    EXPECT_FALSE(verify_signed_grant_signature(
        doc.payload, std::string("zz") + std::string(kPubHex).substr(2),
        doc.signature_hex));
    EXPECT_FALSE(verify_signed_grant_signature(doc.payload, kPubHex, "deadbeef"));
}

TEST(SignedGrantTest, ReplayAndExpiredNoncePruning) {
    std::string error;
    auto verifier = make_verifier(error);
    const auto doc = sign_claim(make_claim("replay-1"));
    SignedGrantClaim out;
    ASSERT_TRUE(verifier.verify(doc, "sdk-runtime", 1500, out, error)) << error;
    EXPECT_FALSE(verifier.verify(doc, "sdk-runtime", 1600, out, error));
    EXPECT_EQ(error, "replayed_grant");
    EXPECT_EQ(verifier.replay_rejections(), 1u);

    const auto other = sign_claim(make_claim("replay-2"));
    ASSERT_TRUE(verifier.verify(other, "sdk-runtime", 1600, out, error)) << error;
    EXPECT_EQ(verifier.prune_replay_nonces(1999), 0u);
    EXPECT_EQ(verifier.prune_replay_nonces(2000), 2u);
    auto renewed = make_claim("replay-1");
    renewed.issued_at_epoch = 2000;
    renewed.expires_at_epoch = 3000;
    const auto renewed_doc = sign_claim(renewed);
    ASSERT_TRUE(verifier.verify(renewed_doc, "sdk-runtime", 2001, out, error))
        << error;
    EXPECT_FALSE(verifier.verify(renewed_doc, "sdk-runtime", 2002, out, error));
    EXPECT_EQ(error, "replayed_grant");
    EXPECT_EQ(verifier.replay_rejections(), 2u);
}

TEST(SignedGrantTest, LifetimeBoundAndIssuerRotationAreEnforced) {
    std::string error;
    SignedGrantVerifier verifier;
    GrantIssuerKey old_key;
    old_key.issuer = "control-plane";
    old_key.public_key_hex = kPubHex;
    old_key.valid_from_epoch = 0;
    old_key.valid_until_epoch = 1500;
    ASSERT_TRUE(verifier.add_issuer(old_key, error)) << error;
    GrantIssuerKey new_key = old_key;
    new_key.public_key_hex = "1111111111111111111111111111111111111111111111111111111111111111";
    new_key.valid_from_epoch = 1500;
    new_key.valid_until_epoch = 5000;
    ASSERT_TRUE(verifier.add_issuer(new_key, error)) << error;

    auto too_long = make_claim("long-1");
    too_long.expires_at_epoch = too_long.issued_at_epoch +
                                kMaxSignedGrantLifetimeSeconds + 1;
    const auto long_doc = sign_claim(too_long);
    SignedGrantClaim out;
    EXPECT_FALSE(verifier.verify(long_doc, "sdk-runtime", 1200, out, error));
    EXPECT_EQ(error, "grant_lifetime_too_long");

    const auto normal = sign_claim(make_claim("rot-1"));
    EXPECT_TRUE(verifier.verify(normal, "sdk-runtime", 1200, out, error)) << error;
    EXPECT_FALSE(verifier.verify(normal, "sdk-runtime", 1600, out, error));
    EXPECT_EQ(error, "signature_verification_failed");
}

TEST(SignedGrantTest, MissingExpectedAudienceIsRejected) {
    std::string error;
    auto verifier = make_verifier(error);
    const auto doc = sign_claim(make_claim());
    SignedGrantClaim out;
    EXPECT_FALSE(verifier.verify(doc, "", 1500, out, error));
    EXPECT_EQ(error, "missing_expected_audience");
}

TEST(SignedGrantTest, UppercaseHexPayloadAndInvalidIssuerAndExpiredKey) {
    std::string error;
    EXPECT_TRUE(sign_signed_grant_payload("", kSeedHex).empty());
    EXPECT_TRUE(sign_signed_grant_payload("payload", "").empty());

    SignedGrantVerifier verifier;
    GrantIssuerKey invalid;
    EXPECT_FALSE(verifier.add_issuer(invalid, error));
    EXPECT_EQ(error, "invalid_issuer");

    GrantIssuerKey expired = invalid;
    expired.issuer = "control-plane";
    expired.public_key_hex = kPubHex;
    expired.valid_from_epoch = 0;
    expired.valid_until_epoch = 1500;
    ASSERT_TRUE(verifier.add_issuer(expired, error)) << error;
    const auto doc = sign_claim(make_claim());
    SignedGrantClaim out;
    EXPECT_FALSE(verifier.verify(doc, "sdk-runtime", 1600, out, error));
    EXPECT_EQ(error, "issuer_key_expired");
    EXPECT_EQ(verifier.issuer_count(), 1u);

    // Uppercase hex in the timestamp field and in the public key/signature.
    std::string payload = doc.payload;
    const std::size_t bar = payload.rfind('|', payload.rfind('|') - 1);
    payload.replace(bar + 1, 16, "00000000000003E8");
    const std::string signature = sign_signed_grant_payload(payload, kSeedHex);
    ASSERT_FALSE(signature.empty());
    auto upper = [](std::string text) {
        for (char& c : text) {
            if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
        }
        return text;
    };
    EXPECT_TRUE(verify_signed_grant_signature(payload, upper(kPubHex),
                                              upper(signature)));
    ASSERT_TRUE(decode_signed_grant_payload(payload, out));
    EXPECT_EQ(out.issued_at_epoch, 1000u);

    SignedGrantClaim missing_nonce;
    EXPECT_FALSE(decode_signed_grant_payload(
        "V1|636F6E74726F6C2D706C616E65|6170702D31|73646B2D72756E74696D65|"
        "646F776E6C6F6164|6F72672D41||00000000000003E8|00000000000007D0",
        missing_nonce));
}

TEST(SignedGrantTest, InvalidHexDigitsInPayloadFieldsAreRejected) {
    const auto doc = sign_claim(make_claim());
    SignedGrantClaim out;
    auto bad_epoch = doc.payload;
    const std::size_t bar = bad_epoch.rfind('|', bad_epoch.rfind('|') - 1);
    bad_epoch.replace(bar + 1, 16, "ZZZZZZZZZZZZZZZZ");
    EXPECT_FALSE(decode_signed_grant_payload(bad_epoch, out));

    auto bad_hex_field = doc.payload;
    bad_hex_field.replace(3, 2, "ZZ");
    EXPECT_FALSE(decode_signed_grant_payload(bad_hex_field, out));
}

TEST(SignedGrantTest, ExpiredNonceIsReplacedByLaterClaimWithSameNonce) {
    std::string error;
    auto verifier = make_verifier(error);
    auto first = make_claim("reuse-nonce");
    first.expires_at_epoch = 1200;
    const auto first_doc = sign_claim(first);
    SignedGrantClaim out;
    ASSERT_TRUE(verifier.verify(first_doc, "sdk-runtime", 1000, out, error)) << error;

    auto second = make_claim("reuse-nonce");
    second.issued_at_epoch = 1300;
    second.expires_at_epoch = 2500;
    const auto second_doc = sign_claim(second);
    ASSERT_TRUE(verifier.verify(second_doc, "sdk-runtime", 1301, out, error)) << error;
}

} // namespace
} // namespace falcon
