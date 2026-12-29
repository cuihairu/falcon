#include <falcon/media/swarm_source.hpp>

namespace falcon::media {

bool may_announce_chunk(const SwarmChunkAccess& access,
                        const ContentManifest& manifest,
                        std::uint64_t now_epoch) {
    if (!access.authorized_to_announce || !access.locally_verified) return false;
    if (access.expires_at_epoch <= now_epoch) return false;
    if (access.content_id != manifest.content_id || access.version != manifest.version) {
        return false;
    }
    if (!validate_content_manifest(manifest, now_epoch).ok()) return false;
    if (access.chunk_index >= manifest.chunks.size()) return false;

    const auto& chunk = manifest.chunks[access.chunk_index];
    return chunk.index == access.chunk_index && chunk.sha256 == access.sha256;
}

} // namespace falcon::media
