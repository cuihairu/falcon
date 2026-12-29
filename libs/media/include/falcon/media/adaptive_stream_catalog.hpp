/**
 * @file adaptive_stream_catalog.hpp
 * @brief MED-020 HLS/DASH isolation by manifest, bitrate and chunk version
 *
 * Keeps adaptive streaming segment identities and cache/coalescer keys strictly
 * separated by (format, content_id, manifest_id, manifest_version, bitrate_bps,
 * chunk_version, chunk_index). Authorization is delegated unchanged to
 * MediaAccessRegistry (MED-007) on the content_id bound to the manifest, so
 * switching variant or manifest version never widens read/share grants.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include <falcon/media/content_manifest.hpp>
#include <falcon/media/media_access_policy.hpp>
#include <falcon/media/chunk_request_coalescer.hpp>

namespace falcon::media {

enum class AdaptiveStreamFormat : std::uint8_t {
    Hls,
    Dash,
};

struct AdaptiveVariant {
    std::uint64_t bitrate_bps = 0;
    std::uint64_t chunk_version = 0;
    std::uint64_t total_size = 0;
    std::vector<ContentChunk> chunks;
    std::vector<std::string> segment_uris;
};

struct AdaptiveStreamManifest {
    AdaptiveStreamFormat format = AdaptiveStreamFormat::Hls;
    std::string issuer;
    std::string content_id;
    std::string manifest_id;
    std::uint64_t manifest_version = 0;
    std::uint64_t expires_at_epoch = 0;
    std::vector<AdaptiveVariant> variants;
};

struct AdaptiveChunkRequest {
    AdaptiveStreamFormat format = AdaptiveStreamFormat::Hls;
    std::string content_id;
    std::string manifest_id;
    std::uint64_t manifest_version = 0;
    std::uint64_t bitrate_bps = 0;
    std::uint64_t chunk_version = 0;
    std::uint32_t chunk_index = 0;
    bool allow_swarm_share = false;
};

struct AdaptiveChunkDescriptor {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::string sha256;
    std::string segment_uri;
    std::uint64_t total_size = 0;
};

struct AdaptiveStreamDecision {
    bool allowed = false;
    std::string reason_code = "not_evaluated";
    std::string cache_key;
    ChunkKey coalescer_key;
    AdaptiveChunkDescriptor descriptor;
};

const char* adaptive_stream_format_name(AdaptiveStreamFormat format) noexcept;
std::string adaptive_variant_cache_key(const AdaptiveChunkRequest& request);

class AdaptiveStreamCatalog {
public:
    std::string register_manifest(const AdaptiveStreamManifest& manifest,
                                  std::uint64_t now_epoch);

    AdaptiveStreamDecision authorize_chunk(
        const AdaptiveChunkRequest& request,
        const MediaIdentity& identity,
        const MediaAccessRegistry& access,
        std::uint64_t now_epoch) const;

    [[nodiscard]] std::size_t manifest_count() const noexcept {
        return manifests_.size();
    }
    [[nodiscard]] std::size_t variant_count() const noexcept;

private:
    using ManifestKey = std::tuple<int, std::string, std::string>;
    using VariantKey = std::pair<std::uint64_t, std::uint64_t>;
    struct StoredManifest {
        AdaptiveStreamManifest manifest;
        std::string fingerprint;
    };
    static std::string fingerprint(const AdaptiveStreamManifest& manifest);

    std::map<ManifestKey, StoredManifest> manifests_;
};

} // namespace falcon::media
