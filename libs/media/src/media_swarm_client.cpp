/**
 * @file media_swarm_client.cpp
 * @brief MED-008 standalone Swarm client implementation
 */

#include <falcon/media/media_swarm_client.hpp>

#include <falcon/media/chunk_verifier.hpp>

#ifdef FALCON_MEDIA_SWARM_OPENSSL
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/x509.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>

namespace falcon::media {

namespace {

constexpr char kHexDigits[] = "0123456789abcdef";

std::string bytes_to_hex(const std::uint8_t* data, std::size_t len) {
    if (data == nullptr) {
        return {};
    }
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kHexDigits[data[i] >> 4]);
        out.push_back(kHexDigits[data[i] & 0x0F]);
    }
    return out;
}

bool is_lower_hex(const std::string& text, std::size_t expected) {
    if (text.size() != expected) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

std::string canonical_json(const nlohmann::json& value) {
    return value.dump(-1, ' ', false);
}

nlohmann::json make_request(const std::string& method,
                            const nlohmann::json& params,
                            int id) {
    return nlohmann::json{{"jsonrpc", "2.0"},
                          {"id", id},
                          {"method", method},
                          {"params", params}};
}

MediaSwarmRpcError local_error(int code, const std::string& message,
                               long http_status = 0) {
    MediaSwarmRpcError err;
    err.code = code;
    err.message = message;
    err.http_status = http_status;
    return err;
}

} // namespace

std::string media_swarm_signing_payload(const std::string& method,
                                        const std::string& nonce,
                                        const std::string& canonical_params) {
    const std::string digest = sha256_hex(canonical_params.data(),
                                          canonical_params.size());
    if (digest.empty()) {
        return {};
    }
    return method + "\n" + nonce + "\n" + digest;
}

MediaSwarmIdentity generate_media_swarm_identity() {
    MediaSwarmIdentity identity;
#ifdef FALCON_MEDIA_SWARM_OPENSSL
    EVP_PKEY_CTX* ctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    if (ctx == nullptr) {
        return identity;
    }
    EVP_PKEY* pkey = nullptr;
    if (EVP_PKEY_keygen_init(ctx) != 1 || EVP_PKEY_keygen(ctx, &pkey) != 1) {
        EVP_PKEY_CTX_free(ctx);
        return identity;
    }
    EVP_PKEY_CTX_free(ctx);

    std::size_t seed_len = 0;
    if (EVP_PKEY_get_raw_private_key(pkey, nullptr, &seed_len) != 1 ||
        seed_len != 32) {
        EVP_PKEY_free(pkey);
        return identity;
    }
    identity.private_seed.resize(seed_len);
    if (EVP_PKEY_get_raw_private_key(pkey, identity.private_seed.data(),
                                     &seed_len) != 1 || seed_len != 32) {
        EVP_PKEY_free(pkey);
        identity.private_seed.clear();
        return identity;
    }

    const int der_len = i2d_PUBKEY(pkey, nullptr);
    std::vector<std::uint8_t> der;
    if (der_len > 0) {
        der.resize(static_cast<std::size_t>(der_len));
        unsigned char* ptr = der.data();
        if (i2d_PUBKEY(pkey, &ptr) != der_len) {
            der.clear();
        }
    }
    EVP_PKEY_free(pkey);
    if (der.empty()) {
        identity.private_seed.clear();
        return identity;
    }
    identity.pubkey_hex = bytes_to_hex(der.data(), der.size());
    identity.node_id = sha256_hex(der.data(), der.size()).substr(0, 32);
    if (!identity.valid()) {
        identity = MediaSwarmIdentity{};
    }
#endif
    return identity;
}

std::string media_swarm_sign(const MediaSwarmIdentity& identity,
                             const std::string& payload) {
#ifdef FALCON_MEDIA_SWARM_OPENSSL
    if (!identity.valid() || payload.empty()) {
        return {};
    }
    EVP_PKEY* pkey = EVP_PKEY_new_raw_private_key(
        EVP_PKEY_ED25519, nullptr, identity.private_seed.data(),
        identity.private_seed.size());
    if (pkey == nullptr) {
        return {};
    }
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
            result = bytes_to_hex(sig.data(), out_len);
        }
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return result;
#else
    (void)identity;
    (void)payload;
    return {};
#endif
}

MediaSwarmClient::MediaSwarmClient(MediaSwarmConfig config,
                                   MediaSwarmIdentity identity,
                                   MediaSwarmTransport transport)
    : config_(std::move(config)),
      identity_(std::move(identity)),
      transport_(std::move(transport)),
      next_request_id_(config_.initial_request_id) {}

std::string MediaSwarmClient::next_nonce() {
#ifdef FALCON_MEDIA_SWARM_OPENSSL
    std::uint8_t bytes[8] = {};
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) {
        return {};
    }
    return bytes_to_hex(bytes, sizeof(bytes));
#else
    return {};
#endif
}

MediaSwarmRpcError MediaSwarmClient::rpc_call(const std::string& method,
                                              const nlohmann::json& params,
                                              nlohmann::json* result) {
    if (!transport_) {
        return local_error(kMediaSwarmTransportError, "swarm transport missing");
    }
    const std::string body =
        make_request(method, params, next_request_id_++).dump();
    const MediaSwarmReply reply = transport_(method, body);
    if (!reply.transport_ok) {
        return local_error(kMediaSwarmTransportError,
                           reply.transport_error.empty()
                               ? "swarm transport failed"
                               : reply.transport_error);
    }
    MediaSwarmRpcError err;
    err.http_status = reply.http_status;
    nlohmann::json envelope;
    try {
        envelope = nlohmann::json::parse(reply.body);
    } catch (const std::exception&) {
        return local_error(kMediaSwarmParseError, "invalid JSON-RPC response",
                           reply.http_status);
    }
    if (!envelope.is_object()) {
        return local_error(kMediaSwarmParseError, "JSON-RPC envelope not object",
                           reply.http_status);
    }
    const auto eit = envelope.find("error");
    if (eit != envelope.end() && eit->is_object()) {
        const auto code = eit->find("code");
        const auto msg = eit->find("message");
        err.code = (code != eit->end() && code->is_number())
                       ? code->get<int>()
                       : kMediaSwarmTransportError;
        if (msg != eit->end() && msg->is_string()) {
            err.message = msg->get<std::string>();
        }
        return err;
    }
    if (result != nullptr) {
        const auto rit = envelope.find("result");
        if (rit != envelope.end()) {
            *result = *rit;
        }
    }
    return err;
}

MediaSwarmRpcError MediaSwarmClient::register_session() {
    ++registration_attempts_;
    if (!identity_.valid()) {
        return local_error(kMediaSwarmTransportError,
                           "invalid media swarm identity");
    }
    const std::string nonce = next_nonce();
    if (nonce.empty()) {
        return local_error(kMediaSwarmTransportError,
                           "nonce generation failed");
    }
    nlohmann::json params{{"node_id", identity_.node_id},
                          {"pubkey", identity_.pubkey_hex},
                          {"nonce", nonce},
                          {"agent", config_.agent}};
    if (!config_.group_token.empty()) {
        params["group_token"] = config_.group_token;
    }
    if (!config_.advertise_addr.empty()) {
        params["advertise"] = {{"addr", config_.advertise_addr},
                               {"direct", config_.advertise_direct}};
    }
    const std::string canonical = canonical_json(params);
    nlohmann::json step1;
    MediaSwarmRpcError err = rpc_call(kMediaSwarmMethodRegister, params, &step1);
    if (!err.ok()) {
        return err;
    }
    const auto chal = step1.find("challenge");
    if (chal == step1.end() || !chal->is_string() || chal->get<std::string>().empty()) {
        return local_error(kMediaSwarmTransportError,
                           "challenge missing in register step1");
    }
    const std::string payload = media_swarm_signing_payload(
        kMediaSwarmMethodRegister, nonce, canonical);
    const std::string sig = media_swarm_sign(identity_, payload);
    if (sig.empty()) {
        return local_error(kMediaSwarmTransportError, "Ed25519 signing failed");
    }
    params["challenge_sig"] = sig;

    nlohmann::json step2;
    err = rpc_call(kMediaSwarmMethodRegister, params, &step2);
    if (!err.ok()) {
        return err;
    }
    const auto session = step2.find("session");
    if (session == step2.end() || !session->is_string() ||
        session->get<std::string>().empty()) {
        return local_error(kMediaSwarmTransportError,
                           "session missing in register step2");
    }
    session_ = session->get<std::string>();
    return err;
}

MediaSwarmRpcError MediaSwarmClient::require_session() {
    if (session_.empty()) {
        return local_error(kMediaSwarmNoSession, "swarm session not registered");
    }
    return {};
}

MediaSwarmRpcError MediaSwarmClient::heartbeat() {
    if (auto err = require_session(); !err.ok()) {
        return err;
    }
    return rpc_call(kMediaSwarmMethodHeartbeat, {{"session", session_}}, nullptr);
}

MediaSwarmRpcError MediaSwarmClient::unsubscribe() {
    if (auto err = require_session(); !err.ok()) {
        return err;
    }
    MediaSwarmRpcError err =
        rpc_call(kMediaSwarmMethodUnsubscribe, {{"session", session_}}, nullptr);
    if (err.ok()) {
        session_.clear();
    }
    return err;
}

MediaSwarmRpcError MediaSwarmClient::query_sources(
    const std::string& sha256_hex_digest, nlohmann::json* result) {
    if (auto err = require_session(); !err.ok()) {
        return err;
    }
    if (!is_lower_hex(sha256_hex_digest, 64)) {
        return local_error(kMediaSwarmGateDenied,
                           "query digest must be 64 lowercase hex chars");
    }
    return rpc_call(kMediaSwarmMethodQuery,
                    {{"session", session_}, {"sha256", sha256_hex_digest}},
                    result);
}

MediaSwarmRpcError MediaSwarmClient::announce_chunk(
    const ContentManifest& manifest,
    ChunkIndex chunk_index,
    bool authorized_to_announce,
    bool locally_verified,
    std::uint64_t now_epoch,
    nlohmann::json* result) {
    if (auto err = require_session(); !err.ok()) {
        return err;
    }
    if (chunk_index >= manifest.chunks.size()) {
        return local_error(kMediaSwarmGateDenied, "chunk index out of range");
    }
    const auto& chunk = manifest.chunks[chunk_index];
    SwarmChunkAccess access;
    access.content_id = manifest.content_id;
    access.version = manifest.version;
    access.chunk_index = chunk_index;
    access.sha256 = chunk.sha256;
    access.authorized_to_announce = authorized_to_announce;
    access.locally_verified = locally_verified;
    access.expires_at_epoch = manifest.expires_at_epoch;
    if (!may_announce_chunk(access, manifest, now_epoch)) {
        return local_error(kMediaSwarmGateDenied,
                           "chunk is not eligible for swarm announcement");
    }

    const std::string nonce = next_nonce();
    if (nonce.empty()) {
        return local_error(kMediaSwarmTransportError,
                           "nonce generation failed");
    }
    nlohmann::json params{
        {"session", session_},
        {"nonce", nonce},
        {"resources", nlohmann::json::array(
                          {{{"kind", "file"},
                            {"sha256", chunk.sha256},
                            {"name", manifest.content_id},
                            {"has_size", true},
                            {"size", chunk.length}}})},
    };
    const std::string canonical = canonical_json(params);
    // The rendezvous server signs announce/retract with the session in the
    // nonce slot (section 16.2, no per-request challenge); the random nonce
    // stays only as a params field so both sides canonicalize the same bytes.
    const std::string payload =
        media_swarm_signing_payload(kMediaSwarmMethodAnnounce, session_, canonical);
    const std::string sig = media_swarm_sign(identity_, payload);
    if (sig.empty()) {
        return local_error(kMediaSwarmTransportError, "Ed25519 signing failed");
    }
    params["sig"] = sig;
    return rpc_call(kMediaSwarmMethodAnnounce, params, result);
}

MediaSwarmRpcError MediaSwarmClient::retract_chunk(
    const std::string& sha256_hex_digest, nlohmann::json* result) {
    if (auto err = require_session(); !err.ok()) {
        return err;
    }
    if (!is_lower_hex(sha256_hex_digest, 64)) {
        return local_error(kMediaSwarmGateDenied,
                           "retract digest must be 64 lowercase hex chars");
    }
    const std::string nonce = next_nonce();
    if (nonce.empty()) {
        return local_error(kMediaSwarmTransportError,
                           "nonce generation failed");
    }
    nlohmann::json params{{"session", session_},
                          {"nonce", nonce},
                          {"sha256s", nlohmann::json::array({sha256_hex_digest})}};
    const std::string canonical = canonical_json(params);
    const std::string payload =
        media_swarm_signing_payload(kMediaSwarmMethodRetract, session_, canonical);
    const std::string sig = media_swarm_sign(identity_, payload);
    if (sig.empty()) {
        return local_error(kMediaSwarmTransportError, "Ed25519 signing failed");
    }
    params["sig"] = sig;
    return rpc_call(kMediaSwarmMethodRetract, params, result);
}

} // namespace falcon::media
