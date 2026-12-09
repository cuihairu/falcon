/**
 * @file account_attested_device_test.cpp
 * @brief 设备强身份规约单元测试（todo ACC-SRV-006）：指纹与入列算法
 *        一致；attest 签名域 = sha256(nonce) 且只认该域；登记集判定
 *        未绑定/已绑定/查询缺失。
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "account_auth_fixture.hpp"

#include "falcon/accountd/attested_device.hpp"

#include <gtest/gtest.h>

namespace falcon::accountd::test {

using falcon::accountd::AttestedDevice;
using falcon::accountd::AttestedDeviceRegistry;

namespace {

constexpr const char* kNonce = "9f1c3a-nonce-é";  // 非 ASCII 也按字节签
constexpr const char* kOtherNonce = "another-nonce";

} // namespace

TEST(AttestedDevice, FingerprintMatchesServerEnrollment)
{
    TestDeviceKey key;
    const std::string fp = device_fingerprint_hex(key.pub32());
    EXPECT_EQ(fp, sha256_hex(key.pub32()).substr(0, 32));
    EXPECT_EQ(fp.size(), 32u);
    EXPECT_EQ(device_public_key_b64url(key.pub32()), key.pub_b64url());
}

TEST(AttestedDevice, VerifiesSignatureOverNonceHash)
{
    TestDeviceKey key;
    const std::string message = attest_signing_message(kNonce);
    EXPECT_EQ(message, sha256_hex(kNonce));
    const std::string sig = key.sign(message);
    EXPECT_TRUE(verify_attest_signature(key.pub32(), sig, message));
}

TEST(AttestedDevice, RejectsOtherNonceSignatureAndWrongKey)
{
    TestDeviceKey signer;
    TestDeviceKey other;
    const std::string message = attest_signing_message(kNonce);
    const std::string sig = signer.sign(message);

    // 签名只对本次 nonce 有效：换 nonce 即验签失败
    EXPECT_FALSE(verify_attest_signature(
        signer.pub32(), sig, attest_signing_message(kOtherNonce)));
    // 原始 nonce（未哈希）不是签名域
    EXPECT_FALSE(verify_attest_signature(signer.pub32(), sig, kNonce));
    // 换公钥即失败
    EXPECT_FALSE(verify_attest_signature(other.pub32(), sig, message));
    // 形状不符（短公钥/短签名）不崩溃、判 false
    EXPECT_FALSE(verify_attest_signature(signer.pub32().substr(1), sig, message));
    EXPECT_FALSE(verify_attest_signature(signer.pub32(), sig.substr(1), message));
}

TEST(AttestedDevice, RegistryReportsBoundAndOwner)
{
    TestDeviceKey key;
    const std::string fp = device_fingerprint_hex(key.pub32());
    AttestedDeviceRegistry registry(
        [fp, &key](const std::string& fingerprint)
            -> std::optional<AttestedDevice> {
            if (fingerprint != fp) {
                return std::nullopt;
            }
            return AttestedDevice{key.pub32(), key.pub_b64url(), "FALCON-OWNER"};
        });

    EXPECT_TRUE(registry.is_bound(fp));
    const auto device = registry.lookup(fp);
    ASSERT_TRUE(device.has_value());
    EXPECT_EQ(device->user_falcon_id, "FALCON-OWNER");
    EXPECT_EQ(device->public_key_b64url, key.pub_b64url());

    // 未知指纹（未绑定 / 已解绑后查询返回空）一律判未绑定
    EXPECT_FALSE(registry.is_bound("00000000000000000000000000000000"));
    EXPECT_FALSE(registry.lookup("00000000000000000000000000000000")
                     .has_value());
}

TEST(AttestedDevice, RegistryWithoutLookupBindsNothing)
{
    AttestedDeviceRegistry registry(nullptr);
    EXPECT_FALSE(registry.is_bound(device_fingerprint_hex(std::string(32, 'k'))));
    EXPECT_FALSE(registry.lookup("x").has_value());
}

} // namespace falcon::accountd::test
