/**
 * @file chunk_request_coalescer.hpp
 * @brief MED-013 coalesce playback and download requests for the same chunk
 *
 * Guarantees that concurrent or overlapping playback and download requests for
 * an identical (content, version, chunk) key trigger exactly one upstream
 * fetch; all waiters receive the same bytes or the same failure. Cancelling the
 * in-flight leader aborts the shared request so a later fetch can retry.
 */
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <falcon/media/content_manifest.hpp>

namespace falcon {

enum class ChunkRequestor : std::uint8_t {
    Playback,
    Download,
};

struct ChunkKey {
    std::string content_id;
    std::uint64_t content_version = 0;
    std::uint32_t chunk_index = 0;

    bool operator<(const ChunkKey& other) const {
        if (content_id != other.content_id) return content_id < other.content_id;
        if (content_version != other.content_version) {
            return content_version < other.content_version;
        }
        return chunk_index < other.chunk_index;
    }
    bool operator==(const ChunkKey& other) const {
        return content_id == other.content_id &&
               content_version == other.content_version &&
               chunk_index == other.chunk_index;
    }
    bool operator!=(const ChunkKey& other) const {
        return !(*this == other);
    }
};

struct ChunkFetchOutcome {
    bool success = false;
    std::vector<std::uint8_t> bytes;
    std::string error;
};

class ChunkRequestCoalescer {
public:
    using FetchFn = std::function<ChunkFetchOutcome(const ChunkKey&)>;

    explicit ChunkRequestCoalescer(FetchFn fetch);

    /// Coalesced fetch; blocks until the single upstream request completes.
    ChunkFetchOutcome fetch(const ChunkKey& key, ChunkRequestor requestor);

    /// Abort the current in-flight upstream request for `key` (if any).
    void cancel(const ChunkKey& key);

    /// Drop a cached successful result so a later demand refetches upstream.
    void invalidate(const ChunkKey& key);
    void set_max_cached_results(std::size_t limit);

    [[nodiscard]] std::size_t upstream_request_count(
        const ChunkKey& key) const;
    [[nodiscard]] std::size_t upstream_request_count() const noexcept {
        return upstream_total_;
    }
    [[nodiscard]] std::size_t coalesced_waiter_count() const noexcept {
        return coalesced_waiters_;
    }
    [[nodiscard]] std::size_t cache_hit_count() const noexcept {
        return cache_hits_;
    }
    [[nodiscard]] std::size_t in_flight_count() const;
    [[nodiscard]] std::size_t cached_result_count() const;
    [[nodiscard]] std::vector<ChunkRequestor> participants(
        const ChunkKey& key) const;

private:
    struct InFlight {
        bool done = false;
        bool cancelled = false;
        std::size_t waiters = 0;
        ChunkFetchOutcome outcome;
    };

    FetchFn fetch_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::map<ChunkKey, std::shared_ptr<InFlight>> in_flight_;
    std::map<ChunkKey, std::size_t> upstream_by_key_;
    std::map<ChunkKey, std::vector<ChunkRequestor>> participants_;
    std::map<ChunkKey, ChunkFetchOutcome> completed_;
    std::size_t max_cached_results_ = 64;
    std::size_t upstream_total_ = 0;
    std::atomic<std::size_t> coalesced_waiters_{0};
    std::size_t cache_hits_ = 0;
};

const char* chunk_requestor_name(ChunkRequestor requestor) noexcept;

} // namespace falcon
