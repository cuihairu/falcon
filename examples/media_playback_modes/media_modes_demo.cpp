/**
 * @file media_modes_demo.cpp
 * @brief MED-024 independent video/music integration example
 *
 * Compares three playback delivery modes on deterministic synthetic media:
 *   direct  - every playback pass reads from the origin byte source
 *   cache   - verified chunks are committed once and reused on replay
 *   swarm   - app-scoped peer announcements plus coalesced playback/download
 *
 * No network, Qt, daemon or on-disk media assets are required. Results are
 * emitted as deterministic JSON on stdout for verification scripts.
 */
#include <falcon/media/byte_source.hpp>
#include <falcon/media/chunk_request_coalescer.hpp>
#include <falcon/media/chunk_verifier.hpp>
#include <falcon/media/content_manifest.hpp>
#include <falcon/media/media_access_policy.hpp>
#include <falcon/media/media_quota_manager.hpp>
#include <falcon/media/playback_telemetry.hpp>
#include <falcon/media/private_swarm_isolation.hpp>

#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace falcon;
using namespace falcon::media;

struct ProfileSpec {
    std::string name;
    std::string content_id;
    std::string digest_hex;
    std::uint32_t chunk_count;
    std::uint64_t chunk_size;
};

std::vector<std::uint8_t> make_payload(const ProfileSpec& spec) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(static_cast<std::size_t>(spec.chunk_count) * spec.chunk_size);
    for (std::uint32_t i = 0; i < spec.chunk_count; ++i) {
        for (std::uint64_t j = 0; j < spec.chunk_size; ++j) {
            bytes.push_back(static_cast<std::uint8_t>(
                (i * 37 + j * 13 + spec.name.size()) & 0xff));
        }
    }
    return bytes;
}

ContentManifest make_manifest(const ProfileSpec& spec,
                              const std::vector<std::uint8_t>& payload) {
    ContentManifest manifest;
    manifest.issuer = "med024-example";
    manifest.content_id = spec.content_id;
    manifest.version = 1;
    manifest.total_size = payload.size();
    manifest.expires_at_epoch = 9000;
    for (std::uint32_t i = 0; i < spec.chunk_count; ++i) {
        ContentChunk chunk;
        chunk.index = i;
        chunk.offset = static_cast<std::uint64_t>(i) * spec.chunk_size;
        chunk.length = spec.chunk_size;
        const std::vector<std::uint8_t> slice(
            payload.begin() + static_cast<std::ptrdiff_t>(chunk.offset),
            payload.begin() + static_cast<std::ptrdiff_t>(chunk.offset + chunk.length));
        chunk.sha256 = sha256_hex(slice.data(), slice.size());
        manifest.chunks.push_back(chunk);
    }
    return manifest;
}

class SyntheticOrigin final : public IByteSource {
public:
    explicit SyntheticOrigin(std::vector<std::uint8_t> bytes)
        : bytes_(std::move(bytes)) {}

    ByteReadResult read_at(const ByteReadRequest& request, void* destination,
                           std::size_t capacity) override {
        if (!is_valid_read_request(request, destination, capacity)) {
            return {ByteReadStatus::Unavailable, 0, 1};
        }
        if (request.offset >= bytes_.size()) {
            return {ByteReadStatus::Eof, 0, 1};
        }
        const auto available = static_cast<std::uint64_t>(bytes_.size()) - request.offset;
        const auto count = static_cast<std::size_t>(
            request.max_bytes < available ? request.max_bytes : available);
        std::copy_n(bytes_.begin() + static_cast<std::ptrdiff_t>(request.offset),
                    count, static_cast<std::uint8_t*>(destination));
        ++upstream_requests_;
        upstream_bytes_ += count;
        return {ByteReadStatus::Ok, count, 1};
    }
    void cancel_pending_reads(std::uint64_t) override {}
    bool supports_random_access() const override { return true; }

    std::size_t upstream_requests_ = 0;
    std::uint64_t upstream_bytes_ = 0;

private:
    std::vector<std::uint8_t> bytes_;
};

struct ModeResult {
    std::string mode;
    std::size_t upstream_requests = 0;
    std::uint64_t upstream_bytes = 0;
    std::uint64_t cache_hit_bytes = 0;
    std::uint64_t swarm_bytes = 0;
    std::size_t coalesced_waiters = 0;
    std::size_t cross_app_denials = 0;
    std::uint64_t quota_used_bytes = 0;
};

std::vector<std::uint8_t> read_chunk(SyntheticOrigin& origin,
                                     const ContentChunk& chunk) {
    std::vector<std::uint8_t> out(static_cast<std::size_t>(chunk.length));
    const auto result = origin.read_at(
        ByteReadRequest{chunk.offset, chunk.length, 0, 1, 1}, out.data(),
        out.size());
    if (result.status != ByteReadStatus::Ok || result.bytes_read != chunk.length) {
        return {};
    }
    return out;
}

ModeResult run_direct(const ContentManifest& manifest,
                      SyntheticOrigin& origin, int passes) {
    ModeResult result{"direct", 0, 0, 0, 0, 0, 0, 0};
    for (int pass = 0; pass < passes; ++pass) {
        for (const auto& chunk : manifest.chunks) {
            auto bytes = read_chunk(origin, chunk);
            if (bytes.size() != chunk.length) {
                std::cerr << "MED-024 direct read failed\n";
                std::exit(2);
            }
        }
    }
    result.upstream_requests = origin.upstream_requests_;
    result.upstream_bytes = origin.upstream_bytes_;
    return result;
}

ModeResult run_cache(const ProfileSpec& spec, const ContentManifest& manifest,
                     SyntheticOrigin& origin, int passes) {
    ModeResult result{"cache", 0, 0, 0, 0, 0, 0, 0};
    MediaQuotaManager quota(manifest.total_size);
    std::map<std::uint32_t, std::vector<std::uint8_t>> verified;
    ChunkVerifier verifier({"origin"});
    for (int pass = 0; pass < passes; ++pass) {
        for (const auto& chunk : manifest.chunks) {
            const auto it = verified.find(chunk.index);
            if (it != verified.end()) {
                result.cache_hit_bytes += chunk.length;
                continue;
            }
            const std::string owner =
                spec.content_id + "#" + std::to_string(chunk.index);
            const auto reservation = quota.reserve(owner, chunk.length);
            if (!reservation.granted) {
                std::cerr << "MED-024 cache reservation failed\n";
                std::exit(2);
            }
            auto bytes = read_chunk(origin, chunk);
            const auto check = verifier.submit(
                manifest,
                ChunkSubmission{manifest.content_id, manifest.version,
                                chunk.index, chunk.offset, "origin", bytes},
                100);
            if (!check.ok()) {
                std::cerr << "MED-024 cache verify failed: " << check.message << "\n";
                std::exit(2);
            }
            verified[chunk.index] = std::move(bytes);
        }
    }
    result.upstream_requests = origin.upstream_requests_;
    result.upstream_bytes = origin.upstream_bytes_;
    result.quota_used_bytes = quota.used_bytes();
    return result;
}

ModeResult run_swarm(const ProfileSpec& spec, const ContentManifest& manifest,
                     SyntheticOrigin& origin) {
    ModeResult result{"swarm", 0, 0, 0, 0, 0, 0, 0};
    MediaAccessRegistry access;
    MediaGrant share_grant;
    share_grant.content_id = manifest.content_id;
    share_grant.may_read = true;
    share_grant.may_share_to_swarm = true;
    share_grant.expires_at_epoch = 9000;
    access.grant({"tenant-a", "media-app", "media-app"}, share_grant);
    MediaGrant other_grant = share_grant;
    access.grant({"tenant-a", "other-app", "other-app"}, other_grant);

    PrivateSwarmIsolationGate swarm(
        access, [&](const std::string& cid, ContentVersion version) {
            return (cid == manifest.content_id && version == manifest.version)
                       ? &manifest
                       : nullptr;
        });
    for (const auto& chunk : manifest.chunks) {
        SwarmChunkAccess sc;
        sc.content_id = manifest.content_id;
        sc.version = manifest.version;
        sc.chunk_index = chunk.index;
        sc.sha256 = chunk.sha256;
        sc.authorized_to_announce = true;
        sc.locally_verified = true;
        sc.expires_at_epoch = 9000;
        const auto reason = swarm.announce(
            {"tenant-a", "media-app", "swarm-a"},
            "node-" + std::to_string(chunk.index % 2), spec.digest_hex, sc, 100);
        if (reason != "ok") {
            std::cerr << "MED-024 swarm announce failed: " << reason << "\n";
            std::exit(2);
        }
    }
    // Cross-app lookup with the exact same digest must never see app-a sources.
    if (swarm.resolve({"tenant-a", "other-app", "swarm-a"},
                      {spec.digest_hex, manifest.chunks.front().sha256,
                       manifest.version, 0},
                      100).allowed) {
        std::cerr << "MED-024 cross-app isolation violated\n";
        std::exit(2);
    }
    result.cross_app_denials = 1;

    ChunkRequestCoalescer coalescer([&](const ChunkKey& key) {
        const auto index = static_cast<std::uint32_t>(key.chunk_index);
        const auto& chunk = manifest.chunks[index];
        auto bytes = read_chunk(origin, chunk);
        return ChunkFetchOutcome{!bytes.empty(), bytes, ""};
    });
    for (const auto& chunk : manifest.chunks) {
        const auto decision = swarm.resolve(
            {"tenant-a", "media-app", "swarm-a"},
            {spec.digest_hex, chunk.sha256, manifest.version, chunk.index}, 100);
        if (!decision.allowed) {
            std::cerr << "MED-024 swarm resolve failed: " << decision.reason_code << "\n";
            std::exit(2);
        }
        const ChunkKey key{decision.isolation_key, manifest.version, chunk.index};
        const auto playback = coalescer.fetch(key, ChunkRequestor::Playback);
        const auto download = coalescer.fetch(key, ChunkRequestor::Download);
        if (!playback.success || !download.success) {
            std::cerr << "MED-024 swarm coalesced fetch failed\n";
            std::exit(2);
        }
        result.swarm_bytes += playback.bytes.size();
    }
    result.upstream_requests = origin.upstream_requests_;
    result.upstream_bytes = origin.upstream_bytes_;
    result.coalesced_waiters = coalescer.coalesced_waiter_count() +
                               coalescer.cache_hit_count();
    return result;
}

void emit_profile(const ProfileSpec& spec) {
    const auto payload = make_payload(spec);
    const auto manifest = make_manifest(spec, payload);
    const auto check = validate_content_manifest(manifest, 100);
    if (!check.ok()) {
        std::cerr << "MED-024 invalid synthetic manifest: " << check.message << "\n";
        std::exit(2);
    }
    std::cout << "{\"profile\":\"" << spec.name
              << "\",\"total_bytes\":" << manifest.total_size
              << ",\"chunk_count\":" << manifest.chunks.size() << ",\"modes\":[";
    bool first = true;
    auto print_mode = [&](const ModeResult& m) {
        if (!first) std::cout << ',';
        first = false;
        std::cout << "{\"mode\":\"" << m.mode
                  << "\",\"upstream_requests\":" << m.upstream_requests
                  << ",\"upstream_bytes\":" << m.upstream_bytes
                  << ",\"cache_hit_bytes\":" << m.cache_hit_bytes
                  << ",\"swarm_bytes\":" << m.swarm_bytes
                  << ",\"coalesced_waiters\":" << m.coalesced_waiters
                  << ",\"cross_app_denials\":" << m.cross_app_denials
                  << ",\"quota_used_bytes\":" << m.quota_used_bytes << '}';
    };
    {
        SyntheticOrigin origin(payload);
        print_mode(run_direct(manifest, origin, 2));
    }
    {
        SyntheticOrigin origin(payload);
        print_mode(run_cache(spec, manifest, origin, 2));
    }
    {
        SyntheticOrigin origin(payload);
        print_mode(run_swarm(spec, manifest, origin));
    }
    std::cout << "]}\n";
}

} // namespace

int main(int argc, char** argv) {
    std::string profile = "all";
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--profile" && i + 1 < argc) {
            profile = argv[++i];
        }
    }
    const std::vector<ProfileSpec> specs = {
        {"video", "med024-video", std::string(64, 'v'), 8, 4096},
        {"music", "med024-music", std::string(64, 'm'), 4, 2048},
    };
    std::cout << "[";
    bool first = true;
    for (const auto& spec : specs) {
        if (profile != "all" && profile != spec.name) continue;
        if (!first) std::cout << ',';
        first = false;
        emit_profile(spec);
    }
    std::cout << "]\n";
    return 0;
}
