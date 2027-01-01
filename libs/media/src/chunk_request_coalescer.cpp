/**
 * @file chunk_request_coalescer.cpp
 * @brief MED-013 playback/download chunk demand coalescing
 */

#include <falcon/media/chunk_request_coalescer.hpp>

#include <utility>

namespace falcon {

const char* chunk_requestor_name(ChunkRequestor requestor) noexcept {
    switch (requestor) {
        case ChunkRequestor::Playback: return "playback";
        case ChunkRequestor::Download: return "download";
    }
    return "unknown";
}

ChunkRequestCoalescer::ChunkRequestCoalescer(FetchFn fetch)
    : fetch_(std::move(fetch)) {}

ChunkFetchOutcome ChunkRequestCoalescer::fetch(const ChunkKey& key,
                                               ChunkRequestor requestor) {
    std::shared_ptr<InFlight> entry;
    bool leader = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        participants_[key].push_back(requestor);
        const auto in_flight = in_flight_.find(key);
        if (in_flight != in_flight_.end()) {
            entry = in_flight->second;
            ++entry->waiters;
            ++coalesced_waiters_;
        } else {
            const auto cached = completed_.find(key);
            if (cached != completed_.end()) {
                ++cache_hits_;
                return cached->second;
            }
            entry = std::make_shared<InFlight>();
            in_flight_.emplace(key, entry);
            ++upstream_total_;
            ++upstream_by_key_[key];
            leader = true;
        }
    }
    if (!leader) {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [&] { return entry->done; });
        return entry->outcome;
    }

    ChunkFetchOutcome produced;
    if (!fetch_) {
        produced = ChunkFetchOutcome{false, {}, "missing_fetcher"};
    } else {
        try {
            produced = fetch_(key);
        } catch (const std::exception& error) {
            // A throwing fetcher must still complete the in-flight entry or
            // every waiter blocks forever on entry->done.
            produced = ChunkFetchOutcome{false, {}, error.what()};
        } catch (...) {
            produced = ChunkFetchOutcome{false, {}, "fetcher_threw"};
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto current = in_flight_.find(key);
    if (current == in_flight_.end() || current->second != entry) {
        return ChunkFetchOutcome{false, {}, "cancelled"};
    }
    if (!entry->cancelled) {
        entry->outcome = std::move(produced);
        if (entry->outcome.success && max_cached_results_ > 0) {
            if (completed_.size() >= max_cached_results_ &&
                completed_.find(key) == completed_.end()) {
                completed_.erase(completed_.begin());
            }
            completed_[key] = entry->outcome;
        }
    } else {
        entry->outcome = ChunkFetchOutcome{false, {}, "cancelled"};
    }
    entry->done = true;
    in_flight_.erase(current);
    cv_.notify_all();
    return entry->outcome;
}

void ChunkRequestCoalescer::cancel(const ChunkKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = in_flight_.find(key);
    if (it == in_flight_.end()) return;
    it->second->cancelled = true;
    it->second->done = true;
    it->second->outcome = ChunkFetchOutcome{false, {}, "cancelled"};
    in_flight_.erase(it);
    cv_.notify_all();
}

void ChunkRequestCoalescer::invalidate(const ChunkKey& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    completed_.erase(key);
}

void ChunkRequestCoalescer::set_max_cached_results(std::size_t limit) {
    std::lock_guard<std::mutex> lock(mutex_);
    max_cached_results_ = limit;
    while (completed_.size() > max_cached_results_) {
        completed_.erase(completed_.begin());
    }
}

std::size_t ChunkRequestCoalescer::upstream_request_count(
    const ChunkKey& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = upstream_by_key_.find(key);
    return (it == upstream_by_key_.end()) ? 0u : it->second;
}

std::size_t ChunkRequestCoalescer::in_flight_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return in_flight_.size();
}

std::size_t ChunkRequestCoalescer::cached_result_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return completed_.size();
}

std::vector<ChunkRequestor> ChunkRequestCoalescer::participants(
    const ChunkKey& key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = participants_.find(key);
    return (it == participants_.end()) ? std::vector<ChunkRequestor>{}
                                       : it->second;
}

} // namespace falcon
