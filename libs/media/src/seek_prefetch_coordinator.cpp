/**
 * @file seek_prefetch_coordinator.cpp
 * @brief MED-011 seek generation and late-callback drop implementation
 */

#include <falcon/media/seek_prefetch_coordinator.hpp>

#include <algorithm>

namespace falcon::media {

SeekPrefetchCoordinator::SeekPrefetchCoordinator(
    std::uint64_t total_size, std::uint64_t prefetch_window_bytes)
    : total_size_(total_size),
      prefetch_window_bytes_(prefetch_window_bytes) {}

SeekPlan SeekPrefetchCoordinator::seek(std::uint64_t offset) {
    std::lock_guard<std::mutex> lock(mu_);
    SeekPlan plan;
    if (offset > total_size_) {
        plan.accepted = false;
        plan.reason = "seek offset exceeds total size";
        return plan;
    }
    if (generation_ != 0 && offset == target_offset_ && cancel_reason_.empty()) {
        // Idempotent seek to the same offset: keep generation and tickets.
        plan.accepted = true;
        plan.generation = generation_;
        plan.target_offset = target_offset_;
        plan.window = window_;
        return plan;
    }

    plan.cancelled_prefetches = active_.size();
    cancelled_prefetch_count_ += active_.size();
    active_.clear();
    cancel_reason_.clear();

    ++generation_;
    ++seek_count_;
    target_offset_ = offset;
    const std::uint64_t remaining =
        (offset <= total_size_) ? (total_size_ - offset) : 0;
    const std::uint64_t span = std::min(prefetch_window_bytes_, remaining);
    window_.start_offset = offset;
    window_.end_offset = offset + span;

    plan.accepted = true;
    plan.generation = generation_;
    plan.target_offset = offset;
    plan.window = window_;
    return plan;
}

PrefetchTicket SeekPrefetchCoordinator::issue_prefetch(std::uint64_t offset,
                                                       std::uint64_t length) {
    std::lock_guard<std::mutex> lock(mu_);
    PrefetchTicket ticket;
    if (generation_ == 0 || !cancel_reason_.empty()) {
        ticket.valid = false;
        return ticket;
    }
    if (length == 0 || offset < window_.start_offset ||
        offset >= window_.end_offset ||
        length > window_.end_offset - offset) {
        ticket.valid = false;
        return ticket;
    }
    const auto key = std::make_pair(generation_, offset);
    if (active_.find(key) != active_.end()) {
        ticket.valid = false;
        return ticket;
    }
    ActiveTicket entry;
    entry.offset = offset;
    entry.length = length;
    active_[key] = entry;
    ticket.generation = generation_;
    ticket.offset = offset;
    ticket.length = length;
    ticket.valid = true;
    return ticket;
}

PrefetchCompletion SeekPrefetchCoordinator::complete_prefetch(
    const PrefetchTicket& ticket, std::size_t bytes) {
    std::lock_guard<std::mutex> lock(mu_);
    PrefetchCompletion completion;
    completion.generation = ticket.generation;
    completion.offset = ticket.offset;
    completion.bytes = bytes;

    if (!ticket.valid) {
        ++late_callback_drops_;
        completion.drop_reason = PrefetchDropReason::UnknownTicket;
        return completion;
    }
    if (ticket.generation != generation_ || !cancel_reason_.empty()) {
        ++late_callback_drops_;
        completion.drop_reason = PrefetchDropReason::StaleGeneration;
        return completion;
    }
    if (ticket.offset < window_.start_offset ||
        ticket.offset >= window_.end_offset) {
        ++late_callback_drops_;
        completion.drop_reason = PrefetchDropReason::OutsideWindow;
        return completion;
    }
    const auto key = std::make_pair(ticket.generation, ticket.offset);
    const auto it = active_.find(key);
    if (it == active_.end() || it->second.cancelled) {
        ++late_callback_drops_;
        completion.drop_reason = PrefetchDropReason::Cancelled;
        return completion;
    }
    if (ticket.length != it->second.length) {
        ++late_callback_drops_;
        completion.drop_reason = PrefetchDropReason::UnknownTicket;
        return completion;
    }
    active_.erase(it);
    ++accepted_deliveries_;
    completion.accepted = true;
    return completion;
}

std::size_t SeekPrefetchCoordinator::cancel_all(const std::string& reason) {
    std::lock_guard<std::mutex> lock(mu_);
    const std::size_t count = active_.size();
    cancelled_prefetch_count_ += count;
    active_.clear();
    ++generation_;  // invalidate the current generation as well
    cancel_reason_ = reason.empty() ? "cancelled" : reason;
    return count;
}

std::uint64_t SeekPrefetchCoordinator::current_generation() const {
    std::lock_guard<std::mutex> lock(mu_);
    return generation_;
}

std::uint64_t SeekPrefetchCoordinator::current_offset() const {
    std::lock_guard<std::mutex> lock(mu_);
    return target_offset_;
}

SeekWindow SeekPrefetchCoordinator::current_window() const {
    std::lock_guard<std::mutex> lock(mu_);
    return window_;
}

std::size_t SeekPrefetchCoordinator::active_prefetch_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return active_.size();
}

std::size_t SeekPrefetchCoordinator::seek_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return seek_count_;
}

std::size_t SeekPrefetchCoordinator::cancelled_prefetch_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return cancelled_prefetch_count_;
}

std::size_t SeekPrefetchCoordinator::late_callback_drops() const {
    std::lock_guard<std::mutex> lock(mu_);
    return late_callback_drops_;
}

std::size_t SeekPrefetchCoordinator::accepted_deliveries() const {
    std::lock_guard<std::mutex> lock(mu_);
    return accepted_deliveries_;
}

std::string SeekPrefetchCoordinator::cancel_reason() const {
    std::lock_guard<std::mutex> lock(mu_);
    return cancel_reason_;
}

} // namespace falcon::media
