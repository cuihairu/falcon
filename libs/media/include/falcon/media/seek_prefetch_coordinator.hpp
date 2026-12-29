/**
 * @file seek_prefetch_coordinator.hpp
 * @brief MED-011 consecutive seeks, prefetch cancellation and late-callback guard
 *
 * Every seek advances a generation and narrows the active prefetch window.
 * Prefetch tickets are bound to the generation that issued them; completions
 * arriving after a newer seek (or outside the active window) are dropped and
 * never delivered to the player or committed to cache.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace falcon::media {

struct SeekWindow {
    std::uint64_t start_offset = 0;
    std::uint64_t end_offset = 0;  // exclusive
};

struct SeekPlan {
    std::uint64_t generation = 0;
    std::uint64_t target_offset = 0;
    SeekWindow window;
    std::size_t cancelled_prefetches = 0;
    bool accepted = false;
    std::string reason;
};

struct PrefetchTicket {
    std::uint64_t generation = 0;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    bool valid = false;
};

enum class PrefetchDropReason {
    None,
    StaleGeneration,
    OutsideWindow,
    UnknownTicket,
    Cancelled,
};

struct PrefetchCompletion {
    bool accepted = false;
    PrefetchDropReason drop_reason = PrefetchDropReason::None;
    std::uint64_t generation = 0;
    std::uint64_t offset = 0;
    std::size_t bytes = 0;
};

class SeekPrefetchCoordinator {
public:
    explicit SeekPrefetchCoordinator(std::uint64_t total_size,
                                     std::uint64_t prefetch_window_bytes = 65536);

    /// Start a seek; cancels all outstanding prefetches from older generations.
    SeekPlan seek(std::uint64_t offset);

    /// Issue a prefetch ticket for the current generation. Tickets outside the
    /// active window or for a stale generation are rejected.
    PrefetchTicket issue_prefetch(std::uint64_t offset, std::uint64_t length);

    /// Deliver a completed prefetch. Only current-generation, in-window,
    /// still-outstanding tickets are accepted; late callbacks are dropped.
    PrefetchCompletion complete_prefetch(const PrefetchTicket& ticket,
                                         std::size_t bytes);

    /// Cancel all outstanding prefetches and invalidate the current generation.
    std::size_t cancel_all(const std::string& reason);

    std::uint64_t current_generation() const;
    std::uint64_t current_offset() const;
    SeekWindow current_window() const;
    std::size_t active_prefetch_count() const;
    std::size_t seek_count() const;
    std::size_t cancelled_prefetch_count() const;
    std::size_t late_callback_drops() const;
    std::size_t accepted_deliveries() const;
    std::string cancel_reason() const;

private:
    struct ActiveTicket {
        std::uint64_t offset = 0;
        std::uint64_t length = 0;
        bool cancelled = false;
    };

    mutable std::mutex mu_;
    std::uint64_t total_size_ = 0;
    std::uint64_t prefetch_window_bytes_ = 0;
    std::uint64_t generation_ = 0;
    std::uint64_t target_offset_ = 0;
    SeekWindow window_{};
    std::map<std::pair<std::uint64_t, std::uint64_t>, ActiveTicket> active_;
    std::size_t seek_count_ = 0;
    std::size_t cancelled_prefetch_count_ = 0;
    std::size_t late_callback_drops_ = 0;
    std::size_t accepted_deliveries_ = 0;
    std::string cancel_reason_;
};

} // namespace falcon::media
