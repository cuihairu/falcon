/**
 * @file attested_device.cpp
 * @brief 设备强身份规约实现（todo ACC-SRV-006）
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "falcon/accountd/attested_device.hpp"

#include "crypto_util.hpp"
#include "jwt.hpp"

#include <openssl/evp.h>

namespace falcon::accountd {

namespace {

constexpr std::size_t kSigningKeyBytes = 32;
constexpr std::size_t kSignatureBytes = 64;
constexpr std::size_t kFingerprintChars = 32;

} // namespace

std::string device_public_key_b64url(const std::string& public_key)
{
    return base64url_encode(public_key);
}

std::optional<std::string> decode_device_public_key(const std::string& text)
{
    std::string raw;
    try {
        raw = base64url_decode(text);
    } catch (const std::exception&) {
        return std::nullopt;
    }
    if (raw.size() != kSigningKeyBytes) {
        return std::nullopt;
    }
    return raw;
}

std::string device_fingerprint_hex(const std::string& public_key)
{
    return sha256_hex(public_key).substr(0, kFingerprintChars);
}

bool verify_attest_signature(const std::string& public_key,
                             const std::string& signature,
                             const std::string& message)
{
    if (public_key.size() != kSigningKeyBytes ||
        signature.size() != kSignatureBytes) {
        return false;
    }
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
        return false;
    }
    EVP_PKEY* key = EVP_PKEY_new_raw_public_key(
        EVP_PKEY_ED25519, nullptr,
        reinterpret_cast<const unsigned char*>(public_key.data()),
        kSigningKeyBytes);
    const bool ok =
        key != nullptr &&
        EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, key) == 1 &&
        EVP_DigestVerify(ctx, reinterpret_cast<const unsigned char*>(
                                  signature.data()),
                         kSignatureBytes,
                         reinterpret_cast<const unsigned char*>(message.data()),
                         message.size()) == 1;
    EVP_PKEY_free(key);
    EVP_MD_CTX_free(ctx);
    return ok;
}

std::string attest_signing_message(const std::string& nonce)
{
    return sha256_hex(nonce);
}

AttestedDeviceRegistry::AttestedDeviceRegistry(Lookup lookup)
    : lookup_(std::move(lookup))
{
}

bool AttestedDeviceRegistry::is_bound(const std::string& fingerprint) const
{
    return lookup_ && lookup_(fingerprint).has_value();
}

std::optional<AttestedDevice> AttestedDeviceRegistry::lookup(
    const std::string& fingerprint) const
{
    if (!lookup_) {
        return std::nullopt;
    }
    return lookup_(fingerprint);
}

} // namespace falcon::accountd
