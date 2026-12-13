#include "services/group_key_crypto.hpp"

#include <openssl/evp.h>

#include <gtest/gtest.h>

#include <string>

namespace falcon::desktop {
namespace {

std::string base64url(const std::vector<std::uint8_t>& bytes)
{
    std::string result(((bytes.size() + 2) / 3) * 4, '\0');
    const int count = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(result.data()), bytes.data(),
        static_cast<int>(bytes.size()));
    result.resize(static_cast<std::size_t>(count));
    while (!result.empty() && result.back() == '=') result.pop_back();
    for (char& c : result) {
        if (c == '+') c = '-';
        if (c == '/') c = '_';
    }
    return result;
}

struct Fixture {
    GroupKeyDeviceIdentity identity = generate_group_key_device_identity();
    std::vector<std::uint8_t> group_key = generate_group_content_key();
    const std::string public_key = base64url(identity.public_key);
};

TEST(GroupKeyCrypto, WrapAndUnwrapForBoundDevice)
{
    const Fixture f;
    ASSERT_EQ(f.identity.private_key.size(), 32U);
    ASSERT_EQ(f.identity.public_key.size(), 32U);
    ASSERT_EQ(f.group_key.size(), 32U);

    const std::string envelope = wrap_group_content_key(
        f.group_key, f.public_key, "group-17", 3, "device-41");
    ASSERT_FALSE(envelope.empty());
    EXPECT_EQ(envelope.find('='), std::string::npos);
    const auto opened = unwrap_group_content_key(
        f.identity.private_key, envelope, "group-17", 3, "device-41");
    EXPECT_EQ(opened, f.group_key);
}

TEST(GroupKeyCrypto, AccountDeviceSigningIdentityIsStable)
{
    const DeviceSigningIdentity identity = generate_device_signing_identity();
    ASSERT_EQ(identity.private_key.size(), 32U);
    ASSERT_EQ(identity.public_key.size(), 32U);
    EXPECT_EQ(device_signing_public_key(identity.private_key), identity.public_key);
    EXPECT_EQ(group_key_base64url(identity.public_key).find('='), std::string::npos);
}

TEST(GroupKeyCrypto, EnvelopeIsBoundToGroupVersionAndDevice)
{
    const Fixture f;
    const std::string envelope = wrap_group_content_key(
        f.group_key, f.public_key, "group-17", 3, "device-41");
    ASSERT_FALSE(envelope.empty());

    EXPECT_TRUE(unwrap_group_content_key(f.identity.private_key, envelope,
                                         "group-18", 3, "device-41").empty());
    EXPECT_TRUE(unwrap_group_content_key(f.identity.private_key, envelope,
                                         "group-17", 4, "device-41").empty());
    EXPECT_TRUE(unwrap_group_content_key(f.identity.private_key, envelope,
                                         "group-17", 3, "device-42").empty());
}

TEST(GroupKeyCrypto, RejectsOtherDeviceAndUnauthenticatedEnvelope)
{
    const Fixture owner;
    const Fixture other_device;
    const std::string envelope = wrap_group_content_key(
        owner.group_key, owner.public_key, "group-17", 3, "device-41");
    ASSERT_FALSE(envelope.empty());
    EXPECT_TRUE(unwrap_group_content_key(other_device.identity.private_key,
                                         envelope, "group-17", 3,
                                         "device-41").empty());

    std::string tampered = envelope;
    tampered[tampered.size() / 2] = tampered[tampered.size() / 2] == 'A' ? 'B' : 'A';
    EXPECT_TRUE(unwrap_group_content_key(owner.identity.private_key, tampered,
                                         "group-17", 3, "device-41").empty());
    EXPECT_TRUE(unwrap_group_content_key(owner.identity.private_key, "not-base64!",
                                         "group-17", 3, "device-41").empty());
}

TEST(GroupKeyCrypto, RejectsInvalidInputs)
{
    const Fixture f;
    EXPECT_TRUE(wrap_group_content_key({}, f.public_key, "group-17", 3,
                                       "device-41").empty());
    EXPECT_TRUE(wrap_group_content_key(f.group_key, "invalid", "group-17", 3,
                                       "device-41").empty());
    EXPECT_TRUE(wrap_group_content_key(f.group_key, f.public_key, "group-17", 0,
                                       "device-41").empty());
    EXPECT_TRUE(unwrap_group_content_key({}, "x", "group-17", 3,
                                         "device-41").empty());
    EXPECT_TRUE(group_key_device_public_key({}).empty());
}

}  // namespace
}  // namespace falcon::desktop
