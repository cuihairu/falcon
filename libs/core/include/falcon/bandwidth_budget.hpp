#pragma once

#include <falcon/types.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>

namespace falcon {

/// Shared token bucket for accounting received network bytes across protocols.
/// A protocol charges wire bytes (including retries) before accepting them;
/// task progress remains the protocol's unique committed byte count.
class BandwidthBudget final {
public:
    using Clock = std::chrono::steady_clock;
    using NowFunction = std::function<Clock::time_point()>;

    explicit BandwidthBudget(BytesPerSecond rate, Bytes burst,
                             NowFunction now = [] {
                                 return std::chrono::steady_clock::now();
                             });

    /// Atomically charge bytes if tokens are available. Zero rate is unlimited.
    [[nodiscard]] bool try_consume(Bytes bytes);

    /// Wait until bytes can be charged, timeout expires, or cancelled returns true.
    [[nodiscard]] bool consume(Bytes bytes, std::chrono::milliseconds timeout,
                               const std::function<bool()>& cancelled = {});

    void set_rate(BytesPerSecond rate);
    [[nodiscard]] BytesPerSecond rate() const;
    [[nodiscard]] Bytes burst() const;
    [[nodiscard]] Bytes consumed_bytes() const;
    [[nodiscard]] Bytes available_tokens() const;

private:
    void refill_locked(Clock::time_point now) const;

    mutable std::mutex mutex_;
    BytesPerSecond rate_;
    Bytes burst_;
    mutable long double tokens_;
    mutable Clock::time_point last_refill_;
    mutable Bytes consumed_bytes_ = 0;
    NowFunction now_;
};

} // namespace falcon
