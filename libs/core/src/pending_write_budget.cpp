#include <falcon/pending_write_budget.hpp>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace falcon {

struct PendingWriteBudget::State {
    State(std::size_t limit_value, std::size_t low_value)
        : limit(limit_value), low_watermark(low_value) {}
    mutable std::mutex mutex;
    std::condition_variable changed;
    const std::size_t limit;
    const std::size_t low_watermark;
    std::size_t used = 0;
    std::size_t peak = 0;
    bool paused = false;
};

PendingWriteBudget::Reservation::Reservation(std::shared_ptr<State> state,
                                              std::size_t bytes)
    : state_(std::move(state)), bytes_(bytes) {}
PendingWriteBudget::Reservation::~Reservation() { reset(); }
PendingWriteBudget::Reservation::Reservation(Reservation&& other) noexcept
    : state_(std::move(other.state_)), bytes_(std::exchange(other.bytes_, 0)) {}
PendingWriteBudget::Reservation& PendingWriteBudget::Reservation::operator=(
    Reservation&& other) noexcept
{
    if (this != &other) {
        reset();
        state_ = std::move(other.state_);
        bytes_ = std::exchange(other.bytes_, 0);
    }
    return *this;
}
void PendingWriteBudget::Reservation::reset() noexcept
{
    if (!state_) return;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->used -= bytes_;
        if (state_->paused && state_->used <= state_->low_watermark)
            state_->paused = false;
    }
    state_->changed.notify_all();
    state_.reset();
    bytes_ = 0;
}

PendingWriteBudget::PendingWriteBudget(std::size_t limit_bytes,
                                       std::size_t low_watermark_bytes)
    : state_(std::make_shared<State>(limit_bytes, low_watermark_bytes))
{
    if (limit_bytes == 0 || low_watermark_bytes >= limit_bytes)
        throw std::invalid_argument("write buffer low watermark must be below a positive limit");
}

std::optional<PendingWriteBudget::Reservation> PendingWriteBudget::reserve(
    std::size_t bytes, std::chrono::steady_clock::duration timeout,
    const std::function<bool()>& cancelled)
{
    if (bytes == 0 || bytes > state_->limit) return std::nullopt;
    auto state = state_;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(state->mutex);
    for (;;) {
        lock.unlock();
        const bool should_cancel = cancelled && cancelled();
        lock.lock();
        if (should_cancel) return std::nullopt;
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return std::nullopt;
        if (state->paused && state->used <= state->low_watermark)
            state->paused = false;
        if (!state->paused && bytes <= state->limit - state->used) {
            state->used += bytes;
            state->peak = std::max(state->peak, state->used);
            if (state->used >= state->limit) state->paused = true;
            return Reservation(std::move(state), bytes);
        }
        if (bytes > state->limit - state->used) state->paused = true;
        state->changed.wait_until(lock,
            std::min(deadline, now + std::chrono::milliseconds(10)));
    }
}

std::size_t PendingWriteBudget::used_bytes() const
{
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->used;
}
std::size_t PendingWriteBudget::limit_bytes() const
{
    return state_->limit;
}
std::size_t PendingWriteBudget::peak_bytes() const
{
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->peak;
}
bool PendingWriteBudget::reads_paused() const
{
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->paused;
}

} // namespace falcon
