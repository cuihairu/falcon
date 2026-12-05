//! Device identity: hardware fingerprint collection, HKDF derivation,
//! Ed25519 keypair, display code round-trip.
//!
//! The deterministic-derivation cases assert the properties the design
//! pins (docs/design/device-direct-connection.md §3): same fingerprint →
//! same keypair; any tuple change → different keypair; placeholder
//! serials must not silently become identity input.

#include <falcon/protocols/net/device_id.hpp>

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <optional>
#include <set>
#include <stdexcept>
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

// ---- DDC-001 L1：TPM 2.0 EK 层（注入式 provider；默认探测按环境对账） ----

namespace {

using falcon::net::collect_hardware_fingerprint_with;
using falcon::net::probe_tpm_ek_default;
using falcon::net::TpmEk;
using falcon::net::TpmEkProvider;

/// 确定性伪 EK 公钥（形状对齐 TPMT_PUBLIC ~300 字节级；二进制含 NUL）
std::vector<uint8_t> fake_ek(const std::string& seed)
{
    std::vector<uint8_t> ek(300);
    for (std::size_t i = 0; i < ek.size(); ++i) {
        ek[i] = static_cast<uint8_t>((seed[i % seed.size()] + i * 7) & 0xFF);
    }
    return ek;
}

falcon::net::HardwareFingerprint fingerprint_with_ek(
    const std::vector<uint8_t>& ek)
{
    return collect_hardware_fingerprint_with([&] {
        return std::optional<TpmEk>(TpmEk{ek, "fake EK (test)"});
    });
}

} // namespace

/// EK provider 命中：source=kTpmEk，元组 = 无 EK 元组 + 纯追加 blob
///（采集路径只做字段并入，不改既有字节），可派生身份
TEST(DeviceIdTest, TpmEkProviderAnchorsIdentityAboveDmi)
{
    const auto ek = fake_ek("ek-alpha");
    const HardwareFingerprint dmi_only = collect_hardware_fingerprint_with([] {
        return std::optional<TpmEk>{};
    });
    const HardwareFingerprint fp = fingerprint_with_ek(ek);
    EXPECT_EQ(fp.source, HardwareSource::kTpmEk);

    std::vector<uint8_t> expect = dmi_only.normalized;
    expect[0] = static_cast<uint8_t>(expect[0] | (0x04 << 4));  // EK 存在位
    expect.push_back(0x06);
    expect.push_back(static_cast<uint8_t>((ek.size() >> 8) & 0xFF));
    expect.push_back(static_cast<uint8_t>(ek.size() & 0xFF));
    expect.insert(expect.end(), ek.begin(), ek.end());
    EXPECT_EQ(fp.normalized, expect);

    DeviceIdentity id;
    EXPECT_TRUE(falcon::net::derive_device_identity_from(fp, id));
}

/// 同一 EK 派生同一身份；EK 变化身份即变（锚定面确系 EK 本身）
TEST(DeviceIdTest, TpmEkIdentityIsStableAndDistinct)
{
    DeviceIdentity a1, a2, b;
    ASSERT_TRUE(falcon::net::derive_device_identity_from(
        fingerprint_with_ek(fake_ek("ek-alpha")), a1));
    ASSERT_TRUE(falcon::net::derive_device_identity_from(
        fingerprint_with_ek(fake_ek("ek-alpha")), a2));
    ASSERT_TRUE(falcon::net::derive_device_identity_from(
        fingerprint_with_ek(fake_ek("ek-beta")), b));
    EXPECT_EQ(a1.public_key, a2.public_key);
    EXPECT_NE(a1.public_key, b.public_key);
}

/// EK 缺失 / 空公钥 / provider 抛异常：一律降级（不出现 kTpmEk）
TEST(DeviceIdTest, MissingOrEmptyOrThrowingEkFallsBackToDmi)
{
    EXPECT_NE(collect_hardware_fingerprint_with([] {
                  return std::optional<TpmEk>{};
              }).source,
              HardwareSource::kTpmEk);
    EXPECT_NE(collect_hardware_fingerprint_with([] {
                  return std::optional<TpmEk>(TpmEk{{}, "empty"});
              }).source,
              HardwareSource::kTpmEk);
    EXPECT_NE(collect_hardware_fingerprint_with(
                  []() -> std::optional<TpmEk> { throw std::runtime_error("x"); })
                  .source,
              HardwareSource::kTpmEk);
}

/// 仅 EK 无 DMI 序列号（VM 常见形状）：L1 独立足以派生身份
TEST(DeviceIdTest, EkAloneFingerprintDerivesIdentity)
{
    const auto ek = fake_ek("ek-solo");
    HardwareFingerprint fp;
    // 手工构造仅含 EK 字段的元组（无任何 DMI 字段）
    fp.normalized.push_back(0x01);
    fp.normalized.push_back(0x06);
    fp.normalized.push_back(static_cast<uint8_t>((ek.size() >> 8) & 0xFF));
    fp.normalized.push_back(static_cast<uint8_t>(ek.size() & 0xFF));
    fp.normalized.insert(fp.normalized.end(), ek.begin(), ek.end());
    fp.normalized[0] = static_cast<uint8_t>(0x01 | (0x04 << 4));
    fp.source = HardwareSource::kTpmEk;

    DeviceIdentity id;
    ASSERT_TRUE(falcon::net::derive_device_identity_from(fp, id));
    // 派生密钥可用：签名/验签闭环（L1 独立足以承载身份）
    std::array<uint8_t, 64> sig{};
    const std::vector<uint8_t> msg{'p', 'r', 'o', 'o', 'f'};
    ASSERT_TRUE(falcon::net::ed25519_sign(id.secret_key, msg, sig));
    EXPECT_TRUE(falcon::net::ed25519_verify(id.public_key, msg, sig));
}

/// 默认探测与本机环境对账：无 TPM 节点 ⇒ 恒 nullopt（有 TPM 的真机
/// 走真硬件验证，本用例 skip 不冒充覆盖）
TEST(DeviceIdTest, DefaultProbeAgreesWithHostTpmPresence)
{
    const bool tpm_node =
        std::filesystem::exists("/sys/class/tpm/tpmrm0") ||
        std::filesystem::exists("/sys/class/tpm/tpm0");
    if (tpm_node) {
        GTEST_SKIP() << "TPM node present on host; EK path verified on real hardware";
    }
    EXPECT_FALSE(probe_tpm_ek_default().has_value());
}

} // namespace
