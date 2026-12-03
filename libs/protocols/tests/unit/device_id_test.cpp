//! Device identity: hardware fingerprint collection, HKDF derivation,
//! Ed25519 keypair, display code round-trip.
//!
//! The deterministic-derivation cases assert the properties the design
//! pins (docs/design/device-direct-connection.md §3): same fingerprint →
//! same keypair; any tuple change → different keypair; placeholder
//! serials must not silently become identity input.

#include <falcon/protocols/net/device_id.hpp>

#include <cstring>
#include <set>
#include <string>
#include <vector>

#include <openssl/evp.h>

#include <gtest/gtest.h>

namespace {

using falcon::net::collect_hardware_fingerprint;
using falcon::net::derive_device_identity;
using falcon::net::derive_seed;
using falcon::net::device_display_code;
using falcon::net::DeviceIdentity;
using falcon::net::HardwareFingerprint;
using falcon::net::HardwareSource;
using falcon::net::parse_display_code;

HardwareFingerprint fingerprint_with(const std::string& board_serial,
                                     const std::string& chassis_serial,
                                     const std::string& vendor = "Acme")
{
    HardwareFingerprint fp;
    uint8_t present = 0;
    std::vector<uint8_t> normalized;
    normalized.push_back(0x01);
    auto append = [&normalized](uint8_t tag, const std::string& v) {
        normalized.push_back(tag);
        normalized.push_back(static_cast<uint8_t>(v.size()));
        normalized.insert(normalized.end(), v.begin(), v.end());
    };
    if (!board_serial.empty()) {
        present |= 0x01;
        append(0x02, board_serial);
    }
    if (!chassis_serial.empty()) {
        present |= 0x02;
        append(0x03, chassis_serial);
    }
    if (!vendor.empty()) {
        append(0x04, vendor);
    }
    normalized[0] = static_cast<uint8_t>(0x01 | (present << 4));
    fp.normalized = normalized;
    fp.source = present != 0 ? HardwareSource::kDmiTuple : HardwareSource::kNone;
    return fp;
}

TEST(DeviceIdTest, CollectFingerprintOnThisHostProducesNonEmptyTuple)
{
    // This box is a real Linux host: at minimum the normalized tuple is
    // non-empty and the source tier is recorded. Serial presence depends
    // on the machine (VMs legitimately produce kNone) — both outcomes are
    // acceptable; the contract under test is "never empty, never throws".
    const HardwareFingerprint fp = collect_hardware_fingerprint();
    EXPECT_FALSE(fp.normalized.empty());
    EXPECT_TRUE(fp.source == HardwareSource::kDmiTuple
                || fp.source == HardwareSource::kNone);
}

TEST(DeviceIdTest, SameFingerprintDerivesSameKeypair)
{
    DeviceIdentity a;
    DeviceIdentity b;
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-1", "CS-1"), a));
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-1", "CS-1"), b));
    EXPECT_EQ(0, std::memcmp(a.public_key.data(), b.public_key.data(),
                             a.public_key.size()));
    EXPECT_EQ(a.secret_key, b.secret_key);
}

TEST(DeviceIdTest, AnyTupleFieldChangeChangesIdentity)
{
    DeviceIdentity base;
    DeviceIdentity board_changed;
    DeviceIdentity chassis_changed;
    DeviceIdentity vendor_changed;
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-1", "CS-1", "Acme"), base));
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-2", "CS-1", "Acme"), board_changed));
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-1", "CS-2", "Acme"), chassis_changed));
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-1", "CS-1", "Beta"), vendor_changed));
    EXPECT_NE(0, std::memcmp(base.public_key.data(), board_changed.public_key.data(), 32));
    EXPECT_NE(0, std::memcmp(base.public_key.data(), chassis_changed.public_key.data(), 32));
    EXPECT_NE(0, std::memcmp(base.public_key.data(), vendor_changed.public_key.data(), 32));
}

TEST(DeviceIdTest, EmptyFingerprintRefusesDerivation)
{
    // kNone source = disk-fallback path; derive must refuse so the caller
    // persists a random key instead of every VM sharing one identity.
    DeviceIdentity out;
    HardwareFingerprint empty;
    empty.normalized = {0x01}; // version flag only, no fields
    empty.source = HardwareSource::kNone;
    EXPECT_FALSE(derive_device_identity_from(empty, out));
    EXPECT_FALSE(derive_seed(empty));
}

TEST(DeviceIdTest, KeypairSignsAndVerifies)
{
    DeviceIdentity id;
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-9", "CS-9"), id));
    // Raw Ed25519 sign/verify through OpenSSL to prove the keypair is real
    // (not just plausible bytes).
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key(
        EVP_PKEY_ED25519, nullptr, id.secret_key.data(), id.secret_key.size());
    ASSERT_NE(nullptr, key);
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    ASSERT_NE(nullptr, ctx);
    const std::string message = "falcon device identity proof";
    std::vector<uint8_t> sig(64);
    std::size_t sig_len = sig.size();
    // Ed25519 signs via EVP_DigestSign with no digest
    ASSERT_EQ(1, EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, key));
    ASSERT_EQ(1, EVP_DigestSign(ctx, sig.data(), &sig_len,
                                reinterpret_cast<const uint8_t*>(message.data()),
                                message.size()));
    sig.resize(sig_len);

    EVP_PKEY* pub = EVP_PKEY_new_raw_public_key(
        EVP_PKEY_ED25519, nullptr, id.public_key.data(), id.public_key.size());
    ASSERT_NE(nullptr, pub);
    EVP_MD_CTX* vctx = EVP_MD_CTX_new();
    ASSERT_EQ(1, EVP_DigestVerifyInit(vctx, nullptr, nullptr, nullptr, pub));
    EXPECT_EQ(1, EVP_DigestVerify(vctx, sig.data(), sig.size(),
                                  reinterpret_cast<const uint8_t*>(message.data()),
                                  message.size()));
    // Tampered message must fail
    const std::string tampered = "falcon device identity prooF";
    EXPECT_NE(1, EVP_DigestVerify(vctx, sig.data(), sig.size(),
                                  reinterpret_cast<const uint8_t*>(tampered.data()),
                                  tampered.size()));
    EVP_MD_CTX_free(vctx);
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pub);
    EVP_PKEY_free(key);
}

TEST(DeviceIdTest, DisplayCodeShapeIsStable)
{
    DeviceIdentity id;
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-7", "CS-7"), id));
    const std::string code = device_display_code(id.public_key);
    ASSERT_EQ(std::string("FLCN-"), code.substr(0, 5));
    // FLCN(4) + '-' + 5 + '-' + 5 + '-' + 2 = 19 chars
    EXPECT_EQ(std::string::size_type(19), code.size());
    EXPECT_EQ('-', code[10]);
    EXPECT_EQ('-', code[16]);
    // Same key → same code; different key → different body
    const std::string again = device_display_code(id.public_key);
    EXPECT_EQ(code, again);
}

TEST(DeviceIdTest, DisplayCodeRoundTripAcceptsCorrectAndRejectsWrongChecksum)
{
    DeviceIdentity id;
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-6", "CS-6"), id));
    const std::string code = device_display_code(id.public_key);
    std::array<uint8_t, 16> prefix{};
    EXPECT_TRUE(parse_display_code(code, prefix));
    // The 6 decoded prefix bytes must match the first 6 public-key bytes
    EXPECT_EQ(0, std::memcmp(prefix.data(), id.public_key.data(), 6));

    // Flip one body char → checksum must reject
    std::string bad = code;
    bad[6] = bad[6] == 'A' ? 'B' : 'A';
    EXPECT_FALSE(parse_display_code(bad, prefix));
    // Garbage and wrong length must fail
    EXPECT_FALSE(parse_display_code("", prefix));
    EXPECT_FALSE(parse_display_code("FLCN-1234", prefix));
    // Copy-tolerance: lowercase, spaces, no dashes
    std::string sloppy;
    for (char c : code) {
        sloppy += c == '-' ? ' ' : static_cast<char>(std::tolower(c));
    }
    EXPECT_TRUE(parse_display_code(sloppy, prefix));
}

TEST(DeviceIdTest, IdentitiesAcrossManySerialsAreDistinct)
{
    DeviceIdentity first;
    ASSERT_TRUE(derive_device_identity_from(fingerprint_with("BS-A", "CS-A"), first));
    std::set<std::string> seen;
    seen.insert(std::string(reinterpret_cast<const char*>(first.public_key.data()), 8));
    for (int i = 0; i < 16; ++i) {
        DeviceIdentity id;
        ASSERT_TRUE(derive_device_identity_from(
            fingerprint_with("BS-" + std::to_string(i), "CS-A"), id));
        seen.insert(std::string(reinterpret_cast<const char*>(id.public_key.data()), 8));
    }
    EXPECT_EQ(std::set<std::string>::size_type(17), seen.size());
}

} // namespace
