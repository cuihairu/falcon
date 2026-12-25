/**
 * @file nas_claim_signer.hpp
 * @brief Client-side signed device claims for NAS task access (todo NAS-014)
 *
 * Builds the `X-Falcon-Device: claim.<payload>.<sig>` header value the
 * daemon's strong identity gate verifies. Each claim carries a fresh
 * single-use nonce (the remote daemon keeps a replay table), so one claim is
 * consumed by exactly one RPC call. The signing key is the account device
 * Ed25519 identity UI-SOC-005 stores in the OS secret store; this class only
 * ever sees the 32-byte seed, never the account session.
 *
 * Wire semantics mirror apps/accountd's device_claim_wire exactly:
 *   payload    = compact JSON {"device_id","fingerprint","nonce","public_key"}
 *                base64url'ed;
 *   fingerprint = sha256(public key) hex, first 32 chars;
 *   signature  = Ed25519 over sha256_hex(nonce), base64url'ed.
 *
 * @author Falcon Team
 * @date 2026-12-26
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace falcon::desktop {

class NasClaimSigner {
public:
    /// `ed25519_seed` is the 32-byte private seed from the device signing
    /// identity; anything else leaves the signer not ready.
    explicit NasClaimSigner(std::vector<std::uint8_t> ed25519_seed);
    ~NasClaimSigner();

    NasClaimSigner(const NasClaimSigner&) = delete;
    NasClaimSigner& operator=(const NasClaimSigner&) = delete;

    bool ready() const { return ready_; }

    /// Fresh claim for one RPC call; empty string when not ready or when the
    /// CSPRNG is unavailable.
    std::string make_claim() const;

    /// sha256(public key) hex, first 32 chars (empty when not ready).
    std::string fingerprint() const { return fingerprint_; }

    /// Device id the daemon's capability table addresses: fingerprint padded
    /// to 64 hex with zeros (account_fingerprint_to_daemon_id semantics).
    std::string daemon_device_id() const;

    std::string public_key_b64url() const { return public_key_b64url_; }

private:
    std::vector<std::uint8_t> seed_;
    std::vector<std::uint8_t> public_key_;
    std::string public_key_b64url_;
    std::string fingerprint_;
    bool ready_ = false;
};

} // namespace falcon::desktop
