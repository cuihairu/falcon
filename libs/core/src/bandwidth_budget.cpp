#include <falcon/bandwidth_budget.hpp>

#include <algorithm>
#include <thread>

namespace falcon {

BandwidthBudget::BandwidthBudget(BytesPerSecond rate, Bytes burst, NowFunction now)
    : rate_(rate)
    , burst_(burst)
    , tokens_(static_cast<long double>(burst))
    , last_refill_(now())
    , now_(std::move(now)) {}

void BandwidthBudget::refill_locked(Clock::time_point now) const {
    if (now <= last_refill_) return;
    if (rate_ > 0) {
        const auto seconds = std::chrono::duration<long double>(now - last_refill_).count();
        tokens_ = std::min(static_cast<long double>(burst_),
                           tokens_ + seconds * static_cast<long double>(rate_));
    } else {
        tokens_ = static_cast<long double>(burst_);
    }
    last_refill_ = now;
}

bool BandwidthBudget::try_consume(Bytes bytes) {
    std::lock_guard lock(mutex_);
    refill_locked(now_());
    if (rate_ == 0) {
        consumed_bytes_ += bytes;
        return true;
    }
    if (bytes > burst_ || tokens_ < static_cast<long double>(bytes)) return false;
    tokens_ -= static_cast<long double>(bytes);
    consumed_bytes_ += bytes;
    return true;
}

bool BandwidthBudget::consume(Bytes bytes, std::chrono::milliseconds timeout,
                              const std::function<bool()>& cancelled) {
    const auto deadline = Clock::now() + timeout;
    if (bytes == 0) return true;
    // Preserve the unlimited-rate fast path even when the configured burst is
    // smaller than this payload; unlimited mode is accounting-only.
    if (try_consume(bytes)) return true;

    Bytes remaining = bytes;
    while (remaining > 0) {
        const auto max_chunk = burst();
        // try_consume is atomic and rejects a charge larger than the bucket's
        // burst. A blocking consume can charge a larger payload in successive
        // burst-sized chunks while preserving one overall timeout.
        const auto chunk = max_chunk == 0 ? remaining
                                          : std::min(remaining, max_chunk);
        for (;;) {
            if (cancelled && cancelled()) return false;
            if (try_consume(chunk)) break;
            if (Clock::now() >= deadline) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        remaining -= chunk;
    }
    return true;
}

void BandwidthBudget::set_rate(BytesPerSecond rate) {
    std::lock_guard lock(mutex_);
    refill_locked(now_());
    rate_ = rate;
    if (rate_ == 0) tokens_ = static_cast<long double>(burst_);
}

BytesPerSecond BandwidthBudget::rate() const {
    std::lock_guard lock(mutex_);
    return rate_;
}

Bytes BandwidthBudget::burst() const {
    std::lock_guard lock(mutex_);
    return burst_;
}

Bytes BandwidthBudget::consumed_bytes() const {
    std::lock_guard lock(mutex_);
    return consumed_bytes_;
}

Bytes BandwidthBudget::available_tokens() const {
    std::lock_guard lock(mutex_);
    refill_locked(now_());
    return static_cast<Bytes>(tokens_);
}

} // namespace falcon
