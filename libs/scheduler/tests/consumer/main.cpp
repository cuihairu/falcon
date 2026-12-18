#include <falcon/scheduler/scheduler.hpp>

#include <chrono>
#include <future>

int main() {
    falcon::scheduler::Scheduler scheduler(1);
    std::promise<void> completed;
    auto future = completed.get_future();
    if (!scheduler.submit([&completed] { completed.set_value(); })) {
        return 1;
    }
    if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
        return 2;
    }
    scheduler.shutdown();
    return 0;
}
