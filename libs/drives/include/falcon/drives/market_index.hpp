/**
 * @file market_index.hpp
 * @brief Publisher-side market index service (PLUGIN-MARKET-001, slice 3)
 *
 * The publisher side of the signed marketplace: assemble a manifest from
 * plugin payloads on disk, hash each payload, and sign the canonical
 * manifest bytes with the publisher's Ed25519 key. The output is the index
 * document the independent updater (slice 2) fetches and verifies — closing
 * the loop publisher -> index -> updater -> installer entirely within the
 * same trust model.
 *
 * Key handling: the builder accepts the 32-byte Ed25519 private seed as hex
 * (the same representation the public key uses in manifests), never an
 * environment-derived or auto-generated key, so a publisher identity is
 * always an explicit decision.
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <falcon/drives/market_manifest.hpp>

namespace falcon::drives {

/// One plugin the publisher wants listed in the index.
struct IndexEntry {
    std::string name;
    std::string version;
    std::string abi_version;             // defaults to current_abi_version()
    std::vector<std::string> platforms;  // defaults to {current_platform()}
    std::string license;                 // SPDX id, required
    std::vector<std::string> permissions;
    std::string url;                     // remote payload URL, may be empty
    std::string payload_path;            // payload file on disk, required
};

struct IndexResult {
    ManifestStatus status = ManifestStatus::kOk;
    /// Signed index document, ready to serve from the market endpoint.
    std::string index_json;
    /// First failure encountered, empty on success.
    std::string message;
    /// Resulting public key (hex) for distribution with the index.
    std::string public_key_hex;
};

/// Assembles and signs market index documents.
class MarketIndexBuilder {
public:
    explicit MarketIndexBuilder(std::string publisher_id);

    /// Build a signed index over `entries`. `private_key_hex` is the 64-hex
    /// Ed25519 private seed; it never leaves this call. Payloads are hashed
    /// from `payload_path` and the resulting SHA-256 is embedded per entry.
    IndexResult build(const std::vector<IndexEntry>& entries,
                      const std::string& private_key_hex) const;

    /// Derive the public key (hex) for a 64-hex private seed, or empty on
    /// a malformed key.
    static std::string public_key_hex(const std::string& private_key_hex);

private:
    std::string publisher_id_;
};

} // namespace falcon::drives
