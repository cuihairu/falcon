/**
 * @file playback_policy.hpp
 * @brief MED-001 Media 播放策略层：基于截止时间与授权的缺块来源裁决
 *
 * 本层只做策略裁决：输入已验证的事实（清单、缓存是否命中、节点是否获准），
 * 输出优先级与允许来源；不直接持有 Stream、Cache 或 Swarm 的实现。
 */
#pragma once

#include <cstdint>

#include <falcon/media/byte_source.hpp>
#include <falcon/media/content_manifest.hpp>

namespace falcon::media {

enum class PlaybackPriority {
    CurrentHole,
    Lookahead,
    Prefetch,
};

enum class ChunkSourceKind {
    Cache,
    Origin,
    Swarm,
    Unavailable,
};

struct PlaybackBudget {
    DeadlineMs deadline_ms = 0;
    std::uint64_t lookahead_bytes = 0;
    bool allow_origin = true;
    bool allow_swarm = false;
    std::uint64_t now_epoch = 0;
};

struct ChunkAvailability {
    bool cache_verified = false;
    bool swarm_verified_and_authorized = false;
};

struct ChunkSelection {
    ChunkSourceKind source = ChunkSourceKind::Unavailable;
    PlaybackPriority priority = PlaybackPriority::CurrentHole;
    ChunkIndex chunk_index = 0;
    bool rejected_by_policy = false;
};

PlaybackPriority priority_for_offset(const ContentManifest& manifest,
                                     std::uint64_t request_offset,
                                     std::uint64_t playback_cursor,
                                     std::uint64_t lookahead_bytes);

/// 严格按「清单有效 → 授权允许 → 缓存 → 源站 → 已验证节点」裁决。
/// 截止时间耗尽或策略不允许时绝不回退到未授权来源。
ChunkSelection select_chunk_source(const ContentManifest& manifest,
                                   const PlaybackBudget& budget,
                                   std::uint64_t current_offset,
                                   const ChunkAvailability& availability);

} // namespace falcon::media
