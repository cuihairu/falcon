#include "group_key_crypto.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/rand.h>

#include <array>
#include <algorithm>
#include <limits>
#include <string_view>

namespace falcon::desktop {
namespace {

constexpr std::string_view kEnvelopeMagic{"FGKW", 4};
constexpr std::string_view kKdfDomain{"falcon/group-key-wrap/v1"};
constexpr std::size_t kKeyBytes = 32;
constexpr std::size_t kSaltBytes = 32;
constexpr std::size_t kNonceBytes = 12;
constexpr std::size_t kTagBytes = 16;
constexpr std::size_t kEnvelopeBytes = 4 + 32 + kSaltBytes + kNonceBytes +
                                      kKeyBytes + kTagBytes;

using Bytes = std::vector<std::uint8_t>;

Bytes raw_key(EVP_PKEY* key, bool private_key)
{
    std::size_t size = 0;
    const int query = private_key
                          ? EVP_PKEY_get_raw_private_key(key, nullptr, &size)
                          : EVP_PKEY_get_raw_public_key(key, nullptr, &size);
    if (query != 1 || size != kKeyBytes) return {};

    Bytes result(size);
    const int read = private_key
                         ? EVP_PKEY_get_raw_private_key(key, result.data(), &size)
                         : EVP_PKEY_get_raw_public_key(key, result.data(), &size);
    if (read != 1 || size != kKeyBytes) {
        if (!result.empty()) OPENSSL_cleanse(result.data(), result.size());
        return {};
    }
    return result;
}

Bytes random_bytes(std::size_t size)
{
    if (size > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return {};
    Bytes result(size);
    if (RAND_bytes(result.data(), static_cast<int>(size)) != 1) {
        OPENSSL_cleanse(result.data(), result.size());
        return {};
    }
    return result;
}

std::string context_for(const std::string& group_id, std::int64_t key_version,
                        const std::string& device_id)
{
    if (group_id.empty() || device_id.empty() || key_version <= 0) return {};
    std::string context(kKdfDomain);
    context.push_back('\0');
    context += group_id;
    context.push_back('\0');
    context += std::to_string(key_version);
    context.push_back('\0');
    context += device_id;
    return context;
}

Bytes x25519(const Bytes& private_key, const Bytes& peer_public_key)
{
    if (private_key.size() != kKeyBytes || peer_public_key.size() != kKeyBytes) return {};
    EVP_PKEY* local = EVP_PKEY_new_raw_private_key(
        EVP_PKEY_X25519, nullptr, private_key.data(), private_key.size());
    EVP_PKEY* peer = EVP_PKEY_new_raw_public_key(
        EVP_PKEY_X25519, nullptr, peer_public_key.data(), peer_public_key.size());
    if (!local || !peer) {
        EVP_PKEY_free(local);
        EVP_PKEY_free(peer);
        return {};
    }
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new(local, nullptr);
    Bytes shared;
    std::size_t size = 0;
    bool ok = ctx && EVP_PKEY_derive_init(ctx) == 1 &&
              EVP_PKEY_derive_set_peer(ctx, peer) == 1 &&
              EVP_PKEY_derive(ctx, nullptr, &size) == 1 && size == kKeyBytes;
    if (ok) {
        shared.resize(size);
        ok = EVP_PKEY_derive(ctx, shared.data(), &size) == 1 && size == kKeyBytes;
    }
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(peer);
    EVP_PKEY_free(local);
    if (!ok) {
        if (!shared.empty()) OPENSSL_cleanse(shared.data(), shared.size());
        return {};
    }
    return shared;
}

Bytes derive_wrapping_key(const Bytes& shared, const Bytes& salt,
                          const std::string& context)
{
    if (shared.size() != kKeyBytes || salt.size() != kSaltBytes || context.empty() ||
        context.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return {};
    }
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, nullptr);
    Bytes key(kKeyBytes);
    std::size_t size = key.size();
    bool ok = ctx && EVP_PKEY_derive_init(ctx) == 1 &&
              EVP_PKEY_CTX_set_hkdf_md(ctx, EVP_sha256()) == 1 &&
              EVP_PKEY_CTX_set1_hkdf_salt(ctx, salt.data(),
                                          static_cast<int>(salt.size())) == 1 &&
              EVP_PKEY_CTX_set1_hkdf_key(ctx, shared.data(),
                                         static_cast<int>(shared.size())) == 1 &&
              EVP_PKEY_CTX_add1_hkdf_info(
                  ctx, reinterpret_cast<const unsigned char*>(context.data()),
                  static_cast<int>(context.size())) == 1 &&
              EVP_PKEY_derive(ctx, key.data(), &size) == 1 && size == kKeyBytes;
    EVP_PKEY_CTX_free(ctx);
    if (!ok) {
        OPENSSL_cleanse(key.data(), key.size());
        return {};
    }
    return key;
}

Bytes base64url_decode(const std::string& input)
{
    if (input.empty() || input.find_first_not_of(
                             "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_") !=
                             std::string::npos) {
        return {};
    }
    std::string encoded = input;
    for (char& c : encoded) {
        if (c == '-') c = '+';
        if (c == '_') c = '/';
    }
    if (encoded.size() % 4 == 1) return {};
    while (encoded.size() % 4 != 0) encoded.push_back('=');
    if (encoded.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return {};
    Bytes result((encoded.size() / 4) * 3);
    const int written = EVP_DecodeBlock(result.data(),
        reinterpret_cast<const unsigned char*>(encoded.data()),
        static_cast<int>(encoded.size()));
    if (written < 0) return {};
    std::size_t actual = static_cast<std::size_t>(written);
    while (!encoded.empty() && encoded.back() == '=') {
        --actual;
        encoded.pop_back();
    }
    result.resize(actual);
    return result;
}

std::string base64url_encode(const Bytes& bytes)
{
    if (bytes.empty() || bytes.size() >
                             static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
        return {};
    }
    std::string encoded(((bytes.size() + 2) / 3) * 4, '\0');
    const int written = EVP_EncodeBlock(
        reinterpret_cast<unsigned char*>(encoded.data()), bytes.data(),
        static_cast<int>(bytes.size()));
    if (written <= 0) return {};
    encoded.resize(static_cast<std::size_t>(written));
    while (!encoded.empty() && encoded.back() == '=') encoded.pop_back();
    for (char& c : encoded) {
        if (c == '+') c = '-';
        if (c == '/') c = '_';
    }
    return encoded;
}

Bytes aes_gcm_seal(const Bytes& key, const Bytes& nonce, const Bytes& plaintext,
                   const std::string& aad)
{
    if (key.size() != kKeyBytes || nonce.size() != kNonceBytes ||
        plaintext.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)()) ||
        aad.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return {};
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return {};
    Bytes out(plaintext.size() + kTagBytes);
    int n = 0;
    int total = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN,
                                  static_cast<int>(nonce.size()), nullptr) == 1 &&
              EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data()) == 1;
    if (ok && !aad.empty()) {
        ok = EVP_EncryptUpdate(ctx, nullptr, &n,
              reinterpret_cast<const unsigned char*>(aad.data()),
              static_cast<int>(aad.size())) == 1;
    }
    if (ok) {
        ok = EVP_EncryptUpdate(ctx, out.data(), &n, plaintext.data(),
                               static_cast<int>(plaintext.size())) == 1;
        total = n;
    }
    if (ok) {
        ok = EVP_EncryptFinal_ex(ctx, out.data() + total, &n) == 1;
        total += n;
    }
    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG,
                                 static_cast<int>(kTagBytes), out.data() + total) == 1;
        total += static_cast<int>(kTagBytes);
    }
    EVP_CIPHER_CTX_free(ctx);
    if (!ok || static_cast<std::size_t>(total) != out.size()) return {};
    return out;
}

Bytes aes_gcm_open(const Bytes& key, const Bytes& nonce, const Bytes& ciphertext_tag,
                   const std::string& aad)
{
    if (key.size() != kKeyBytes || nonce.size() != kNonceBytes ||
        ciphertext_tag.size() != kKeyBytes + kTagBytes ||
        aad.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) return {};
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx) return {};
    Bytes out(kKeyBytes);
    int n = 0;
    int total = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
              EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN,
                                  static_cast<int>(nonce.size()), nullptr) == 1 &&
              EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data()) == 1;
    if (ok && !aad.empty()) {
        ok = EVP_DecryptUpdate(ctx, nullptr, &n,
              reinterpret_cast<const unsigned char*>(aad.data()),
              static_cast<int>(aad.size())) == 1;
    }
    if (ok) {
        ok = EVP_DecryptUpdate(ctx, out.data(), &n, ciphertext_tag.data(),
                               static_cast<int>(kKeyBytes)) == 1;
        total = n;
    }
    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG,
              static_cast<int>(kTagBytes),
              const_cast<std::uint8_t*>(ciphertext_tag.data() + kKeyBytes)) == 1;
    }
    if (ok) {
        ok = EVP_DecryptFinal_ex(ctx, out.data() + total, &n) == 1;
        total += n;
    }
    EVP_CIPHER_CTX_free(ctx);
    if (!ok || static_cast<std::size_t>(total) != out.size()) {
        OPENSSL_cleanse(out.data(), out.size());
        return {};
    }
    return out;
}

}  // namespace

GroupKeyDeviceIdentity generate_group_key_device_identity()
{
    GroupKeyDeviceIdentity result;
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_X25519, nullptr);
    EVP_PKEY* key = nullptr;
    if (!ctx || EVP_PKEY_keygen_init(ctx) != 1 || EVP_PKEY_keygen(ctx, &key) != 1) {
        EVP_PKEY_CTX_free(ctx);
        return result;
    }
    result.private_key = raw_key(key, true);
    result.public_key = raw_key(key, false);
    EVP_PKEY_free(key);
    EVP_PKEY_CTX_free(ctx);
    if (result.private_key.size() != kKeyBytes || result.public_key.size() != kKeyBytes) {
        if (!result.private_key.empty()) OPENSSL_cleanse(result.private_key.data(), result.private_key.size());
        result.private_key.clear();
        result.public_key.clear();
    }
    return result;
}

DeviceSigningIdentity generate_device_signing_identity()
{
    DeviceSigningIdentity result;
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    EVP_PKEY* key = nullptr;
    if (!ctx || EVP_PKEY_keygen_init(ctx) != 1 || EVP_PKEY_keygen(ctx, &key) != 1) {
        EVP_PKEY_CTX_free(ctx);
        return result;
    }
    result.private_key = raw_key(key, true);
    result.public_key = raw_key(key, false);
    EVP_PKEY_free(key);
    EVP_PKEY_CTX_free(ctx);
    if (result.private_key.size() != kKeyBytes || result.public_key.size() != kKeyBytes) {
        if (!result.private_key.empty()) OPENSSL_cleanse(result.private_key.data(), result.private_key.size());
        result.private_key.clear();
        result.public_key.clear();
    }
    return result;
}

std::vector<std::uint8_t> group_key_device_public_key(const Bytes& private_key)
{
    if (private_key.size() != kKeyBytes) return {};
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key(
        EVP_PKEY_X25519, nullptr, private_key.data(), private_key.size());
    if (!key) return {};
    Bytes result = raw_key(key, false);
    EVP_PKEY_free(key);
    return result;
}

std::vector<std::uint8_t> device_signing_public_key(const Bytes& private_key)
{
    if (private_key.size() != kKeyBytes) return {};
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key(
        EVP_PKEY_ED25519, nullptr, private_key.data(), private_key.size());
    if (!key) return {};
    Bytes result = raw_key(key, false);
    EVP_PKEY_free(key);
    return result;
}

std::string group_key_base64url(const Bytes& bytes)
{
    return base64url_encode(bytes);
}

std::vector<std::uint8_t> generate_group_content_key()
{
    return random_bytes(kKeyBytes);
}

std::string wrap_group_content_key(const Bytes& group_key,
                                   const std::string& recipient_public_key_base64url,
                                   const std::string& group_id,
                                   std::int64_t key_version,
                                   const std::string& device_id)
{
    const std::string context = context_for(group_id, key_version, device_id);
    const Bytes recipient_public = base64url_decode(recipient_public_key_base64url);
    if (group_key.size() != kKeyBytes || context.empty() ||
        recipient_public.size() != kKeyBytes) return {};

    GroupKeyDeviceIdentity ephemeral = generate_group_key_device_identity();
    Bytes salt = random_bytes(kSaltBytes);
    Bytes nonce = random_bytes(kNonceBytes);
    Bytes shared = x25519(ephemeral.private_key, recipient_public);
    if (!ephemeral.private_key.empty()) OPENSSL_cleanse(ephemeral.private_key.data(), ephemeral.private_key.size());
    Bytes wrapping_key = derive_wrapping_key(shared, salt, context);
    if (!shared.empty()) OPENSSL_cleanse(shared.data(), shared.size());
    Bytes sealed = aes_gcm_seal(wrapping_key, nonce, group_key, context);
    if (!wrapping_key.empty()) OPENSSL_cleanse(wrapping_key.data(), wrapping_key.size());
    if (ephemeral.public_key.size() != kKeyBytes || salt.size() != kSaltBytes ||
        nonce.size() != kNonceBytes || sealed.size() != kKeyBytes + kTagBytes) return {};

    Bytes envelope;
    envelope.reserve(kEnvelopeBytes);
    envelope.insert(envelope.end(), kEnvelopeMagic.begin(), kEnvelopeMagic.end());
    envelope.insert(envelope.end(), ephemeral.public_key.begin(), ephemeral.public_key.end());
    envelope.insert(envelope.end(), salt.begin(), salt.end());
    envelope.insert(envelope.end(), nonce.begin(), nonce.end());
    envelope.insert(envelope.end(), sealed.begin(), sealed.end());
    return base64url_encode(envelope);
}

std::vector<std::uint8_t> unwrap_group_content_key(
    const Bytes& device_private_key, const std::string& envelope_base64url,
    const std::string& group_id, std::int64_t key_version,
    const std::string& device_id)
{
    const std::string context = context_for(group_id, key_version, device_id);
    Bytes envelope = base64url_decode(envelope_base64url);
    if (context.empty() || device_private_key.size() != kKeyBytes ||
        envelope.size() != kEnvelopeBytes ||
        !std::equal(kEnvelopeMagic.begin(), kEnvelopeMagic.end(), envelope.begin())) return {};

    const auto* cursor = envelope.data() + kEnvelopeMagic.size();
    const auto* envelope_end = envelope.data() + envelope.size();
    Bytes ephemeral_public(cursor, cursor + kKeyBytes);
    cursor += kKeyBytes;
    Bytes salt(cursor, cursor + kSaltBytes);
    cursor += kSaltBytes;
    Bytes nonce(cursor, cursor + kNonceBytes);
    cursor += kNonceBytes;
    Bytes sealed(cursor, envelope_end);

    Bytes shared = x25519(device_private_key, ephemeral_public);
    Bytes wrapping_key = derive_wrapping_key(shared, salt, context);
    if (!shared.empty()) OPENSSL_cleanse(shared.data(), shared.size());
    Bytes result = aes_gcm_open(wrapping_key, nonce, sealed, context);
    if (!wrapping_key.empty()) OPENSSL_cleanse(wrapping_key.data(), wrapping_key.size());
    return result;
}

}  // namespace falcon::desktop
