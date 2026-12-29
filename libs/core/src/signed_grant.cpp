/**
 * @file signed_grant.cpp
 * @brief SDK-014 Ed25519 signed authorization grant verification
 */

#include <falcon/signed_grant.hpp>

#include <algorithm>
#include <iomanip>
#include <limits>
#include <sstream>
#include <utility>

#ifdef FALCON_USE_OPENSSL
#include <openssl/evp.h>
#endif

namespace falcon {

namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

std::string hex_text(const std::string& raw) {
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out.push_back(kHexDigits[c >> 4]);
        out.push_back(kHexDigits[c & 0x0f]);
    }
    return out;
}

bool unhex_text(const std::string& text, std::string& raw) {
    if (text.size() % 2 != 0) return false;
    auto nibble = [](char c, unsigned& value) {
        if (c >= '0' && c <= '9') { value = static_cast<unsigned>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { value = static_cast<unsigned>(c - 'a' + 10); return true; }
        if (c >= 'A' && c <= 'F') { value = static_cast<unsigned>(c - 'A' + 10); return true; }
        return false;
    };
    raw.clear();
    raw.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        unsigned hi = 0, lo = 0;
        if (!nibble(text[i], hi) || !nibble(text[i + 1], lo)) return false;
        raw.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

std::string hex64(std::uint64_t value) {
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

bool parse_hex64(const std::string& text, std::uint64_t& out) {
    if (text.size() != 16) return false;
    auto nibble = [](char c, unsigned& value) {
        if (c >= '0' && c <= '9') { value = static_cast<unsigned>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { value = static_cast<unsigned>(c - 'a' + 10); return true; }
        if (c >= 'A' && c <= 'F') { value = static_cast<unsigned>(c - 'A' + 10); return true; }
        return false;
    };
    out = 0;
    for (char c : text) {
        unsigned value = 0;
        if (!nibble(c, value)) return false;
        out = (out << 4) | value;
    }
    return true;
}

std::vector<std::string> split_fields(const std::string& text) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
        const auto sep = text.find('|', start);
        if (sep == std::string::npos) {
            fields.push_back(text.substr(start));
            return fields;
        }
        fields.push_back(text.substr(start, sep - start));
        start = sep + 1;
    }
}

bool valid_raw_key_hex(const std::string& text) {
    return text.size() == 64 &&
           text.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

bool valid_signature_hex(const std::string& text) {
    return text.size() == 128 &&
           text.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

} // namespace

std::string encode_signed_grant_payload(const SignedGrantClaim& claim) {
    std::ostringstream out;
    out << "V1|" << hex_text(claim.issuer) << '|'
        << hex_text(claim.subject) << '|'
        << hex_text(claim.audience) << '|'
        << hex_text(claim.scope) << '|'
        << hex_text(claim.organization_id) << '|'
        << hex_text(claim.nonce) << '|'
        << hex64(claim.issued_at_epoch) << '|'
        << hex64(claim.expires_at_epoch);
    return out.str();
}

bool decode_signed_grant_payload(const std::string& payload,
                                 SignedGrantClaim& out) {
    const auto f = split_fields(payload);
    if (f.size() != 9 || f[0] != "V1") return false;
    SignedGrantClaim claim;
    if (!unhex_text(f[1], claim.issuer) ||
        !unhex_text(f[2], claim.subject) ||
        !unhex_text(f[3], claim.audience) ||
        !unhex_text(f[4], claim.scope) ||
        !unhex_text(f[5], claim.organization_id) ||
        !unhex_text(f[6], claim.nonce) ||
        !parse_hex64(f[7], claim.issued_at_epoch) ||
        !parse_hex64(f[8], claim.expires_at_epoch)) {
        return false;
    }
    if (claim.issuer.empty() || claim.subject.empty() || claim.audience.empty() ||
        claim.scope.empty() || claim.organization_id.empty() || claim.nonce.empty()) {
        return false;
    }
    out = std::move(claim);
    return true;
}

std::string sign_signed_grant_payload(const std::string& payload,
                                      const std::string& private_seed_hex) {
#ifdef FALCON_USE_OPENSSL
    if (payload.empty() || !valid_raw_key_hex(private_seed_hex)) return {};
    std::string seed;
    if (!unhex_text(private_seed_hex, seed) || seed.size() != 32) return {};
    EVP_PKEY* pkey = EVP_PKEY_new_raw_private_key(
        EVP_PKEY_ED25519, nullptr,
        reinterpret_cast<const unsigned char*>(seed.data()), seed.size());
    if (pkey == nullptr) return {};
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
        EVP_PKEY_free(pkey);
        return {};
    }
    std::string result;
    std::size_t sig_len = 0;
    if (EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, pkey) == 1 &&
        EVP_DigestSign(ctx, nullptr, &sig_len,
                       reinterpret_cast<const unsigned char*>(payload.data()),
                       payload.size()) == 1) {
        std::vector<unsigned char> sig(sig_len);
        std::size_t out_len = sig_len;
        if (EVP_DigestSign(ctx, sig.data(), &out_len,
                           reinterpret_cast<const unsigned char*>(payload.data()),
                           payload.size()) == 1) {
            result = hex_text(std::string(reinterpret_cast<const char*>(sig.data()),
                                          out_len));
        }
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return result;
#else
    (void)payload;
    (void)private_seed_hex;
    return {};
#endif
}

bool verify_signed_grant_signature(const std::string& payload,
                                   const std::string& public_key_hex,
                                   const std::string& signature_hex) {
#ifdef FALCON_USE_OPENSSL
    if (payload.empty() || !valid_raw_key_hex(public_key_hex) ||
        !valid_signature_hex(signature_hex)) {
        return false;
    }
    std::string pubkey;
    std::string sig;
    if (!unhex_text(public_key_hex, pubkey) || pubkey.size() != 32 ||
        !unhex_text(signature_hex, sig) || sig.size() != 64) {
        return false;
    }
    EVP_PKEY* pkey = EVP_PKEY_new_raw_public_key(
        EVP_PKEY_ED25519, nullptr,
        reinterpret_cast<const unsigned char*>(pubkey.data()), pubkey.size());
    if (pkey == nullptr) return false;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
        EVP_PKEY_free(pkey);
        return false;
    }
    const bool ok = EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, pkey) == 1 &&
                    EVP_DigestVerify(ctx,
                                     reinterpret_cast<const unsigned char*>(sig.data()),
                                     sig.size(),
                                     reinterpret_cast<const unsigned char*>(payload.data()),
                                     payload.size()) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return ok;
#else
    (void)payload;
    (void)public_key_hex;
    (void)signature_hex;
    return false;
#endif
}

bool SignedGrantVerifier::add_issuer(const GrantIssuerKey& key,
                                     std::string& error) {
    if (key.issuer.empty()) {
        error = "invalid_issuer";
        return false;
    }
    if (!valid_raw_key_hex(key.public_key_hex)) {
        error = "invalid_public_key";
        return false;
    }
    if (key.valid_from_epoch > key.valid_until_epoch) {
        error = "invalid_key_window";
        return false;
    }
    auto& keys = issuers_[key.issuer];
    const auto exists = std::any_of(keys.begin(), keys.end(),
        [&](const GrantIssuerKey& existing) {
            return existing.public_key_hex == key.public_key_hex;
        });
    if (exists) {
        error = "duplicate_issuer_key";
        return false;
    }
    keys.push_back(key);
    error.clear();
    return true;
}

std::size_t SignedGrantVerifier::prune_replay_nonces(std::uint64_t now_epoch) {
    std::size_t removed = 0;
    for (auto it = seen_nonces_.begin(); it != seen_nonces_.end();) {
        if (it->second <= now_epoch) {
            it = seen_nonces_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

bool SignedGrantVerifier::verify(const SignedGrantDocument& document,
                                 const std::string& expected_audience,
                                 std::uint64_t now_epoch,
                                 SignedGrantClaim& out,
                                 std::string& error) {
    SignedGrantClaim claim;
    if (!decode_signed_grant_payload(document.payload, claim)) {
        error = "malformed_grant";
        return false;
    }
    if (expected_audience.empty()) {
        error = "missing_expected_audience";
        return false;
    }
    const auto issuer_it = issuers_.find(claim.issuer);
    if (issuer_it == issuers_.end()) {
        error = "unknown_issuer";
        return false;
    }
    bool signature_ok = false;
    bool key_in_window = false;
    for (const auto& key : issuer_it->second) {
        if (now_epoch < key.valid_from_epoch || now_epoch >= key.valid_until_epoch) {
            continue;
        }
        key_in_window = true;
        if (verify_signed_grant_signature(document.payload, key.public_key_hex,
                                          document.signature_hex)) {
            signature_ok = true;
            break;
        }
    }
    if (!key_in_window) {
        error = "issuer_key_expired";
        return false;
    }
    if (!signature_ok) {
        error = "signature_verification_failed";
        return false;
    }
    if (claim.audience != expected_audience) {
        error = "wrong_audience";
        return false;
    }
    if (now_epoch < claim.issued_at_epoch) {
        error = "grant_not_yet_valid";
        return false;
    }
    if (now_epoch >= claim.expires_at_epoch) {
        error = "grant_expired";
        return false;
    }
    if (claim.expires_at_epoch - claim.issued_at_epoch >
        kMaxSignedGrantLifetimeSeconds) {
        error = "grant_lifetime_too_long";
        return false;
    }
    const auto nonce_key = std::make_pair(claim.issuer, claim.nonce);
    const auto seen = seen_nonces_.find(nonce_key);
    if (seen != seen_nonces_.end()) {
        if (seen->second > now_epoch) {
            ++replay_rejections_;
            error = "replayed_grant";
            return false;
        }
        seen_nonces_.erase(seen);
    }
    seen_nonces_.emplace(nonce_key, claim.expires_at_epoch);
    out = std::move(claim);
    error.clear();
    return true;
}

} // namespace falcon
