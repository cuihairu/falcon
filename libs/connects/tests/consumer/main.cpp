// DLC-070 外部消费验证：仅链接 Falcon::connects，完成初始化与关闭。
// 不引用 falcon_core / falcon_protocols / 账号 / Qt 的任何类型。
#include <falcon/connects/connects.hpp>

int main() {
    namespace connects = falcon::connects;

    if (connects::is_initialized()) return 1;
    if (connects::shutdown() != connects::ShutdownStatus::NotInitialized) return 2;

    if (connects::initialize() != connects::InitStatus::Ok) return 3;
    if (!connects::is_initialized()) return 4;
    // 幂等：重复初始化不改变状态。
    if (connects::initialize() != connects::InitStatus::AlreadyInitialized) return 5;

    if (connects::shutdown() != connects::ShutdownStatus::Ok) return 6;
    if (connects::is_initialized()) return 7;
    if (connects::shutdown() != connects::ShutdownStatus::NotInitialized) return 8;
    return 0;
}
