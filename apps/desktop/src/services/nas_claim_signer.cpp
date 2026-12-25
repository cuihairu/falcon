/**
 * @file nas_claim_signer.cpp
 * @brief Signed device claim construction (todo NAS-014).
 */

#include "nas_claim_signer.hpp"

#include <nlohmann/json.hpp>

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <array>
#include <cstring>

namespace falcon::desktop {
namespace {

constexpr std::size_t kSeedBytes = 32;
constexpr std::size_t kSignatureBytes = 64;
constexpr std::size_t kFingerprintChars = 32;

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

std::string base64url_encode(const std::uint8_t* data, std::size_t len) {
    const std::size_t out_len = 4 * ((len + 2) / 3);
    std::string out(out_len, '\0');
    const int written =
        EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()), data,
                        static_cast<int>(len));
    if (written <= 0) return {};
    out.resize(static_cast<std::size_t>(written));
    // base64 -> base64url, no padding (accountd wire contract)
    for (char& c : out) {
        if (c == '+') c = '-';
        if (c == '/') c = '_';
    }
    while (!out.empty() && out.back() == '=') out.pop_back();
    return out;
}

std::string sha256_hex(const std::string& data) {
    std::array<std::uint8_t, SHA256_DIGEST_LENGTH> digest{};
    SHA256(reinterpret_cast<const unsigned char*>(data.data()), data.size(),
           digest.data());
    return to_hex(digest.data(), digest.size());
}

std::vector<std::uint8_t> ed25519_public_key(const std::uint8_t* seed) {
    std::vector<std::uint8_t> pub(kSeedBytes);
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key_ex(
        nullptr, "ED25519", nullptr, seed, kSeedBytes);
    if (!key) return {};
    std::size_t len = pub.size();
    const int ok = EVP_PKEY_get_raw_public_key(key, pub.data(), &len);
    EVP_PKEY_free(key);
    return (ok == 1 && len == kSeedBytes) ? pub : std::vector<std::uint8_t>{};
}

std::string ed25519_sign(const std::uint8_t* seed, const std::string& message) {
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key_ex(
        nullptr, "ED25519", nullptr, seed, kSeedBytes);
    if (!key) return {};
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    std::array<std::uint8_t, kSignatureBytes> sig{};
    bool ok = false;
    if (ctx) {
        std::size_t sig_len = sig.size();
        ok = EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, key) == 1 &&
             EVP_DigestSign(ctx, sig.data(), &sig_len,
                            reinterpret_cast<const std::uint8_t*>(message.data()),
                            message.size()) == 1 &&
             sig_len == kSignatureBytes;
        EVP_MD_CTX_free(ctx);
    }
    EVP_PKEY_free(key);
    return ok ? base64url_encode(sig.data(), sig.size()) : std::string{};
}

} // namespace

NasClaimSigner::NasClaimSigner(std::vector<std::uint8_t> ed25519_seed)
    : seed_(std::move(ed25519_seed)) {
    if (seed_.size() != kSeedBytes) return;
    public_key_ = ed25519_public_key(seed_.data());
    if (public_key_.size() != kSeedBytes) return;
    public_key_b64url_ = base64url_encode(public_key_.data(), public_key_.size());
    fingerprint_ = sha256_hex(
        std::string(reinterpret_cast<const char*>(public_key_.data()),
                    public_key_.size()))
                       .substr(0, kFingerprintChars);
    ready_ = !public_key_b64url_.empty() && !fingerprint_.empty();
}

NasClaimSigner::~NasClaimSigner() {
    OPENSSL_cleanse(seed_.data(), seed_.size());
}

std::string NasClaimSigner::daemon_device_id() const {
    if (!ready_) return {};
    // account_fingerprint_to_daemon_id(): fingerprint padded to 64 hex zeros.
    return fingerprint_ + std::string(64 - fingerprint_.size(), '0');
}

std::string NasClaimSigner::make_claim() const {
    if (!ready_) return {};

    std::array<std::uint8_t, 16> nonce_raw{};
    if (RAND_bytes(nonce_raw.data(), static_cast<int>(nonce_raw.size())) != 1) {
        return {};
    }
    const std::string nonce = to_hex(nonce_raw.data(), nonce_raw.size());

    const std::string signing_message = sha256_hex(nonce);
    const std::string signature = ed25519_sign(seed_.data(), signing_message);
    if (signature.empty()) return {};

    const nlohmann::json payload = {
        {"device_id", daemon_device_id()},
        {"fingerprint", fingerprint_},
        {"nonce", nonce},
        {"public_key", public_key_b64url_},
    };
    const std::string payload_text = payload.dump();
    const std::string payload_b64 = base64url_encode(
        reinterpret_cast<const std::uint8_t*>(payload_text.data()),
        payload_text.size());
    if (payload_b64.empty()) return {};
    return "claim." + payload_b64 + "." + signature;
}

} // namespace falcon::desktop
