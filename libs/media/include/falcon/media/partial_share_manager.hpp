/**
 * @file partial_share_manager.hpp
 * @brief MED-009 share only verified, authorized partial ranges and retract on eviction
 *
 * The manager is the announcement gate for partial content: a chunk may be
 * announced only when it is individually verified (ChunkVerifier), explicitly
 * authorized for swarm sharing (MediaAccessRegistry), within an unexpired
 * content manifest, and allowed by the partial-range policy. Whenever a range
 * is evicted, expires, loses verification, or loses share authorization, its
 * announcement is retracted through the injected MediaSwarmClient.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <falcon/media/chunk_verifier.hpp>
#include <falcon/media/media_access_policy.hpp>
#include <falcon/media/media_swarm_client.hpp>

namespace falcon::media {

struct PartialShareConfig {
    bool allow_partial_ranges = true;
    std::size_t max_announced_chunks = 64;  // 0 = unlimited
};

enum class PartialShareReject {
    Ok,
    InvalidManifest,
    ExpiredManifest,
    ChunkOutOfRange,
    PartialRangesDisabled,
    NotVerified,
    ShareNotAuthorized,
    AlreadyAnnounced,
    CapacityExhausted,
    AnnounceRpcFailed,
};

struct PartialShareDecision {
    PartialShareReject reason = PartialShareReject::InvalidManifest;
    std::string message;
    int rpc_code = 0;

    bool ok() const { return reason == PartialShareReject::Ok; }
};

struct AnnouncedRange {
    std::string content_id;
    ContentVersion version = 0;
    ChunkIndex chunk_index = 0;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::string sha256;
    std::uint64_t expires_at_epoch = 0;
    std::uint64_t sequence = 0;
};

class PartialShareManager {
public:
    PartialShareManager(MediaSwarmClient& client,
                        PartialShareConfig config = {});

    /// Announce one verified chunk range. On RPC success, records the active
    /// announcement; otherwise no announcement state is created.
    PartialShareDecision announce_range(const ContentManifest& manifest,
                                        ChunkIndex chunk_index,
                                        const MediaIdentity& identity,
                                        const ChunkVerifier& verifier,
                                        const MediaAccessRegistry& access,
                                        std::uint64_t now_epoch);

    /// Retract a specific active range (e.g. cache eviction). Returns false
    /// if the range was not active or the retraction RPC failed.
    bool retract_range(const std::string& content_id,
                       ContentVersion version,
                       ChunkIndex chunk_index);

    /// Retract all active ranges that expired, lost verification, or lost
    /// share authorization. Returns the number successfully retracted.
    std::size_t sweep_expired_or_revoked(std::uint64_t now_epoch,
                                         const ChunkVerifier& verifier,
                                         const MediaAccessRegistry& access,
                                         const MediaIdentity& identity);

    /// Evict the oldest announced range(s) and retract their announcements.
    /// Returns the number successfully retracted.
    std::size_t evict_oldest(std::size_t count = 1);

    std::vector<AnnouncedRange> active_ranges() const;
    std::size_t retracted_count() const { return retracted_count_; }
    std::size_t denial_count() const { return denial_count_; }
    std::size_t retraction_failure_count() const {
        return retraction_failure_count_;
    }

private:
    struct Entry {
        AnnouncedRange range;
        bool retract_failed = false;
    };
    static std::string key(const std::string& content_id,
                           ContentVersion version,
                           ChunkIndex chunk_index);
    bool retract_entry(const std::string& entry_key);

    MediaSwarmClient& client_;
    PartialShareConfig config_;
    std::vector<Entry> active_;
    std::uint64_t next_sequence_ = 1;
    std::size_t retracted_count_ = 0;
    std::size_t denial_count_ = 0;
    std::size_t retraction_failure_count_ = 0;
};

} // namespace falcon::media
