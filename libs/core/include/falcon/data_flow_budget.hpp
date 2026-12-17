#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace falcon {

/// Shared quota for active protocol data flows. Each active byte stream must
/// hold one Lease for its lifetime, including when the underlying connection
/// is reused for multiple requests.
class DataFlowBudget final {
    struct State;
public:
    class Lease final {
    public:
        Lease() = default;
        ~Lease();
        Lease(Lease&& other) noexcept;
        Lease& operator=(Lease&& other) noexcept;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        void reset() noexcept;
        [[nodiscard]] explicit operator bool() const noexcept { return !!state_; }
    private:
        Lease(std::shared_ptr<State> state, std::string task, std::string host);
        std::shared_ptr<State> state_;
        std::string task_;
        std::string host_;
        friend class DataFlowBudget;
    };

    DataFlowBudget(std::size_t global_limit, std::size_t per_task_limit,
                   std::size_t per_host_limit);

    /// Waits until a slot is available, timeout expires, or cancellation is
    /// observed. Eligible waiters use weighted virtual-finish ordering. Idle
    /// capacity is borrowable by any eligible task. Returns empty on timeout
    /// or cancellation.
    std::optional<Lease> acquire(
        std::string task_key, std::string host_key,
        std::chrono::steady_clock::duration timeout,
        const std::function<bool()>& cancelled = {},
        std::uint32_t weight = 1);

    [[nodiscard]] std::size_t active() const;
    [[nodiscard]] std::size_t active_for_task(const std::string& task_key) const;
    [[nodiscard]] std::size_t active_for_host(const std::string& host_key) const;
    [[nodiscard]] std::size_t waiting() const;

private:
    std::shared_ptr<State> state_;
};

} // namespace falcon
