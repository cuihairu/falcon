#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace falcon::desktop {

/** Raw X25519 key material. Private bytes are process-local secrets. */
struct GroupKeyDeviceIdentity {
    std::vector<std::uint8_t> private_key;
    std::vector<std::uint8_t> public_key;
};

/** Ed25519 identity paired with the account device binding record. */
struct DeviceSigningIdentity {
    std::vector<std::uint8_t> private_key;
    std::vector<std::uint8_t> public_key;
};

/** Generate an X25519 identity for one account-bound desktop device. */
GroupKeyDeviceIdentity generate_group_key_device_identity();

/** Generate an Ed25519 account-device signing identity. */
DeviceSigningIdentity generate_device_signing_identity();

/** Derive the raw X25519 public key from a persisted 32-byte private key. */
std::vector<std::uint8_t> group_key_device_public_key(
    const std::vector<std::uint8_t>& private_key);

/** Derive an Ed25519 public key from its 32-byte private seed. */
std::vector<std::uint8_t> device_signing_public_key(
    const std::vector<std::uint8_t>& private_key);

/** Encode raw public key bytes using unpadded base64url. */
std::string group_key_base64url(const std::vector<std::uint8_t>& bytes);

/** Generate a 256-bit group content key using OpenSSL's CSPRNG. */
std::vector<std::uint8_t> generate_group_content_key();

/**
 * Wrap a 32-byte group key for a recipient's 32-byte X25519 public key.
 * The recipient key is base64url encoded, matching accountd's REST contract.
 * The returned envelope is unpadded base64url and is bound to group/version/
 * device through HKDF info and AES-GCM associated data.
 */
std::string wrap_group_content_key(
    const std::vector<std::uint8_t>& group_key,
    const std::string& recipient_public_key_base64url,
    const std::string& group_id, std::int64_t key_version,
    const std::string& device_id);

/** Authenticate and unwrap a v1 envelope for this exact group/version/device. */
std::vector<std::uint8_t> unwrap_group_content_key(
    const std::vector<std::uint8_t>& device_private_key,
    const std::string& envelope_base64url, const std::string& group_id,
    std::int64_t key_version, const std::string& device_id);

}  // namespace falcon::desktop
