#include <falcon/media/content_manifest.hpp>

#include <algorithm>

namespace falcon::media {

ManifestValidation validate_content_manifest(const ContentManifest& manifest,
                                              std::uint64_t now_epoch) {
    if (manifest.issuer.empty() || manifest.content_id.empty()) {
        return {ManifestError::MissingIdentity, "issuer and content_id are required"};
    }
    if (manifest.total_size == 0) {
        return {ManifestError::InvalidTotalSize, "total_size must be positive"};
    }
    if (manifest.expires_at_epoch <= now_epoch) {
        return {ManifestError::ExpiredVersion, "manifest version has expired"};
    }
    if (manifest.chunks.empty()) {
        return {ManifestError::EmptyChunks, "manifest has no chunks"};
    }

    std::uint64_t expected_offset = 0;
    for (const auto& chunk : manifest.chunks) {
        if (chunk.length == 0 || chunk.offset != expected_offset) {
            if (chunk.offset < expected_offset) {
                return {ManifestError::Overlap, "chunk overlaps or is out of order"};
            }
            if (chunk.offset > expected_offset) {
                return {ManifestError::Gap, "chunk range has a gap"};
            }
            return {ManifestError::OutOfBounds, "empty chunk range"};
        }
        if (chunk.length > manifest.total_size - chunk.offset) {
            return {ManifestError::OutOfBounds, "chunk exceeds total_size"};
        }
        if (chunk.sha256.empty()) {
            return {ManifestError::EmptyDigest, "chunk digest is required"};
        }
        expected_offset = chunk.offset + chunk.length;
    }
    if (expected_offset != manifest.total_size) {
        return {ManifestError::Gap, "chunks do not cover total_size"};
    }

    for (std::size_t i = 0; i < manifest.chunks.size(); ++i) {
        for (std::size_t j = i + 1; j < manifest.chunks.size(); ++j) {
            if (manifest.chunks[i].index == manifest.chunks[j].index) {
                return {ManifestError::DuplicateIndex, "duplicate chunk index"};
            }
        }
    }
    return {};
}

int find_chunk_for_offset(const ContentManifest& manifest, std::uint64_t offset) {
    const auto it = std::find_if(manifest.chunks.begin(), manifest.chunks.end(),
        [offset](const ContentChunk& chunk) {
            return offset >= chunk.offset &&
                   offset - chunk.offset < chunk.length;
        });
    if (it == manifest.chunks.end()) return -1;
    return static_cast<int>(it - manifest.chunks.begin());
}

} // namespace falcon::media
