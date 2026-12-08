/**
 * @file main.cpp
 * @brief falcon-accountd 服务入口（§5 部署形态）
 *
 * 装配序：配置（CLI > 文件 > 默认值）→ DB（scheme 识别方言）+ 幂等
 * 迁移 → JWT（rs256 PEM / hs256 secret）→ 邮件 → 注入 ServiceContext
 * → 监听（默认 127.0.0.1:8340——TLS 交给反代）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "auth_controller.hpp"
#include "clock.hpp"
#include "config.hpp"
#include "db.hpp"
#include "health_controller.hpp"
#include "mail_sender.hpp"
#include "session_controller.hpp"
#include "service_context.hpp"

#include <drogon/HttpAppFramework.h>

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

namespace {

/// "host:port" 拆分；port=0 由内核分配（测试面），生产默认 8340
void parse_listen(const std::string& spec, std::string& host, std::uint16_t& port)
{
    const auto colon = spec.rfind(':');
    if (colon == std::string::npos) {
        host = spec;
        port = 8340;
        return;
    }
    host = spec.substr(0, colon);
    port = static_cast<std::uint16_t>(std::stoi(spec.substr(colon + 1)));
}

/// Config discovery order: --config flag (caller's job) > the platform's
/// per-user config home > a CWD-relative "accountd.json" (keeps a bare
/// `falcon-accountd.exe` launch from silently running on defaults).
/// Windows has no $HOME; APPDATA/CfgLocalFolder carry the install-free
/// self-hosted layout the design doc §5 describes. Nothing here assumes
/// mkdir -p: the loader treats a missing file as "all defaults", so a
/// first start needs no directory scaffolding.
std::string default_config_path()
{
    const char* home = std::getenv("HOME");
#ifdef _WIN32
    if (!home || !*home) {
        home = std::getenv("APPDATA");
    }
#endif
    if (home && *home) {
        // Path separator is written as '/' because the Win32 and MSVC-CRT
        // path functions both accept forward slashes; it keeps one code path
        // and one test fixture across platforms.
        return std::string(home) + "/.config/falcon/accountd.json";
    }
    return "accountd.json";
}

} // namespace

int main(int argc, char* argv[])
{
    using namespace falcon::accountd;

    std::string config_path = default_config_path();
    std::string listen_override;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        } else if (arg == "--listen" && i + 1 < argc) {
            listen_override = argv[++i];
        }
    }

    try {
        AccountdConfig cfg = AccountdConfig::load_file(config_path);
        if (!listen_override.empty()) {
            parse_listen(listen_override, cfg.listen_host, cfg.listen_port);
        }
        cfg.validate();

        auto db = open_db(cfg.db_url);
        migrate_db(*db);

        std::unique_ptr<JwtIssuer> jwt;
        if (cfg.jwt_rs256) {
            jwt = JwtIssuer::make_rs256_from_pem(cfg.jwt_private_key_file,
                                                 cfg.jwt_public_key_file);
        } else {
            jwt = JwtIssuer::make_hs256(cfg.jwt_hs256_secret);
        }

        auto ctx = make_service_context(
            cfg, db, std::make_shared<SystemClock>(),
            std::make_shared<CurlMailSender>(cfg.smtp_url, cfg.smtp_from),
            std::move(jwt));
        set_service_context(std::move(ctx));

        force_link_controllers();
        drogon::app().addListener(cfg.listen_host, cfg.listen_port)
            .setThreadNum(2)
            .run();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "falcon-accountd: " << e.what() << std::endl;
        return 1;
    }
}
