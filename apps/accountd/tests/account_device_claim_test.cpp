/**
 * @file account_device_claim_test.cpp
 * @brief 设备声明线上编码 + 强身份验签链测试（todo ACC-SRV-006）：
 *        claim 头往返；旧自报值/畸形一律拒；验签链按「指纹自洽 →
 *        已绑定 → 服务端 nonce → 签名 → 一次性」逐项守门。
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "account_auth_fixture.hpp"

#include "falcon/accountd/attested_device.hpp"
#include "falcon/accountd/device_claim_verifier.hpp"
#include "falcon/accountd/device_claim_wire.hpp"

#include <gtest/gtest.h>

#include <map>

namespace falcon::accountd::test {

using falcon::accountd::AttestedDevice;
using falcon::accountd::AttestedDeviceRegistry;
using falcon::accountd::DeviceClaim;
using falcon::accountd::DeviceClaimVerifier;
using falcon::accountd::VerifiedCaller;

namespace {

std::string claim_header(const TestDeviceKey& key, const std::string& nonce,
                         const std::string& fingerprint = {})
{
    DeviceClaim claim;
    claim.device_id = "dev-1";
    claim.public_key_b64url = key.pub_b64url();
    claim.fingerprint =
        fingerprint.empty() ? device_fingerprint_hex(key.pub32()) : fingerprint;
    claim.nonce = nonce;
    claim.signature_b64url =
        base64url_encode(key.sign(attest_signing_message(nonce)));
    return encode_device_claim(claim);
}

/// 验签链机架：服务端 nonce 台账（每次签发一条，取用后作废）+ 已绑定
/// 设备表（指纹 → 公钥/属主）；签发作废语义由测试逐用例控制
struct ClaimRig {
    std::map<std::string, std::string> issued;  // fingerprint → nonce
    std::map<std::string, AttestedDevice> bound;

    ClaimRig()
    {
        std::shared_ptr<AttestedDeviceRegistry> registry =
            std::make_shared<AttestedDeviceRegistry>(
                [this](const std::string& fp) -> std::optional<AttestedDevice> {
                    const auto it = bound.find(fp);
                    if (it == bound.end()) return std::nullopt;
                    return it->second;
                });
        verifier = std::make_unique<DeviceClaimVerifier>(
            registry,
            [this](const std::string& fp) -> std::optional<std::string> {
                const auto it = issued.find(fp);
                return it == issued.end() ? std::nullopt
                                          : std::optional<std::string>(it->second);
            });
    }

    void bind(const TestDeviceKey& key, const std::string& owner = "FALCON-OWNER")
    {
        const std::string fp = device_fingerprint_hex(key.pub32());
        bound[fp] = AttestedDevice{key.pub32(), key.pub_b64url(), owner};
    }

    void issue_for(const TestDeviceKey& key, const std::string& nonce)
    {
        issued[device_fingerprint_hex(key.pub32())] = nonce;
    }

    std::unique_ptr<DeviceClaimVerifier> verifier;
};

} // namespace

TEST(DeviceClaimWire, RoundTripsClaimFields)
{
    TestDeviceKey key;
    const std::string header = claim_header(key, "nonce-round");
    EXPECT_EQ(header.rfind("claim.", 0), 0u);
    const auto claim = decode_device_claim(header);
    ASSERT_TRUE(claim.has_value());
    EXPECT_EQ(claim->device_id, "dev-1");
    EXPECT_EQ(claim->public_key_b64url, key.pub_b64url());
    EXPECT_EQ(claim->fingerprint, device_fingerprint_hex(key.pub32()));
    EXPECT_EQ(claim->nonce, "nonce-round");
    EXPECT_EQ(claim->signature_b64url,
              base64url_encode(key.sign(attest_signing_message("nonce-round"))));
}

TEST(DeviceClaimWire, RejectsLegacyAndMalformedValues)
{
    // 旧自报值（裸设备 id）与一切畸形不是强身份声明
    EXPECT_FALSE(decode_device_claim("").has_value());
    EXPECT_FALSE(decode_device_claim("abc123").has_value());
    EXPECT_FALSE(decode_device_claim("claim.").has_value());
    EXPECT_FALSE(decode_device_claim("claim.onlypayload").has_value());
    EXPECT_FALSE(decode_device_claim("claim.!!!.x").has_value());
    EXPECT_FALSE(decode_device_claim("claim." + base64url_encode("[1,2]") + ".s")
                     .has_value());
    // 非字符串字段退化为空串，由验签链拒
    const auto claim = decode_device_claim(
        "claim." + base64url_encode(R"({"nonce":5})") + ".sig");
    ASSERT_TRUE(claim.has_value());
    EXPECT_TRUE(claim->nonce.empty());
    EXPECT_TRUE(claim->public_key_b64url.empty());
    EXPECT_EQ(claim->signature_b64url, "sig");
}

TEST(DeviceClaimVerifierTest, AcceptsBoundDeviceWithIssuedNonce)
{
    TestDeviceKey key;
    ClaimRig rig;
    rig.bind(key);
    rig.issue_for(key, "nonce-ok");

    const auto caller = rig.verifier->verify_header(claim_header(key, "nonce-ok"));
    ASSERT_TRUE(caller.has_value());
    EXPECT_EQ(caller->fingerprint, device_fingerprint_hex(key.pub32()));
    EXPECT_EQ(caller->device_id, "dev-1");
    EXPECT_EQ(caller->user_falcon_id, "FALCON-OWNER");
}

TEST(DeviceClaimVerifierTest, RefusesLegacySelfReportAndUnboundDevice)
{
    TestDeviceKey key;
    ClaimRig rig;
    rig.issue_for(key, "nonce-x");
    // 已签发 nonce 但设备未绑定（未登记或已解绑）
    EXPECT_FALSE(rig.verifier->verify_header(claim_header(key, "nonce-x"))
                     .has_value());

    rig.bind(key);
    // 旧自报值即便恰是已绑定设备 id 也不算数
    EXPECT_FALSE(rig.verifier->verify_header(key.pub_b64url()).has_value());
    EXPECT_FALSE(rig.verifier->verify_header("").has_value());
}

TEST(DeviceClaimVerifierTest, RefusesFingerprintNotDerivedFromKey)
{
    TestDeviceKey key;
    TestDeviceKey other;
    ClaimRig rig;
    rig.bind(key);
    rig.bind(other);
    rig.issue_for(other, "nonce-fp");
    // 指纹声明指向别的已绑定设备，公钥却是本机未绑定密钥
    EXPECT_FALSE(
        rig.verifier
            ->verify_header(claim_header(key, "nonce-fp",
                                         device_fingerprint_hex(other.pub32())))
            .has_value());
}

TEST(DeviceClaimVerifierTest, RefusesNonceNotIssuedOrMismatched)
{
    TestDeviceKey key;
    ClaimRig rig;
    rig.bind(key);
    // 服务端未签发 nonce：声明里的 nonce 不算凭据
    EXPECT_FALSE(rig.verifier->verify_header(claim_header(key, "forged"))
                     .has_value());

    rig.issue_for(key, "server-nonce");
    EXPECT_FALSE(rig.verifier->verify_header(claim_header(key, "forged"))
                     .has_value());
}

TEST(DeviceClaimVerifierTest, RefusesBadSignatureAndReplay)
{
    TestDeviceKey key;
    TestDeviceKey attacker;
    ClaimRig rig;
    rig.bind(key);
    rig.issue_for(key, "nonce-sig");

    // 声明用具名设备公钥，签名却出自他人私钥
    DeviceClaim forged;
    forged.device_id = "dev-1";
    forged.public_key_b64url = key.pub_b64url();
    forged.fingerprint = device_fingerprint_hex(key.pub32());
    forged.nonce = "nonce-sig";
    forged.signature_b64url =
        base64url_encode(attacker.sign(attest_signing_message("nonce-sig")));
    EXPECT_FALSE(
        rig.verifier->verify_header(encode_device_claim(forged)).has_value());

    // 有效声明只认一次；重放（同一 nonce）拒
    const std::string header = claim_header(key, "nonce-sig");
    EXPECT_TRUE(rig.verifier->verify_header(header).has_value());
    EXPECT_FALSE(rig.verifier->verify_header(header).has_value());

    // 解绑即失权：新 nonce 也不再放行
    rig.bound.clear();
    rig.issue_for(key, "nonce-after-revoke");
    EXPECT_FALSE(rig.verifier->verify_header(claim_header(key, "nonce-after-revoke"))
                     .has_value());
}

} // namespace falcon::accountd::test
