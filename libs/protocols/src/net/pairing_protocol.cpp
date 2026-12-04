/**
 * @file pairing_protocol.cpp
 * @brief SPAKE2 + Ed25519 identity pairing orchestration (DDC-004)
 * @author Falcon Team
 * @date 2026-12-04
 */

#include "falcon/protocols/net/pairing_protocol.hpp"

#include "falcon/protocols/net/spake2.hpp"

#include <openssl/evp.h>
#include <openssl/kdf.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstring>
#include <deque>
#include <utility>

namespace falcon::net {
namespace {

/// Frame cap: the largest legitimate frame is an identity payload (~96 B);
/// anything above this is a hostile or desynced peer.
constexpr std::size_t kMaxFrameBytes = 16 * 1024;

/// Session-key HKDF info label (domain-separated)
const char kSessionKeyInfo[] = "falcon/pairing/v1/session-key";
/// Identity signature domain: "…/identity" || role || pubkey || transcript_hash
const char kIdentityDomain[] = "falcon/pairing/v1/identity";

/// Map SPAKE2-layer failures onto the pairing error taxonomy
PairingError map_spake2_error(Spake2Error error)
{
    switch (error) {
    case Spake2Error::kOk: return PairingError::kOk;
    case Spake2Error::kInvalidPoint: return PairingError::kInvalidPoint;
    case Spake2Error::kMissingLocalShare: return PairingError::kWrongState;
    case Spake2Error::kStateError: return PairingError::kWrongState;
    case Spake2Error::kIdentitySharedSecret: return PairingError::kIdentitySharedSecret;
    case Spake2Error::kConfirmationFailed: return PairingError::kConfirmationFailed;
    case Spake2Error::kCrypto: return PairingError::kCrypto;
    }
    return PairingError::kCrypto;
}

/// RFC 9382 §4: Ke (16 B) → HKDF-SHA256 expand → 32 B session key
bool derive_session_key(const std::array<uint8_t, kSpake2SecretBytes>& ke,
                        std::array<uint8_t, kPairingSessionKeyBytes>& out)
{
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_HKDF, nullptr);
    if (!ctx) {
        return false;
    }
    std::size_t out_len = out.size();
    const bool ok = EVP_PKEY_derive_init(ctx) > 0
        && EVP_PKEY_CTX_hkdf_mode(ctx, EVP_PKEY_HKDEF_MODE_EXPAND_ONLY) > 0
        && EVP_PKEY_CTX_set_hkdf_md(ctx, EVP_sha256()) > 0
        && EVP_PKEY_CTX_set1_hkdf_key(ctx, ke.data(), static_cast<int>(ke.size())) > 0
        && EVP_PKEY_CTX_add1_hkdf_info(ctx,
               reinterpret_cast<const uint8_t*>(kSessionKeyInfo),
               static_cast<int>(std::strlen(kSessionKeyInfo))) > 0
        && EVP_PKEY_derive(ctx, out.data(), &out_len) > 0
        && out_len == out.size();
    EVP_PKEY_CTX_free(ctx);
    return ok;
}

/// Identity signature message: domain || role('A'|'B') || pubkey(32) ||
/// transcript_hash(32). Binding the signer key and the transcript digest
/// makes identity frames useless across sessions (hash differs) and under
/// key substitution (the signed key must equal the claimed key).
std::vector<uint8_t> identity_binding_message(
    char role,
    const std::array<uint8_t, kDeviceIdBytes>& public_key,
    const std::array<uint8_t, kSpake2HashBytes>& transcript_hash)
{
    std::vector<uint8_t> msg;
    msg.reserve(std::strlen(kIdentityDomain) + 1 + kDeviceIdBytes + kSpake2HashBytes);
    msg.insert(msg.end(), kIdentityDomain, kIdentityDomain + std::strlen(kIdentityDomain));
    msg.push_back(static_cast<uint8_t>(role));
    msg.insert(msg.end(), public_key.begin(), public_key.end());
    msg.insert(msg.end(), transcript_hash.begin(), transcript_hash.end());
    return msg;
}

/// identity frame payload = pubkey(32) || sig(64); empty on signing failure
std::vector<uint8_t> make_identity_payload(
    const PairingIdentityKey& identity,
    char role,
    const std::array<uint8_t, kSpake2HashBytes>& transcript_hash)
{
    std::vector<uint8_t> msg = identity_binding_message(role, identity.public_key,
                                                        transcript_hash);
    std::array<uint8_t, 64> sig{};
    if (!ed25519_sign(identity.secret_key, msg, sig)) {
        return {};
    }
    std::vector<uint8_t> payload(kPairingIdentityPayloadBytes, 0);
    std::copy(identity.public_key.begin(), identity.public_key.end(), payload.begin());
    std::copy(sig.begin(), sig.end(), payload.begin() + kDeviceIdBytes);
    return payload;
}

/// Verify the peer identity frame; fills peer_public_key on kOk
PairingError verify_identity_payload(const std::vector<uint8_t>& payload,
                                     char role,
                                     const std::array<uint8_t, kSpake2HashBytes>& transcript_hash,
                                     std::array<uint8_t, kDeviceIdBytes>& peer_public_key)
{
    if (payload.size() != kPairingIdentityPayloadBytes) {
        return PairingError::kBadFrame;
    }
    std::array<uint8_t, kDeviceIdBytes> claimed{};
    std::copy(payload.begin(), payload.begin() + kDeviceIdBytes, claimed.begin());
    std::array<uint8_t, 64> sig{};
    std::copy(payload.begin() + kDeviceIdBytes, payload.end(), sig.begin());
    std::vector<uint8_t> msg = identity_binding_message(role, claimed, transcript_hash);
    if (!ed25519_verify(claimed, msg, sig)) {
        return PairingError::kIdentityRejected;
    }
    peer_public_key = claimed;
    return PairingError::kOk;
}

/// [type][version][payload] wire encoding
std::vector<uint8_t> encode_frame(uint8_t type, const std::vector<uint8_t>& payload)
{
    std::vector<uint8_t> wire;
    wire.reserve(payload.size() + 2);
    wire.push_back(type);
    wire.push_back(kPairingProtocolVersion);
    wire.insert(wire.end(), payload.begin(), payload.end());
    return wire;
}

std::int64_t system_now_seconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace

std::string pairing_error_message(PairingError error)
{
    switch (error) {
    case PairingError::kOk: return "ok";
    case PairingError::kBadCodeFormat: return "pairing code format is invalid";
    case PairingError::kNoLiveSession: return "no pairing session for this code";
    case PairingError::kExpired: return "pairing code expired";
    case PairingError::kAlreadyUsed: return "pairing code already used";
    case PairingError::kAttemptsExhausted: return "too many failed attempts; code locked";
    case PairingError::kAbortedByPeer: return "peer aborted the pairing";
    case PairingError::kBadFrame: return "malformed protocol frame";
    case PairingError::kBadVersion: return "protocol version mismatch";
    case PairingError::kWrongState: return "unexpected frame for current pairing state";
    case PairingError::kReplay: return "pairing session already finished";
    case PairingError::kInvalidPoint: return "peer share is not a valid curve point";
    case PairingError::kIdentitySharedSecret: return "shared secret collapsed to identity";
    case PairingError::kConfirmationFailed: return "key confirmation failed (wrong code?)";
    case PairingError::kIdentityRejected: return "peer identity signature rejected";
    case PairingError::kCrypto: return "cryptographic operation failed";
    }
    return "unknown pairing error";
}

std::string normalize_pairing_code(const std::string& typed)
{
    std::string out;
    out.reserve(typed.size());
    for (char c : typed) {
        if (c == '-' || c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            continue;
        }
        out += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    return out;
}

// ---------------------------------------------------------------------------
// PairingCodeBoard
// ---------------------------------------------------------------------------

PairingCodeBoard::PairingCodeBoard()
    : PairingCodeBoard(Policy{}, {})
{
}

PairingCodeBoard::PairingCodeBoard(Policy policy, std::function<std::int64_t()> now)
    : policy_(policy), now_(std::move(now))
{
    if (!now_) {
        now_ = system_now_seconds;
    }
    if (policy_.ttl_seconds <= 0) {
        policy_.ttl_seconds = 1;
    }
    if (policy_.max_attempts < 0) {
        policy_.max_attempts = 0;
    }
}

void PairingCodeBoard::issue(const std::string& code)
{
    const std::string normalized = normalize_pairing_code(code);
    if (normalized.empty()) {
        return;
    }
    Window window;
    window.expires_at = now_() + policy_.ttl_seconds;
    for (auto& entry : windows_) {
        if (entry.first == normalized) {
            entry.second = window; // re-issue refreshes the deadline
            return;
        }
    }
    windows_.emplace_back(normalized, window);
}

PairingError PairingCodeBoard::admit(const std::string& typed,
                                     std::string& normalized_out) const
{
    const std::string normalized = normalize_pairing_code(typed);
    if (normalized.empty()) {
        return PairingError::kBadCodeFormat;
    }
    const Window* window = nullptr;
    for (const auto& entry : windows_) {
        if (entry.first == normalized) {
            window = &entry.second;
            break;
        }
    }
    if (!window) {
        return PairingError::kNoLiveSession;
    }
    if (window->used) {
        return PairingError::kAlreadyUsed;
    }
    if (now_() > window->expires_at) {
        return PairingError::kExpired;
    }
    if (window->failed_attempts >= policy_.max_attempts) {
        return PairingError::kAttemptsExhausted;
    }
    normalized_out = normalized;
    return PairingError::kOk;
}

void PairingCodeBoard::consume(const std::string& normalized)
{
    const std::string key = normalize_pairing_code(normalized);
    for (auto& entry : windows_) {
        if (entry.first == key) {
            entry.second.used = true;
            return;
        }
    }
}

void PairingCodeBoard::register_failure(const std::string& normalized)
{
    const std::string key = normalize_pairing_code(normalized);
    for (auto& entry : windows_) {
        if (entry.first == key) {
            ++entry.second.failed_attempts;
            return;
        }
    }
}

bool PairingCodeBoard::is_live(const std::string& normalized) const
{
    std::string ignored;
    return admit(normalized, ignored) == PairingError::kOk;
}

// ---------------------------------------------------------------------------
// PairingExchange
// ---------------------------------------------------------------------------

struct PairingExchange::Impl {
    enum class Stage {
        kInitiatorWaitPb,
        kInitiatorWaitCb,
        kInitiatorWaitIdentityB,
        kResponderWaitPa,
        kResponderWaitCa,
        kResponderWaitIdentityA,
        kDone,
    };

    Stage stage = Stage::kDone;
    Spake2Initiator initiator;
    Spake2Responder responder;
    Spake2Secrets secrets;
    /// cA (initiator, sent with pB processing) or cB (responder, withheld
    /// until cA verified)
    std::array<uint8_t, kSpake2ConfirmBytes> confirm_self{};
    PairingIdentityKey identity;
    std::int64_t deadline = 0;
    std::function<std::int64_t()> now;
    std::deque<std::vector<uint8_t>> outbox;
    bool finished = false;
    bool abort_queued = false;
    PairingResult result;

    bool expired() const
    {
        return now && now() >= deadline;
    }

    /// Fail the exchange: terminal result set; by default exactly one
    /// abort is queued. A peer-initiated abort must NOT be answered with
    /// a retaliation abort (the peer's session is already terminal), so
    /// @p queue_abort is false in that case.
    void fail(PairingError error, bool queue_abort = true)
    {
        if (finished) {
            return;
        }
        result.completed = false;
        result.error = error;
        if (queue_abort && !abort_queued) {
            outbox.push_back(encode_frame(kFrameAbort, {}));
            abort_queued = true;
        }
        stage = Stage::kDone;
        finished = true;
    }

    void complete(const std::array<uint8_t, kDeviceIdBytes>& peer_key)
    {
        result.completed = true;
        result.error = PairingError::kOk;
        result.peer_public_key = peer_key;
        stage = Stage::kDone;
        finished = true;
    }

    /// Shared pre-checks for every inbound frame: finished / size / version
    /// / deadline. Fills payload_out when the frame is processable.
    PairingError precheck(const std::vector<uint8_t>& wire,
                          std::vector<uint8_t>& payload_out)
    {
        if (finished) {
            return PairingError::kReplay;
        }
        if (expired()) {
            return PairingError::kExpired;
        }
        if (wire.size() < 2 || wire.size() > kMaxFrameBytes) {
            return PairingError::kBadFrame;
        }
        if (wire[1] != kPairingProtocolVersion) {
            return PairingError::kBadVersion;
        }
        payload_out.assign(wire.begin() + 2, wire.end());
        return PairingError::kOk;
    }

    /// Frame-type gate: abort from the peer is always terminal; anything
    /// other than the expected type is a sequencing violation (this also
    /// covers replaying an already-consumed frame).
    PairingError expect_type(const std::vector<uint8_t>& wire, uint8_t want) const
    {
        if (wire[0] == kFrameAbort) {
            return PairingError::kAbortedByPeer;
        }
        if (wire[0] != want) {
            return PairingError::kWrongState;
        }
        return PairingError::kOk;
    }

    PairingError queue_identity(char role)
    {
        const std::vector<uint8_t> id_payload = make_identity_payload(identity, role,
                                                                      secrets.transcript_hash);
        if (id_payload.empty()) {
            return PairingError::kCrypto;
        }
        const uint8_t type = role == 'A' ? kFrameIdentityA : kFrameIdentityB;
        outbox.push_back(encode_frame(type, id_payload));
        return PairingError::kOk;
    }

    /// Identity verification + session key derivation + completion.
    PairingError finish_with_identity(const std::vector<uint8_t>& payload, char peer_role)
    {
        std::array<uint8_t, kDeviceIdBytes> peer{};
        const PairingError e = verify_identity_payload(payload, peer_role,
                                                       secrets.transcript_hash, peer);
        if (e != PairingError::kOk) {
            return e;
        }
        if (!derive_session_key(secrets.session_key, result.session_key)) {
            return PairingError::kCrypto;
        }
        complete(peer);
        return PairingError::kOk;
    }
};

PairingExchange::PairingExchange() = default;
PairingExchange::~PairingExchange() = default;

std::unique_ptr<PairingExchange> PairingExchange::initiator(const Config& config,
                                                            PairingError* err)
{
    const auto set_err = [err](PairingError e) -> std::unique_ptr<PairingExchange> {
        if (err) {
            *err = e;
        }
        return nullptr;
    };
    const std::string code = normalize_pairing_code(config.code);
    if (code.empty()) {
        return set_err(PairingError::kBadCodeFormat);
    }
    std::unique_ptr<PairingExchange> ex(new PairingExchange());
    ex->impl_ = std::make_unique<Impl>();
    Impl& impl = *ex->impl_;
    impl.identity = config.identity;
    impl.now = config.now ? config.now : system_now_seconds;
    impl.deadline = impl.now() + config.ttl_seconds;
    const std::vector<uint8_t> password(code.begin(), code.end());
    if (!impl.initiator.init(password)) {
        return set_err(PairingError::kCrypto);
    }
    std::array<uint8_t, kSpake2ShareBytes> p_a{};
    if (!impl.initiator.generate_share(p_a)) {
        return set_err(PairingError::kCrypto);
    }
    impl.outbox.push_back(encode_frame(kFramePA,
                                       std::vector<uint8_t>(p_a.begin(), p_a.end())));
    impl.stage = Impl::Stage::kInitiatorWaitPb;
    if (err) {
        *err = PairingError::kOk;
    }
    return ex;
}

std::unique_ptr<PairingExchange> PairingExchange::responder(const Config& config,
                                                            PairingError* err)
{
    const auto set_err = [err](PairingError e) -> std::unique_ptr<PairingExchange> {
        if (err) {
            *err = e;
        }
        return nullptr;
    };
    const std::string code = normalize_pairing_code(config.code);
    if (code.empty()) {
        return set_err(PairingError::kBadCodeFormat);
    }
    std::unique_ptr<PairingExchange> ex(new PairingExchange());
    ex->impl_ = std::make_unique<Impl>();
    Impl& impl = *ex->impl_;
    impl.identity = config.identity;
    impl.now = config.now ? config.now : system_now_seconds;
    impl.deadline = impl.now() + config.ttl_seconds;
    const std::vector<uint8_t> password(code.begin(), code.end());
    if (!impl.responder.init(password)) {
        return set_err(PairingError::kCrypto);
    }
    impl.stage = Impl::Stage::kResponderWaitPa;
    if (err) {
        *err = PairingError::kOk;
    }
    return ex;
}

std::vector<std::vector<uint8_t>> PairingExchange::start()
{
    Impl& impl = *impl_;
    if (!impl.finished && impl.expired()) {
        impl.fail(PairingError::kExpired);
    }
    std::vector<std::vector<uint8_t>> out;
    while (!impl.outbox.empty()) {
        out.push_back(std::move(impl.outbox.front()));
        impl.outbox.pop_front();
    }
    return out;
}

std::vector<std::vector<uint8_t>> PairingExchange::feed(const std::vector<uint8_t>& wire)
{
    Impl& impl = *impl_;
    std::vector<uint8_t> payload;
    PairingError err = impl.precheck(wire, payload);
    if (err == PairingError::kOk) {
        using S = Impl::Stage;
        switch (impl.stage) {
        case S::kInitiatorWaitPb: {
            err = impl.expect_type(wire, kFramePB);
            if (err != PairingError::kOk) {
                break;
            }
            std::array<uint8_t, kSpake2ConfirmBytes> confirm{};
            const Spake2Error e = impl.initiator.process_peer_share(payload, impl.secrets,
                                                                    confirm);
            err = map_spake2_error(e);
            if (err != PairingError::kOk) {
                break;
            }
            impl.confirm_self = confirm;
            impl.outbox.push_back(encode_frame(kFrameConfirmA,
                                               std::vector<uint8_t>(confirm.begin(),
                                                                    confirm.end())));
            impl.stage = S::kInitiatorWaitCb;
            err = PairingError::kOk;
            break;
        }
        case S::kInitiatorWaitCb: {
            err = impl.expect_type(wire, kFrameConfirmB);
            if (err != PairingError::kOk) {
                break;
            }
            if (payload.size() != kSpake2ConfirmBytes) {
                err = PairingError::kBadFrame;
                break;
            }
            std::array<uint8_t, kSpake2ConfirmBytes> tag{};
            std::copy(payload.begin(), payload.end(), tag.begin());
            err = map_spake2_error(impl.initiator.verify_peer_confirmation(impl.secrets, tag));
            if (err != PairingError::kOk) {
                break;
            }
            err = impl.queue_identity('A');
            if (err != PairingError::kOk) {
                break;
            }
            impl.stage = S::kInitiatorWaitIdentityB;
            err = PairingError::kOk;
            break;
        }
        case S::kInitiatorWaitIdentityB:
            err = impl.expect_type(wire, kFrameIdentityB);
            if (err != PairingError::kOk) {
                break;
            }
            err = impl.finish_with_identity(payload, 'B');
            break;
        case S::kResponderWaitPa: {
            err = impl.expect_type(wire, kFramePA);
            if (err != PairingError::kOk) {
                break;
            }
            std::array<uint8_t, kSpake2ShareBytes> p_b{};
            std::array<uint8_t, kSpake2ConfirmBytes> confirm{};
            const Spake2Error e = impl.responder.process_peer_share(payload, p_b,
                                                                    impl.secrets, confirm);
            err = map_spake2_error(e);
            if (err != PairingError::kOk) {
                break;
            }
            impl.confirm_self = confirm; // cB, withheld until cA verifies
            impl.outbox.push_back(encode_frame(kFramePB,
                                               std::vector<uint8_t>(p_b.begin(), p_b.end())));
            impl.stage = S::kResponderWaitCa;
            err = PairingError::kOk;
            break;
        }
        case S::kResponderWaitCa: {
            err = impl.expect_type(wire, kFrameConfirmA);
            if (err != PairingError::kOk) {
                break;
            }
            if (payload.size() != kSpake2ConfirmBytes) {
                err = PairingError::kBadFrame;
                break;
            }
            std::array<uint8_t, kSpake2ConfirmBytes> tag{};
            std::copy(payload.begin(), payload.end(), tag.begin());
            err = map_spake2_error(impl.responder.verify_peer_confirmation(impl.secrets, tag));
            if (err != PairingError::kOk) {
                break;
            }
            impl.outbox.push_back(encode_frame(kFrameConfirmB,
                                               std::vector<uint8_t>(impl.confirm_self.begin(),
                                                                    impl.confirm_self.end())));
            err = impl.queue_identity('B');
            if (err != PairingError::kOk) {
                break;
            }
            impl.stage = S::kResponderWaitIdentityA;
            err = PairingError::kOk;
            break;
        }
        case S::kResponderWaitIdentityA:
            err = impl.expect_type(wire, kFrameIdentityA);
            if (err != PairingError::kOk) {
                break;
            }
            err = impl.finish_with_identity(payload, 'A');
            break;
        case S::kDone:
            err = PairingError::kWrongState;
            break;
        }
    }
    if (err != PairingError::kOk && !impl.finished) {
        impl.fail(err, /*queue_abort=*/err != PairingError::kAbortedByPeer);
    }
    std::vector<std::vector<uint8_t>> out;
    while (!impl.outbox.empty()) {
        out.push_back(std::move(impl.outbox.front()));
        impl.outbox.pop_front();
    }
    return out;
}

PairingResult PairingExchange::poll() const
{
    Impl& impl = *impl_;
    if (!impl.finished) {
        PairingResult pending;
        return pending;
    }
    return impl.result;
}

bool PairingExchange::is_finished() const
{
    return impl_->finished;
}

std::vector<std::vector<uint8_t>> PairingExchange::abort_frame()
{
    Impl& impl = *impl_;
    if (impl.finished || impl.abort_queued) {
        return {};
    }
    impl.outbox.push_back(encode_frame(kFrameAbort, {}));
    impl.abort_queued = true;
    std::vector<std::vector<uint8_t>> out;
    while (!impl.outbox.empty()) {
        out.push_back(std::move(impl.outbox.front()));
        impl.outbox.pop_front();
    }
    return out;
}

} // namespace falcon::net
