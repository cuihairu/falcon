// DLC-078 并存配置烟测：同一进程同时装配 default download engine
// 与 Falcon::connects 生命周期，不登录账号、不发起网络。
#include <falcon/connects/connects.hpp>
#include <falcon/download.hpp>

int main() {
    auto engine = falcon::create_download_engine();
    if (!engine) return 1;
    if (!engine->is_url_supported("http://127.0.0.1/falcon-smoke.bin")) return 2;

    namespace connects = falcon::connects;
    if (connects::is_initialized()) return 3;
    if (connects::initialize() != connects::InitStatus::Ok) return 4;
    if (!connects::is_initialized()) return 5;
    if (connects::shutdown() != connects::ShutdownStatus::Ok) return 6;
    if (connects::is_initialized()) return 7;
    return 0;
}
