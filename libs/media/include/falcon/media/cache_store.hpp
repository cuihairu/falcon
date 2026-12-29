/**
 * @file cache_store.hpp
 * @brief MED-001 Cache 存储层：已验证分块的存储与引用保护
 *
 * 本层只描述「已验证字节的存储」，不接受播放策略或 Swarm 公告语义。
 */
#pragma once

#include <cstdint>
#include <string>

#include <falcon/media/content_manifest.hpp>

namespace falcon::media {

struct CacheChunkKey {
    std::string content_id;
    ContentVersion version = 0;
    ChunkIndex chunk_index = 0;
};

struct CacheChunkRecord {
    CacheChunkKey key;
    std::uint64_t length = 0;
    std::string sha256;
    bool pinned = false;
};

/// Cache 存储只接受经过 Content 清单验证的分块，不感知播放器或节点来源。
class IByteCacheStore {
public:
    virtual ~IByteCacheStore() = default;
    virtual bool has_verified_chunk(const CacheChunkKey& key,
                                    const std::string& expected_sha256) const = 0;
    virtual bool store_verified_chunk(const CacheChunkRecord& record) = 0;
    virtual bool pin_chunk(const CacheChunkKey& key) = 0;
    virtual bool unpin_chunk(const CacheChunkKey& key) = 0;
};

inline bool same_cache_key(const CacheChunkKey& lhs, const CacheChunkKey& rhs) {
    return lhs.content_id == rhs.content_id && lhs.version == rhs.version &&
           lhs.chunk_index == rhs.chunk_index;
}

} // namespace falcon::media
