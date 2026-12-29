/**
 * @file adaptive_stream_catalog.cpp
 * @brief MED-020 adaptive streaming variant isolation and authorization bridge
 */

#include <falcon/media/adaptive_stream_catalog.hpp>

#include <algorithm>
#include <cstdio>
#include <set>
#include <sstream>

namespace falcon::media {

namespace {

std::string hex_text(const std::string& raw) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out.push_back(kDigits[c >> 4]);
        out.push_back(kDigits[c & 0x0f]);
    }
    return out;
}

std::string hex64(std::uint64_t value) {
    char buf[17] = {};
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(value));
    return std::string(buf);
}

bool valid_format(AdaptiveStreamFormat format) {
    return format == AdaptiveStreamFormat::Hls ||
           format == AdaptiveStreamFormat::Dash;
}

const char* access_reason_code(MediaAccessDecision decision) noexcept {
    switch (decision) {
        case MediaAccessDecision::Ok: return "ok";
        case MediaAccessDecision::InvalidIdentity: return "invalid_identity";
        case MediaAccessDecision::NoMatchingGrant: return "no_matching_grant";
        case MediaAccessDecision::NoReadGrant: return "no_read_grant";
        case MediaAccessDecision::NoUploadGrant: return "no_upload_grant";
        case MediaAccessDecision::NoShareGrant: return "no_share_grant";
        case MediaAccessDecision::ExpiredGrant: return "grant_expired";
    }
    return "unknown";
}

} // namespace

const char* adaptive_stream_format_name(AdaptiveStreamFormat format) noexcept {
    switch (format) {
        case AdaptiveStreamFormat::Hls: return "hls";
        case AdaptiveStreamFormat::Dash: return "dash";
    }
    return "unknown";
}

std::string adaptive_variant_cache_key(const AdaptiveChunkRequest& request) {
    std::ostringstream out;
    out << adaptive_stream_format_name(request.format) << '|'
        << hex_text(request.content_id) << '|'
        << hex_text(request.manifest_id) << '|'
        << hex64(request.manifest_version) << '|'
        << hex64(request.bitrate_bps) << '|'
        << hex64(request.chunk_version) << '|'
        << hex64(request.chunk_index);
    return out.str();
}

std::string AdaptiveStreamCatalog::fingerprint(
    const AdaptiveStreamManifest& manifest) {
    std::ostringstream out;
    out << adaptive_stream_format_name(manifest.format) << '|'
        << hex_text(manifest.issuer) << '|'
        << hex_text(manifest.content_id) << '|'
        << hex_text(manifest.manifest_id) << '|'
        << hex64(manifest.manifest_version) << '|'
        << hex64(manifest.expires_at_epoch);
    for (const auto& v : manifest.variants) {
        out << "|V" << hex64(v.bitrate_bps) << ':' << hex64(v.chunk_version)
            << ':' << hex64(v.total_size);
        for (const auto& c : v.chunks) {
            out << ':' << hex64(c.index) << ':' << hex64(c.offset) << ':'
                << hex64(c.length) << ':' << hex_text(c.sha256);
        }
        for (const auto& uri : v.segment_uris) {
            out << ':' << hex_text(uri);
        }
    }
    return out.str();
}

std::string AdaptiveStreamCatalog::register_manifest(
    const AdaptiveStreamManifest& manifest, std::uint64_t now_epoch) {
    if (!valid_format(manifest.format)) return "invalid_stream_format";
    if (manifest.issuer.empty() || manifest.content_id.empty() ||
        manifest.manifest_id.empty() || manifest.manifest_version == 0 ||
        manifest.variants.empty()) {
        return "invalid_adaptive_manifest";
    }
    if (manifest.expires_at_epoch <= now_epoch) return "manifest_expired";
    const ManifestKey key{static_cast<int>(manifest.format),
                          manifest.content_id, manifest.manifest_id};
    const auto it = manifests_.find(key);
    if (it != manifests_.end()) {
        if (manifest.manifest_version <= it->second.manifest.manifest_version) {
            return "older_or_duplicate_manifest_version";
        }
    }
    std::set<VariantKey> seen_variants;
    for (const auto& variant : manifest.variants) {
        if (variant.bitrate_bps == 0 || variant.chunks.empty() ||
            variant.segment_uris.size() != variant.chunks.size()) {
            return "invalid_adaptive_variant";
        }
        if (!seen_variants.insert({variant.bitrate_bps, variant.chunk_version}).second) {
            return "duplicate_variant";
        }
        ContentManifest synthetic;
        synthetic.issuer = manifest.issuer;
        synthetic.content_id = manifest.content_id;
        synthetic.version = manifest.manifest_version;
        synthetic.total_size = variant.total_size;
        synthetic.expires_at_epoch = manifest.expires_at_epoch;
        synthetic.chunks = variant.chunks;
        const auto check = validate_content_manifest(synthetic, now_epoch);
        if (!check.ok()) return "invalid_variant_chunks:" + check.message;
    }
    manifests_[key] = StoredManifest{manifest, fingerprint(manifest)};
    return "ok";
}

AdaptiveStreamDecision AdaptiveStreamCatalog::authorize_chunk(
    const AdaptiveChunkRequest& request,
    const MediaIdentity& identity,
    const MediaAccessRegistry& access,
    std::uint64_t now_epoch) const {
    AdaptiveStreamDecision decision;
    decision.reason_code = "invalid_adaptive_request";
    if (!valid_format(request.format) || request.content_id.empty() ||
        request.manifest_id.empty() || request.manifest_version == 0 ||
        request.bitrate_bps == 0) {
        return decision;
    }
    const ManifestKey key{static_cast<int>(request.format),
                          request.content_id, request.manifest_id};
    const auto mit = manifests_.find(key);
    if (mit == manifests_.end()) {
        decision.reason_code = "unknown_manifest";
        return decision;
    }
    const auto& stored = mit->second.manifest;
    if (request.manifest_version != stored.manifest_version) {
        decision.reason_code = "stale_manifest_version";
        return decision;
    }
    if (stored.expires_at_epoch <= now_epoch) {
        decision.reason_code = "manifest_expired";
        return decision;
    }
    const auto vit = std::find_if(
        stored.variants.begin(), stored.variants.end(),
        [&](const AdaptiveVariant& v) {
            return v.bitrate_bps == request.bitrate_bps &&
                   v.chunk_version == request.chunk_version;
        });
    if (vit == stored.variants.end()) {
        decision.reason_code = "unknown_variant";
        return decision;
    }
    const auto cit = std::find_if(
        vit->chunks.begin(), vit->chunks.end(),
        [&](const ContentChunk& c) { return c.index == request.chunk_index; });
    if (cit == vit->chunks.end()) {
        decision.reason_code = "chunk_out_of_range";
        return decision;
    }

    // Preserve the original MED-007 authorization flow: exact identity/content
    // binding is checked before any variant segment key is released.
    const auto read = access.check_read(identity, request.content_id, now_epoch);
    if (!read.ok()) {
        decision.reason_code = std::string("read_") + access_reason_code(read.decision);
        return decision;
    }
    if (request.allow_swarm_share) {
        const auto share = access.check_share(identity, request.content_id, now_epoch);
        if (!share.ok()) {
            decision.reason_code = std::string("share_") + access_reason_code(share.decision);
            return decision;
        }
    }

    decision.cache_key = adaptive_variant_cache_key(request);
    decision.coalescer_key = ChunkKey{decision.cache_key,
                                      request.manifest_version,
                                      request.chunk_index};
    decision.descriptor = AdaptiveChunkDescriptor{
        cit->offset, cit->length, cit->sha256,
        vit->segment_uris[static_cast<std::size_t>(
            std::distance(vit->chunks.begin(), cit))],
        vit->total_size,
    };
    decision.allowed = true;
    decision.reason_code = "ok";
    return decision;
}

std::size_t AdaptiveStreamCatalog::variant_count() const noexcept {
    std::size_t count = 0;
    for (const auto& [key, stored] : manifests_) {
        count += stored.manifest.variants.size();
    }
    return count;
}

} // namespace falcon::media
