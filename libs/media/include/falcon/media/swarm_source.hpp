/**
 * @file swarm_source.hpp
 * @brief MED-001 Swarm 来源层：可信分块公告与取块授权边界
 *
 * 本层只描述「节点来源的授权与公告资格」，不依赖 Stream 读取、Cache 存储
 * 实现或 Media 播放策略。
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <falcon/media/content_manifest.hpp>

namespace falcon::media {

struct SwarmChunkAccess {
    std::string content_id;
    ContentVersion version = 0;
    ChunkIndex chunk_index = 0;
    std::string sha256;
    bool authorized_to_announce = false;
    bool locally_verified = false;
    std::uint64_t expires_at_epoch = 0;
};

/// 只有「已验证 + 已授权 + 未过期 + 与清单摘要一致」的区间才允许公告。
bool may_announce_chunk(const SwarmChunkAccess& access,
                        const ContentManifest& manifest,
                        std::uint64_t now_epoch);

/// 提供端只处理明确授权的已验证分块请求；不携带凭据或签名 URL。
class ISwarmChunkSource {
public:
    virtual ~ISwarmChunkSource() = default;
    virtual bool is_chunk_authorized(const SwarmChunkAccess& access,
                                     std::uint64_t now_epoch) const = 0;
    virtual std::vector<ChunkIndex> authorized_chunks(const std::string& content_id,
                                                      ContentVersion version) const = 0;
};

} // namespace falcon::media
