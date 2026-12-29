/**
 * @file signed_grant.hpp
 * @brief SDK-014 signed authorization grant verification
 *
 * Verifies Ed25519-signed authorization claims against a registry of trusted
 * issuers, enforcing exact audience, validity window, issuer key rotation and
 * nonce replay protection. All checks fail closed when the crypto backend is
 * unavailable. No network or service integration is performed here.
 */
#pragma once

#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

/// Maximum accepted validity duration of a single grant (seconds).
inline constexpr std::uint64_t kMaxSignedGrantLifetimeSeconds = 30ULL * 24ULL * 3600ULL;

struct SignedGrantClaim {
    std::string issuer;
    std::string subject;
    std::string audience;
    std::string scope;
    std::string organization_id;
    std::string nonce;
    std::uint64_t issued_at_epoch = 0;
    std::uint64_t expires_at_epoch = 0;
};

struct SignedGrantDocument {
    std::string payload;
    std::string signature_hex;
};

struct GrantIssuerKey {
    std::string issuer;
    std::string public_key_hex;  // 32 raw Ed25519 public key bytes, lowercase hex
    std::uint64_t valid_from_epoch = 0;
    std::uint64_t valid_until_epoch = std::numeric_limits<std::uint64_t>::max();
};

/// Canonical, injection-proof payload serialization shared by signer and verifier.
std::string encode_signed_grant_payload(const SignedGrantClaim& claim);
bool decode_signed_grant_payload(const std::string& payload,
                                 SignedGrantClaim& out);

/// Sign a canonical grant payload with a 32-byte raw Ed25519 seed (hex).
/// Returns lowercase hex signature (128 chars) or empty when unavailable.
std::string sign_signed_grant_payload(const std::string& payload,
                                      const std::string& private_seed_hex);

/// Verify an Ed25519 signature over a payload with a raw public key (hex).
bool verify_signed_grant_signature(const std::string& payload,
                                   const std::string& public_key_hex,
                                   const std::string& signature_hex);

class SignedGrantVerifier {
public:
    bool add_issuer(const GrantIssuerKey& key, std::string& error);
    [[nodiscard]] std::size_t issuer_count() const noexcept {
        return issuers_.size();
    }
    [[nodiscard]] std::size_t replay_rejections() const noexcept {
        return replay_rejections_;
    }

    /// Verify signature, trusted issuer, exact audience, validity window and
    /// nonce uniqueness. On success fills `out` and records the nonce.
    bool verify(const SignedGrantDocument& document,
                const std::string& expected_audience,
                std::uint64_t now_epoch,
                SignedGrantClaim& out,
                std::string& error);

    /// Drop nonces whose grants have expired so long-running hosts do not grow
    /// the replay set without bound.
    std::size_t prune_replay_nonces(std::uint64_t now_epoch);

private:
    std::map<std::string, std::vector<GrantIssuerKey>> issuers_;
    std::map<std::pair<std::string, std::string>, std::uint64_t> seen_nonces_;
    std::size_t replay_rejections_ = 0;
};

} // namespace falcon
