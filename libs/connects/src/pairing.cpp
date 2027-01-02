#include <falcon/connects/pairing.hpp>

#include "devices/device_directory.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace falcon::connects {
namespace {

using Key = std::array<std::uint8_t, kPairingSessionKeyBytes>;
using Signature = std::array<std::uint8_t, kIdentitySignatureBytes>;
using Nonce = std::array<std::uint8_t, kPairingNonceBytes>;

std::int64_t current_ms(const std::function<std::int64_t()>& now) {
    if (now) return now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    }
}

void append_i64(std::vector<std::uint8_t>& out, std::int64_t value) {
    const auto bits = static_cast<std::uint64_t>(value);
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));
    }
}

template <std::size_t N>
void append_bytes(std::vector<std::uint8_t>& out,
                  const std::array<std::uint8_t, N>& bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}

template <std::size_t N>
bool is_zero(const std::array<std::uint8_t, N>& bytes) {
    return std::all_of(bytes.begin(), bytes.end(),
                       [](std::uint8_t byte) { return byte == 0; });
}

template <std::size_t N>
bool bytes_equal(const std::array<std::uint8_t, N>& lhs,
                 const std::array<std::uint8_t, N>& rhs) {
    return CRYPTO_memcmp(lhs.data(), rhs.data(), N) == 0;
}

std::vector<std::uint8_t> invitation_body(const PairingInvitation& invitation) {
    std::vector<std::uint8_t> out;
    out.reserve(4 + kPairingNonceBytes + kIdentityKeyBytes + 8);
    append_u32(out, invitation.version);
    append_bytes(out, invitation.nonce);
    append_bytes(out, invitation.initiator_public_key);
    append_i64(out, invitation.expires_at_ms);
    return out;
}  // GCOVR_EXCL_LINE

std::vector<std::uint8_t> response_body(const PairingResponse& response) {
    std::vector<std::uint8_t> out;
    out.reserve(4 + kPairingNonceBytes + 2 * kIdentityKeyBytes + 8);
    append_u32(out, response.version);
    append_bytes(out, response.nonce);
    append_bytes(out, response.initiator_public_key);
    append_bytes(out, response.responder_public_key);
    append_i64(out, response.expires_at_ms);
    return out;
}  // GCOVR_EXCL_LINE

std::vector<std::uint8_t> signed_body(const std::vector<std::uint8_t>& body,
                                      const Signature& signature) {
    std::vector<std::uint8_t> out = body;
    append_bytes(out, signature);
    return out;
}  // GCOVR_EXCL_LINE

bool derive_key(const std::string& code, const Nonce& nonce, Key& out) {
    static const char kSaltPrefix[] = "falcon/connects/pairing/v1";
    std::vector<std::uint8_t> salt(kSaltPrefix, kSaltPrefix + sizeof(kSaltPrefix) - 1);
    append_bytes(salt, nonce);
    return PKCS5_PBKDF2_HMAC(code.c_str(), static_cast<int>(code.size()),
                             salt.data(), static_cast<int>(salt.size()),
                             60000, EVP_sha256(), static_cast<int>(out.size()),
                             out.data()) == 1;
}

bool hmac_sha256(const Key& key, const std::vector<std::uint8_t>& data,
                 std::array<std::uint8_t, kPairingProofBytes>& out) {
    unsigned int length = 0;
    if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
              data.data(), data.size(), out.data(), &length)) {
        return false;
    }
    return length == out.size();
}

bool make_session_key(const Key& key, const std::vector<std::uint8_t>& body,
                      const Signature& signature, Key& out) {
    static const char kLabel[] = "falcon/connects/pairing/v1/session-key";
    std::vector<std::uint8_t> transcript(kLabel, kLabel + sizeof(kLabel) - 1);
    transcript.insert(transcript.end(), body.begin(), body.end());
    append_bytes(transcript, signature);
    return hmac_sha256(key, transcript, out);
}

}  // namespace

std::string pairing_status_message(PairingStatus status) {
    switch (status) {
        case PairingStatus::kOk: return "ok";
        case PairingStatus::kBadCodeFormat: return "invalid pairing code";
        case PairingStatus::kExpired: return "pairing invitation expired";
        case PairingStatus::kAlreadyUsed: return "pairing nonce already used";
        case PairingStatus::kConfirmationFailed:
            return "pairing confirmation failed";
        case PairingStatus::kIdentityRejected: return "device identity rejected";
        case PairingStatus::kBadVersion: return "unsupported pairing version";
        case PairingStatus::kBadFrame: return "malformed pairing frame";
        case PairingStatus::kWrongState: return "unexpected pairing state";
        case PairingStatus::kCrypto: return "cryptographic operation failed";
    }
    return "unknown pairing status";
}

std::string normalize_pairing_code(const std::string& typed) {
    std::string out;
    out.reserve(typed.size());
    for (unsigned char c : typed) {
        if (!std::isalnum(c)) continue;
        out.push_back(static_cast<char>(std::toupper(c)));
    }
    return out;
}  // GCOVR_EXCL_LINE

PairingInitiator::PairingInitiator(DeviceIdentity identity,
                                   std::chrono::milliseconds ttl,
                                   Clock now)
    : identity_(identity), ttl_(ttl), now_(std::move(now)) {}

PairingStatus PairingInitiator::create_invitation(const std::string& code,
                                                  PairingInvitation& out) {
    if (pending_) return PairingStatus::kWrongState;
    const std::string normalized = normalize_pairing_code(code);
    if (normalized.empty()) return PairingStatus::kBadCodeFormat;

    Pending pending;
    if (RAND_bytes(pending.nonce.data(),
                   static_cast<int>(pending.nonce.size())) != 1) {
        return PairingStatus::kCrypto;
    }
    pending.expires_at_ms = current_ms(now_) + ttl_.count();
    if (!derive_key(normalized, pending.nonce, pending.key)) {
        return PairingStatus::kCrypto;
    }

    PairingInvitation invitation;
    invitation.nonce = pending.nonce;
    invitation.initiator_public_key = identity_.public_key;
    invitation.expires_at_ms = pending.expires_at_ms;
    const auto body = invitation_body(invitation);
    if (!identity_sign(identity_, body.data(), body.size(), invitation.signature)) {
        return PairingStatus::kCrypto;
    }
    if (!hmac_sha256(pending.key, signed_body(body, invitation.signature),
                     invitation.proof)) {
        return PairingStatus::kCrypto;
    }

    pending_ = pending;
    out = invitation;
    return PairingStatus::kOk;
}

PairingStatus PairingInitiator::complete(const PairingResponse& response,
                                         PairingResult& out) {
    if (!pending_) return PairingStatus::kAlreadyUsed;
    if (current_ms(now_) > pending_->expires_at_ms) {
        pending_.reset();
        return PairingStatus::kExpired;
    }
    if (response.version != kPairingProtocolVersion) {
        return PairingStatus::kBadVersion;
    }
    if (response.nonce != pending_->nonce) {
        return PairingStatus::kWrongState;
    }
    if (response.expires_at_ms != pending_->expires_at_ms
        || response.initiator_public_key != identity_.public_key) {
        return PairingStatus::kBadFrame;
    }
    if (is_zero(response.responder_public_key)) {
        return PairingStatus::kBadFrame;
    }

    const auto body = response_body(response);
    if (!identity_verify(response.responder_public_key, body.data(), body.size(),
                         response.signature)) {
        return PairingStatus::kIdentityRejected;
    }
    std::array<std::uint8_t, kPairingProofBytes> expected{};
    if (!hmac_sha256(pending_->key, signed_body(body, response.signature),
                     expected)) {
        return PairingStatus::kCrypto;
    }
    if (!bytes_equal(expected, response.proof)) {
        return PairingStatus::kConfirmationFailed;
    }
    if (!make_session_key(pending_->key, body, response.signature,
                          out.session_key)) {
        return PairingStatus::kCrypto;
    }

    out.peer_public_key = response.responder_public_key;
    pending_.reset();
    return PairingStatus::kOk;
}

PairingResponder::PairingResponder(DeviceIdentity identity, Clock now)
    : identity_(identity), now_(std::move(now)) {}

PairingStatus PairingResponder::respond(const PairingInvitation& invitation,
                                        const std::string& code,
                                        PairingResponse& out,
                                        PairingResult& result) {
    if (invitation.version != kPairingProtocolVersion) {
        return PairingStatus::kBadVersion;
    }
    if (is_zero(invitation.nonce) || is_zero(invitation.initiator_public_key)) {
        return PairingStatus::kBadFrame;
    }
    if (invitation.initiator_public_key == identity_.public_key) {
        return PairingStatus::kIdentityRejected;
    }

    auto it = std::find_if(attempts_.begin(), attempts_.end(),
                           [&](const Attempt& attempt) {
                               return bytes_equal(attempt.nonce, invitation.nonce);
                           });
    if (it != attempts_.end() && it->used) {
        return PairingStatus::kAlreadyUsed;
    }
    if (current_ms(now_) > invitation.expires_at_ms) {
        if (it == attempts_.end()) {
            attempts_.push_back(Attempt{invitation.nonce, 0, true});
        } else {
            it->used = true;
        }
        return PairingStatus::kExpired;
    }
    // A nonce reaches kMaxAttempts only together with used = true above, so
    // the failure-limit check is already covered by the used guard.
    if (it == attempts_.end()) {
        attempts_.push_back(Attempt{invitation.nonce, 0, false});
        it = attempts_.end() - 1;
    }

    const auto body = invitation_body(invitation);
    if (!identity_verify(invitation.initiator_public_key, body.data(), body.size(),
                         invitation.signature)) {
        return PairingStatus::kIdentityRejected;
    }

    const std::string normalized = normalize_pairing_code(code);
    if (normalized.empty()) return PairingStatus::kBadCodeFormat;

    Key key{};
    if (!derive_key(normalized, invitation.nonce, key)) {
        return PairingStatus::kCrypto;
    }
    std::array<std::uint8_t, kPairingProofBytes> expected{};
    if (!hmac_sha256(key, signed_body(body, invitation.signature), expected)) {
        return PairingStatus::kCrypto;
    }
    if (!bytes_equal(expected, invitation.proof)) {
        ++it->failures;
        if (it->failures >= kMaxAttempts) it->used = true;
        return PairingStatus::kConfirmationFailed;
    }

    PairingResponse response;
    response.nonce = invitation.nonce;
    response.initiator_public_key = invitation.initiator_public_key;
    response.responder_public_key = identity_.public_key;
    response.expires_at_ms = invitation.expires_at_ms;
    const auto response_bytes = response_body(response);
    if (!identity_sign(identity_, response_bytes.data(), response_bytes.size(),
                       response.signature)) {
        return PairingStatus::kCrypto;
    }
    if (!hmac_sha256(key, signed_body(response_bytes, response.signature),
                     response.proof)) {
        return PairingStatus::kCrypto;
    }
    if (!make_session_key(key, response_bytes, response.signature,
                          result.session_key)) {
        return PairingStatus::kCrypto;
    }

    result.peer_public_key = invitation.initiator_public_key;
    it->used = true;
    out = response;
    return PairingStatus::kOk;
}

struct PairingTrustStore::Impl {
    detail::DeviceDirectory directory;
    std::array<std::uint8_t, kIdentityKeyBytes> local_public_key{};

    explicit Impl(std::array<std::uint8_t, kIdentityKeyBytes> local)
        : local_public_key(local) {
        directory.add(local_public_key, "local");
        directory.trust(local_public_key);
    }
};

PairingTrustStore::PairingTrustStore(
    std::array<std::uint8_t, kIdentityKeyBytes> local_public_key)
    : impl_(std::make_unique<Impl>(local_public_key)) {}

PairingTrustStore::~PairingTrustStore() = default;

PairingTrustStore::PairingTrustStore(PairingTrustStore&&) noexcept = default;

PairingTrustStore& PairingTrustStore::operator=(PairingTrustStore&&) noexcept = default;

bool PairingTrustStore::establish(const PairingResult& result) {
    if (result.peer_public_key == impl_->local_public_key
        || is_zero(result.peer_public_key)) {
        return false;
    }
    if (const auto* existing = impl_->directory.find(result.peer_public_key)) {
        return existing->trusted;
    }
    if (!impl_->directory.add(result.peer_public_key, "paired")) return false;
    return impl_->directory.trust(result.peer_public_key);
}

bool PairingTrustStore::is_trusted(
    const std::array<std::uint8_t, kIdentityKeyBytes>& public_key) const {
    const auto* record = impl_->directory.find(public_key);
    return record != nullptr && record->trusted;
}

std::size_t PairingTrustStore::size() const noexcept {
    return impl_->directory.size();
}

}  // namespace falcon::connects
