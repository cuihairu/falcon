/**
 * @file media_swarm_client.hpp
 * @brief MED-008 standalone Swarm rendezvous client for independent media hosts
 *
 * This client speaks the existing falcon.swarm JSON-RPC wire protocol without
 * embedding the daemon, rendezvous server, WebSocket subscriber, or core engine.
 * A host injects a transport (see media_swarm_transport.hpp for the optional
 * libcurl implementation), so even the HTTP stack is replaceable.
 *
 * Wire constants mirror the rendezvous protocol header; the MED-008 guard
 * checks they stay in sync.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include <falcon/media/content_manifest.hpp>
#include <falcon/media/swarm_source.hpp>

namespace falcon::media {

// Wire method names (falcon-swarmd §7.3).
inline constexpr char kMediaSwarmMethodRegister[] = "falcon.swarm.register";
inline constexpr char kMediaSwarmMethodHeartbeat[] = "falcon.swarm.heartbeat";
inline constexpr char kMediaSwarmMethodAnnounce[] = "falcon.swarm.announce";
inline constexpr char kMediaSwarmMethodRetract[] = "falcon.swarm.retract";
inline constexpr char kMediaSwarmMethodQuery[] = "falcon.swarm.query";
inline constexpr char kMediaSwarmMethodUnsubscribe[] = "falcon.swarm.unsubscribe";

// Local client error codes. Server error codes are passed through unchanged.
inline constexpr int kMediaSwarmTransportError = -1;
inline constexpr int kMediaSwarmParseError = -32700;
inline constexpr int kMediaSwarmUnknownSession = -32003;
inline constexpr int kMediaSwarmGateDenied = -32011;
inline constexpr int kMediaSwarmNoSession = -32012;

struct MediaSwarmReply {
    bool transport_ok = false;
    long http_status = 0;
    std::string body;
    std::string transport_error;
};

using MediaSwarmTransport =
    std::function<MediaSwarmReply(const std::string& method,
                                  const std::string& json_body)>;

struct MediaSwarmConfig {
    std::string agent = "falcon-media-swarm";
    std::string group_token;
    std::string advertise_addr;
    bool advertise_direct = true;
    int initial_request_id = 1;
};

struct MediaSwarmRpcError {
    int code = 0;
    std::string message;
    long http_status = 0;

    bool ok() const { return code == 0; }
};

struct MediaSwarmIdentity {
    std::string node_id;            // 32 lowercase hex chars
    std::string pubkey_hex;         // DER(SPKI) lowercase hex, 88 chars
    std::vector<std::uint8_t> private_seed;  // 32 raw Ed25519 seed bytes

    bool valid() const {
        return node_id.size() == 32 && pubkey_hex.size() == 88 &&
               private_seed.size() == 32;
    }
};

/// Generate an Ed25519 identity via OpenSSL EVP when available; otherwise
/// returns an invalid identity (caller must supply its own).
MediaSwarmIdentity generate_media_swarm_identity();

/// Canonical signing payload shared with the rendezvous server:
/// method + "\n" + nonce + "\n" + sha256_hex(canonical_params).
std::string media_swarm_signing_payload(const std::string& method,
                                        const std::string& nonce,
                                        const std::string& canonical_params);

/// Ed25519 sign payload; returns lowercase hex (128 chars) or empty on error.
std::string media_swarm_sign(const MediaSwarmIdentity& identity,
                             const std::string& payload);

class MediaSwarmClient {
public:
    MediaSwarmClient(MediaSwarmConfig config,
                     MediaSwarmIdentity identity,
                     MediaSwarmTransport transport);

    MediaSwarmClient(const MediaSwarmClient&) = delete;
    MediaSwarmClient& operator=(const MediaSwarmClient&) = delete;

    /// Two-step challenge registration. On success stores session_ and exposes
    /// it via session(). Re-register refreshes an expired session.
    MediaSwarmRpcError register_session();

    MediaSwarmRpcError heartbeat();
    MediaSwarmRpcError unsubscribe();

    /// Query sources for a 64-char lowercase hex digest; requires a session.
    MediaSwarmRpcError query_sources(const std::string& sha256_hex,
                                     nlohmann::json* result = nullptr);

    /// Announce a single chunk only when may_announce_chunk() allows it
    /// (verified + authorized + unexpired + matching manifest digest).
    /// Denied chunks never reach the transport.
    MediaSwarmRpcError announce_chunk(const ContentManifest& manifest,
                                      ChunkIndex chunk_index,
                                      bool authorized_to_announce,
                                      bool locally_verified,
                                      std::uint64_t now_epoch,
                                      nlohmann::json* result = nullptr);

    /// Retract a previously announced chunk digest.
    MediaSwarmRpcError retract_chunk(const std::string& sha256_hex,
                                     nlohmann::json* result = nullptr);

    std::string session() const { return session_; }
    std::string node_id() const { return identity_.node_id; }
    int registration_attempts() const { return registration_attempts_; }

private:
    MediaSwarmRpcError rpc_call(const std::string& method,
                                const nlohmann::json& params,
                                nlohmann::json* result);
    MediaSwarmRpcError require_session();
    std::string next_nonce();

    MediaSwarmConfig config_;
    MediaSwarmIdentity identity_;
    MediaSwarmTransport transport_;
    std::string session_;
    int next_request_id_ = 1;
    int registration_attempts_ = 0;
};

} // namespace falcon::media
