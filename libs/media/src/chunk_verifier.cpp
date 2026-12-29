#include <falcon/media/chunk_verifier.hpp>

#include <utility>

#if defined(FALCON_MEDIA_OPENSSL)
#include <openssl/sha.h>
#endif

namespace falcon::media {

std::string sha256_hex(const void* data, std::size_t size) {
#if defined(FALCON_MEDIA_OPENSSL)
    unsigned char digest[SHA256_DIGEST_LENGTH] = {};
    if (!SHA256(static_cast<const unsigned char*>(data), size, digest)) return {};
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(SHA256_DIGEST_LENGTH * 2);
    for (unsigned char byte : digest) {
        out.push_back(hex[byte >> 4]);
        out.push_back(hex[byte & 0x0f]);
    }
    return out;
#else
    (void)data;
    (void)size;
    return {};
#endif
}

ChunkVerifier::ChunkVerifier(std::set<std::string> authorized_sources)
    : authorized_sources_(std::move(authorized_sources)) {}

std::string ChunkVerifier::key(const std::string& content_id,
                               ContentVersion version,
                               ChunkIndex chunk_index) const {
    return content_id + "|" + std::to_string(version) + "|" +
           std::to_string(chunk_index);
}

void ChunkVerifier::revoke(const std::string& content_id,
                           ContentVersion version,
                           ChunkIndex chunk_index) {
    verified_.erase(key(content_id, version, chunk_index));
}

ChunkVerification ChunkVerifier::verify(const ContentManifest& manifest,
                                        const ChunkSubmission& submission,
                                        std::uint64_t now_epoch) const {
    ChunkVerification result;
    const auto manifest_check = validate_content_manifest(manifest, now_epoch);
    if (!manifest_check.ok()) {
        result.reason = manifest_check.error == ManifestError::ExpiredVersion
                            ? ChunkRejectReason::ExpiredManifest
                            : ChunkRejectReason::InvalidManifest;
        result.message = manifest_check.message;
        return result;
    }
    if (manifest.content_id != submission.content_id ||
        manifest.version != submission.version) {
        result.reason = ChunkRejectReason::InvalidManifest;
        result.message = "submission does not match manifest identity/version";
        return result;
    }
    if (submission.source_id.empty() ||
        authorized_sources_.count(submission.source_id) == 0) {
        result.reason = ChunkRejectReason::SourceNotAuthorized;
        result.message = "chunk source is not authorized";
        return result;
    }
    if (submission.chunk_index >= manifest.chunks.size()) {
        result.reason = ChunkRejectReason::UnknownChunk;
        result.message = "chunk index outside manifest";
        return result;
    }

    const auto& chunk = manifest.chunks[submission.chunk_index];
    result.expected_sha256 = chunk.sha256;
    if (chunk.index != submission.chunk_index || submission.offset != chunk.offset ||
        submission.bytes.size() != chunk.length) {
        result.reason = ChunkRejectReason::WrongLength;
        result.message = "chunk offset or byte length does not match manifest";
        return result;
    }
    if (chunk.sha256.empty()) {
        result.reason = ChunkRejectReason::MissingExpectedDigest;
        result.message = "manifest chunk has no expected digest";
        return result;
    }

    result.observed_sha256 = sha256_hex(submission.bytes.data(), submission.bytes.size());
    if (result.observed_sha256.empty()) {
        result.reason = ChunkRejectReason::DigestUnavailable;
        result.message = "SHA-256 implementation unavailable in this build";
        return result;
    }
    if (result.observed_sha256 != chunk.sha256) {
        result.reason = ChunkRejectReason::DigestMismatch;
        result.message = "chunk digest mismatch";
        return result;
    }

    result.reason = ChunkRejectReason::Ok;
    result.message = "verified";
    return result;
}

ChunkVerification ChunkVerifier::submit(const ContentManifest& manifest,
                                        const ChunkSubmission& submission,
                                        std::uint64_t now_epoch) {
    const auto result = verify(manifest, submission, now_epoch);
    const auto k = key(submission.content_id, submission.version, submission.chunk_index);
    if (!result.ok()) {
        ++rejections_;
        verified_.erase(k);
        return result;
    }
    verified_[k] = VerifiedChunk{result.expected_sha256, manifest.expires_at_epoch};
    return result;
}

bool ChunkVerifier::is_deliverable_to_player(const std::string& content_id,
                                             ContentVersion version,
                                             ChunkIndex chunk_index,
                                             std::uint64_t now_epoch) const {
    const auto it = verified_.find(key(content_id, version, chunk_index));
    return it != verified_.end() && it->second.expires_at_epoch > now_epoch;
}

bool ChunkVerifier::may_announce(const std::string& content_id,
                                 ContentVersion version,
                                 ChunkIndex chunk_index,
                                 std::uint64_t now_epoch,
                                 bool authorized_to_share) const {
    return authorized_to_share &&
           is_deliverable_to_player(content_id, version, chunk_index, now_epoch);
}

} // namespace falcon::media
