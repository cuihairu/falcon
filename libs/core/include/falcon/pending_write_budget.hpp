#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace falcon {

/// Bounds bytes received but not yet written or discarded by protocol code.
/// Producers reserve before allocating/reading and release when the sink has
/// consumed or discarded those bytes.
class PendingWriteBudget final {
    struct State;
public:
    class Reservation final {
    public:
        Reservation() = default;
        ~Reservation();
        Reservation(Reservation&& other) noexcept;
        Reservation& operator=(Reservation&& other) noexcept;
        Reservation(const Reservation&) = delete;
        Reservation& operator=(const Reservation&) = delete;
        void reset() noexcept;
        [[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }
        [[nodiscard]] explicit operator bool() const noexcept { return !!state_; }
    private:
        Reservation(std::shared_ptr<State> state, std::size_t bytes);
        std::shared_ptr<State> state_;
        std::size_t bytes_ = 0;
        friend class PendingWriteBudget;
    };

    PendingWriteBudget(std::size_t limit_bytes, std::size_t low_watermark_bytes);
    std::optional<Reservation> reserve(
        std::size_t bytes, std::chrono::steady_clock::duration timeout,
        const std::function<bool()>& cancelled = {});
    [[nodiscard]] std::size_t used_bytes() const;
    [[nodiscard]] std::size_t limit_bytes() const;
    [[nodiscard]] std::size_t peak_bytes() const;
    [[nodiscard]] bool reads_paused() const;

private:
    std::shared_ptr<State> state_;
};

} // namespace falcon
