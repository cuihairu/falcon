// DLC-078 下载独立包烟测：只装配默认下载引擎并检查 URL 支持，
// 不发起网络请求，也不引用账号/互联/daemon 类型。
#include <falcon/download.hpp>

int main() {
    auto engine = falcon::create_download_engine();
    if (!engine) return 1;
    if (!engine->is_url_supported("http://127.0.0.1/falcon-smoke.bin")) return 2;
    return 0;
}
