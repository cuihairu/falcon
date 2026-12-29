/**
 * @file content_manifest.hpp
 * @brief MED-001 Content 清单层：版本化分块边界与摘要的独立校验
 *
 * 本层只描述「内容版本与分块事实」，不依赖 Stream、Cache、播放策略或 Swarm。
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace falcon::media {

using ContentVersion = std::uint64_t;
using ChunkIndex = std::uint32_t;

struct ContentChunk {
    ChunkIndex index = 0;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::string sha256;
};

struct ContentManifest {
    std::string issuer;
    std::string content_id;
    ContentVersion version = 0;
    std::uint64_t total_size = 0;
    std::uint64_t expires_at_epoch = 0;
    std::vector<ContentChunk> chunks;
};

enum class ManifestError {
    Ok,
    MissingIdentity,
    InvalidTotalSize,
    ExpiredVersion,
    EmptyChunks,
    DuplicateIndex,
    OutOfBounds,
    Gap,
    Overlap,
    EmptyDigest,
};

struct ManifestValidation {
    ManifestError error = ManifestError::Ok;
    std::string message;

    bool ok() const { return error == ManifestError::Ok; }
};

/// 校验清单自洽性：身份、有效期、分块顺序/连续/无重叠/摘要完整且落在 total_size 内。
ManifestValidation validate_content_manifest(const ContentManifest& manifest,
                                              std::uint64_t now_epoch);

/// 按字节偏移定位所属分块；返回 -1 表示偏移超出清单范围。
int find_chunk_for_offset(const ContentManifest& manifest, std::uint64_t offset);

} // namespace falcon::media
