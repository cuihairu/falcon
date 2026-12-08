/**
 * @file main.cpp
 * @brief falcon-accountd 服务入口（M0 骨架）
 *
 * 监听装配：--listen host:port（默认 127.0.0.1:8340——TLS 交给反代，
 * §5）。accountd.json 文件配置面随 M1 认证配置一起落（CLI > 文件 >
 * 默认值，daemon.json 既有约定）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "health_controller.hpp"

#include <drogon/HttpAppFramework.h>

#include <cstdint>
#include <string>

namespace {

/// "host:port" 拆分；port=0 时由内核分配并经 getListeners() 读回
void parse_listen(const std::string& spec, std::string& host, uint16_t& port)
{
    const auto colon = spec.rfind(':');
    if (colon == std::string::npos) {
        host = spec;
        port = 8340;
        return;
    }
    host = spec.substr(0, colon);
    port = static_cast<uint16_t>(std::stoi(spec.substr(colon + 1)));
}

} // namespace

int main(int argc, char* argv[])
{
    std::string listen = "127.0.0.1:8340";
    for (int i = 1; i + 1 < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--listen") {
            listen = argv[i + 1];
        }
    }

    std::string host;
    uint16_t port = 0;
    parse_listen(listen, host, port);

    falcon::accountd::force_link_controllers();
    drogon::app().addListener(host, port).setThreadNum(2).run();
    return 0;
}
