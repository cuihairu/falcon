#include <falcon/connects/connects.hpp>

#include <atomic>

namespace falcon::connects {
namespace {

// 进程内生命周期标志。后续迁入的互联模块在 initialize 内装配、在 shutdown 内释放。
std::atomic_bool g_initialized{false};

}  // namespace

InitStatus initialize() {
    // compare_exchange 保证并发初始化只有一个成功者，其余观察 AlreadyInitialized。
    bool expected = false;
    if (g_initialized.compare_exchange_strong(expected, true)) {
        return InitStatus::Ok;
    }
    return InitStatus::AlreadyInitialized;
}

ShutdownStatus shutdown() {
    bool expected = true;
    if (g_initialized.compare_exchange_strong(expected, false)) {
        return ShutdownStatus::Ok;
    }
    return ShutdownStatus::NotInitialized;
}

bool is_initialized() noexcept {
    return g_initialized.load();
}

}  // namespace falcon::connects
