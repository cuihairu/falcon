#include <falcon/data_flow_budget.hpp>

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace falcon {

struct DataFlowBudget::State {
    State(std::size_t global, std::size_t per_task, std::size_t per_host)
        : global_limit(global), task_limit(per_task), host_limit(per_host) {}
    mutable std::mutex mutex;
    std::condition_variable changed;
    const std::size_t global_limit;
    const std::size_t task_limit;
    const std::size_t host_limit;
    std::size_t active = 0;
    std::unordered_map<std::string, std::size_t> tasks;
    std::unordered_map<std::string, std::size_t> hosts;
};

DataFlowBudget::Lease::Lease(std::shared_ptr<State> state, std::string task,
                             std::string host)
    : state_(std::move(state)), task_(std::move(task)), host_(std::move(host)) {}

DataFlowBudget::Lease::~Lease() { reset(); }

DataFlowBudget::Lease::Lease(Lease&& other) noexcept
    : state_(std::move(other.state_)), task_(std::move(other.task_)),
      host_(std::move(other.host_)) {}

DataFlowBudget::Lease& DataFlowBudget::Lease::operator=(Lease&& other) noexcept
{
    if (this != &other) {
        reset();
        state_ = std::move(other.state_);
        task_ = std::move(other.task_);
        host_ = std::move(other.host_);
    }
    return *this;
}

void DataFlowBudget::Lease::reset() noexcept
{
    if (!state_) return;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        --state_->active;
        auto task = state_->tasks.find(task_);
        if (task != state_->tasks.end() && --task->second == 0) state_->tasks.erase(task);
        auto host = state_->hosts.find(host_);
        if (host != state_->hosts.end() && --host->second == 0) state_->hosts.erase(host);
    }
    state_->changed.notify_all();
    state_.reset();
    task_.clear();
    host_.clear();
}

DataFlowBudget::DataFlowBudget(std::size_t global_limit,
                               std::size_t per_task_limit,
                               std::size_t per_host_limit)
    : state_(std::make_shared<State>(global_limit, per_task_limit, per_host_limit))
{
    if (!global_limit || !per_task_limit || !per_host_limit)
        throw std::invalid_argument("data flow limits must be positive");
}

std::optional<DataFlowBudget::Lease> DataFlowBudget::acquire(
    std::string task_key, std::string host_key,
    std::chrono::steady_clock::duration timeout,
    const std::function<bool()>& cancelled)
{
    if (task_key.empty() || host_key.empty()) return std::nullopt;
    auto state = state_;
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::unique_lock<std::mutex> lock(state->mutex);
    for (;;) {
        if (cancelled && cancelled()) return std::nullopt;
        const auto task = state->tasks.find(task_key);
        const auto host = state->hosts.find(host_key);
        const auto task_count = task == state->tasks.end() ? 0 : task->second;
        const auto host_count = host == state->hosts.end() ? 0 : host->second;
        if (state->active < state->global_limit &&
            task_count < state->task_limit && host_count < state->host_limit) {
            ++state->active;
            ++state->tasks[task_key];
            ++state->hosts[host_key];
            return Lease(std::move(state), std::move(task_key), std::move(host_key));
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return std::nullopt;
        state->changed.wait_until(lock, std::min(deadline, now + std::chrono::milliseconds(10)));
    }
}

std::size_t DataFlowBudget::active() const
{
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->active;
}

std::size_t DataFlowBudget::active_for_task(const std::string& task_key) const
{
    std::lock_guard<std::mutex> lock(state_->mutex);
    const auto it = state_->tasks.find(task_key);
    return it == state_->tasks.end() ? 0 : it->second;
}

std::size_t DataFlowBudget::active_for_host(const std::string& host_key) const
{
    std::lock_guard<std::mutex> lock(state_->mutex);
    const auto it = state_->hosts.find(host_key);
    return it == state_->hosts.end() ? 0 : it->second;
}

} // namespace falcon
