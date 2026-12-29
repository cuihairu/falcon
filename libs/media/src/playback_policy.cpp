#include <falcon/media/playback_policy.hpp>

namespace falcon::media {

PlaybackPriority priority_for_offset(const ContentManifest& manifest,
                                     std::uint64_t request_offset,
                                     std::uint64_t playback_cursor,
                                     std::uint64_t lookahead_bytes) {
    const int current = find_chunk_for_offset(manifest, playback_cursor);
    if (current < 0) return PlaybackPriority::Prefetch;

    const auto& chunk = manifest.chunks[static_cast<std::size_t>(current)];
    const std::uint64_t hole_end = chunk.offset + chunk.length;
    if (request_offset < hole_end) return PlaybackPriority::CurrentHole;
    if (request_offset - hole_end < lookahead_bytes) return PlaybackPriority::Lookahead;
    return PlaybackPriority::Prefetch;
}

ChunkSelection select_chunk_source(const ContentManifest& manifest,
                                   const PlaybackBudget& budget,
                                   std::uint64_t current_offset,
                                   const ChunkAvailability& availability) {
    ChunkSelection selection;
    selection.priority = priority_for_offset(manifest, current_offset, current_offset,
                                             budget.lookahead_bytes);

    if (!validate_content_manifest(manifest, budget.now_epoch).ok() ||
        budget.deadline_ms == 0) {
        selection.rejected_by_policy = true;
        return selection;
    }

    const int index = find_chunk_for_offset(manifest, current_offset);
    if (index < 0) {
        selection.rejected_by_policy = true;
        return selection;
    }
    selection.chunk_index = manifest.chunks[static_cast<std::size_t>(index)].index;

    if (availability.cache_verified) {
        selection.source = ChunkSourceKind::Cache;
        return selection;
    }
    if (budget.allow_origin) {
        selection.source = ChunkSourceKind::Origin;
        return selection;
    }
    if (budget.allow_swarm && availability.swarm_verified_and_authorized) {
        selection.source = ChunkSourceKind::Swarm;
        return selection;
    }

    selection.rejected_by_policy = true;
    return selection;
}

} // namespace falcon::media
