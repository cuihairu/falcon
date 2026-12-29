/**
 * @file chunk_verifier.hpp
 * @brief MED-004 Content 分块校验与播放器/公告交付闸门
 *
 * 校验来源授权、分块边界、长度与 SHA-256 摘要；只有完全通过的分块才允许
 * 进入播放器交付或节点公告。错误块会撤销该分块先前的验证状态。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <falcon/media/content_manifest.hpp>

namespace falcon::media {

enum class ChunkRejectReason {
    Ok,
    InvalidManifest,
    ExpiredManifest,
    UnknownChunk,
    SourceNotAuthorized,
    WrongLength,
    DigestMismatch,
    DigestUnavailable,
    MissingExpectedDigest,
};

struct ChunkVerification {
    ChunkRejectReason reason = ChunkRejectReason::InvalidManifest;
    std::string message;
    std::string expected_sha256;
    std::string observed_sha256;

    bool ok() const { return reason == ChunkRejectReason::Ok; }
};

struct ChunkSubmission {
    std::string content_id;
    ContentVersion version = 0;
    ChunkIndex chunk_index = 0;
    std::uint64_t offset = 0;
    std::string source_id;
    std::vector<unsigned char> bytes;
};

/// 计算数据的小写十六进制 SHA-256；未编译 OpenSSL 支持时返回空串。
std::string sha256_hex(const void* data, std::size_t size);

class ChunkVerifier {
public:
    /// authorized_sources 为可信赖的来源标识集合（如已获准的源站/CDN/节点）。
    explicit ChunkVerifier(std::set<std::string> authorized_sources = {});

    ChunkVerification verify(const ContentManifest& manifest,
                             const ChunkSubmission& submission,
                             std::uint64_t now_epoch) const;

    /// 通过校验才登记为已验证分块；失败则撤销该分块先前的验证状态。
    ChunkVerification submit(const ContentManifest& manifest,
                             const ChunkSubmission& submission,
                             std::uint64_t now_epoch);

    bool is_deliverable_to_player(const std::string& content_id,
                                  ContentVersion version,
                                  ChunkIndex chunk_index,
                                  std::uint64_t now_epoch) const;

    /// 错误或过期块绝不进入公告集合。
    bool may_announce(const std::string& content_id,
                      ContentVersion version,
                      ChunkIndex chunk_index,
                      std::uint64_t now_epoch,
                      bool authorized_to_share) const;

    std::size_t rejection_count() const { return rejections_; }

private:
    struct VerifiedChunk {
        std::string expected_sha256;
        std::uint64_t expires_at_epoch = 0;
    };
    std::string key(const std::string& content_id,
                    ContentVersion version,
                    ChunkIndex chunk_index) const;
    void revoke(const std::string& content_id,
                ContentVersion version,
                ChunkIndex chunk_index);

    std::set<std::string> authorized_sources_;
    std::map<std::string, VerifiedChunk> verified_;
    std::size_t rejections_ = 0;
};

} // namespace falcon::media
