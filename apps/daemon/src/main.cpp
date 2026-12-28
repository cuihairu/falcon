// Falcon Daemon - Main Entry Point

#include <falcon/crash_reporter.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/download.hpp>
#include <falcon/logger.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/pull/segmented_puller.hpp>
#include <falcon/protocols/builtin_handlers.hpp>

#include "rpc/json_rpc_server.hpp"
#include "rpc/browse_service.hpp"
#include "rpc/search_service.hpp"
#include "rpc/pairing_service.hpp"
#include "rpc/json_rpc_client.hpp"
#include "rpc/device_connection_service.hpp"
#include "rpc/transfer_service.hpp"
#include "rpc/rpc_transfer_transport.hpp"
#include "rpc/account_device_store.hpp"
#include "rpc/device_registry_service.hpp"
#if __has_include(<falcon/accountd/device_claim_verifier.hpp>)
#include <falcon/accountd/device_claim_verifier.hpp>
#endif
#include "daemon/daemon.hpp"
#include "daemon/config.hpp"
#include "daemon/daemon_lifecycle.hpp"
#include "daemon/task_recovery_service.hpp"
#include "daemon/swarm_source_provider.hpp"
#include "daemon/swarm_source_injector.hpp"
#include "daemon/swarm_announcer.hpp"
#include "daemon/swarm_data_service.hpp"

#ifdef FALCON_HAS_SQLITE3
#include "storage/task_storage.hpp"
#include "storage/task_checkpoint_writer.hpp"
#endif
#include <falcon/task_files/trash_store.hpp>

#include <atomic>
#include <cstdlib>
#include <system_error>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

bool parse_bool(const std::string& s, bool default_value) {
    if (s.empty()) return default_value;
    if (s == "1" || s == "true" || s == "TRUE" || s == "yes" || s == "on") return true;
    if (s == "0" || s == "false" || s == "FALSE" || s == "no" || s == "off") return false;
    return default_value;
}

void show_help() {
    std::cout
        << "Falcon Daemon (Falcon JSON-RPC)\n\n"
        << "Usage:\n"
        << "  falcon-daemon [OPTIONS]\n\n"
        << "Options:\n"
        << "  -h, --help                  Show this help\n"
        << "  --conf-path <file>          Config file (JSON); default: try\n"
        << "                              ~/.config/falcon/daemon.json\n"
        << "  --no-conf                   Do not load any config file\n"
        << "  --enable-rpc[=true|false]   Enable JSON-RPC server (default: false)\n"
        << "  --rpc-listen-port <port>    Listen port (default: 6800)\n"
        << "  --rpc-secret <token>        Require token:<token> in JSON-RPC params\n"
        << "  --rpc-allow-origin-all      Add CORS headers (Access-Control-Allow-Origin: *)\n"
        << "  --rpc-listen-host <ip>      Bind address (default: 127.0.0.1)\n"
        << "  --enable-mcp[=true|false]   Enable MCP endpoint at /mcp (default: false;\n"
        << "                              implies --enable-rpc; requires --rpc-secret)\n\n"
        << "Daemon Options:\n"
        << "  -d, --daemon                Run as background daemon\n"
        << "  --pid-file <path>           PID file path\n"
        << "  --working-dir <dir>         Working directory\n"
        << "  --log-file <path>           Log file path (redirects stdout/stderr)\n"
        << "  --task-db <path>            Task database path (default: ~/.config/falcon/tasks.db)\n\n"
#ifdef _WIN32
        << "Windows Service Options:\n"
        << "  --install-service           Install as Windows service\n"
        << "  --uninstall-service         Uninstall Windows service\n"
        << "  --service-name <name>       Service name (default: falcon-daemon)\n\n"
#endif
        << "Examples:\n"
        << "  falcon-daemon --enable-rpc --rpc-listen-port 6800\n"
        << "  falcon-daemon --enable-rpc --rpc-secret mytoken\n"
        << "  falcon-daemon --conf-path /etc/falcon/daemon.json\n"
        << "  falcon-daemon -d --enable-rpc --pid-file /var/run/falcon.pid\n";
}

} // namespace

int main(int argc, char* argv[]) {
    // DIAG-001: daemon uses the same local crash handler layout as desktop.
    // A missing handler must never prevent startup.
    {
        falcon::CrashReporterConfig crash_config;
        std::filesystem::path exe(argv[0]);
        crash_config.handler_path = exe.parent_path() / "falcon-crash-handler.exe";
        if (const char* configured = std::getenv("FALCON_DIAGNOSTICS_DIR")) {
            crash_config.report_directory = configured;
        } else {
            crash_config.report_directory =
                std::filesystem::temp_directory_path() / "falcon" / "diagnostics";
        }
        crash_config.process_name = "falcon-daemon";
        (void)falcon::install_crash_reporter(crash_config);
        std::string cleanup_error;
        (void)falcon::cleanup_crash_reports(crash_config.report_directory,
                                            30, 100, &cleanup_error);
    }

    // Hidden DIAG-001 self-test: trigger a real SEH exception immediately
    // after the reporter is installed so release builds can verify a readable
    // local dump from the daemon process itself.
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--crash-test") {
#ifdef _WIN32
            ::RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
#endif
            std::abort();
        }
    }

    bool enable_rpc = false;
    bool run_as_daemon = false;
    std::string task_db_path;
    falcon::daemon::rpc::JsonRpcServerConfig rpc_config;
    falcon::daemon::DaemonConfig daemon_config;
    falcon::daemon::DownloadConfig download_config;
    falcon::daemon::P2spConfig p2sp_config;
    falcon::daemon::BrowseConfig browse_config;
    falcon::daemon::AccountGateConfig account_gate_config;
    falcon::daemon::SearchConfig search_config;
#ifdef FALCON_HAS_ACCOUNT
    // Strong identity verifier: the rpc_server callback keeps a raw pointer
    // to it once installed, so it must outlive the server.
    std::unique_ptr<falcon::accountd::DeviceClaimVerifier> strong_identity_owner;
#endif
    // 本机已绑定设备表（ACC-SRV-006；rpc_server 持裸指针，须活到进程结束）
    std::unique_ptr<falcon::daemon::rpc::AccountDeviceStore> account_device_store;
    // 设备组注册中心（DDC-011 持久化层；本机设备表模式的能力门判据）
    std::unique_ptr<falcon::daemon::rpc::DeviceRegistryService> device_registry;

#ifdef _WIN32
    bool install_service = false;
    bool uninstall_service = false;
    std::string service_name = "falcon-daemon";
#endif

    // 先扫出配置文件参数并加载（优先级：CLI 显式参数 > 配置文件 > 默认值；
    // 下面的解析循环只在参数显式给出时写入配置结构，天然覆盖文件值）。
    // 必须在 daemonize 之前完成：pid_file/working_dir/log_file 影响守护化行为。
    // active_conf_path 记录实际生效的配置文件，SIGHUP 重载时重读它。
    std::string active_conf_path;
    {
        std::string conf_path;
        bool no_conf = false;
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--conf-path" && i + 1 < argc) {
                conf_path = argv[++i];
            } else if (arg == "--no-conf") {
                no_conf = true;
            }
        }

        if (!no_conf) {
            const std::string path =
                conf_path.empty() ? falcon::daemon::get_default_config_file() : conf_path;
            // 显式指定必须存在；默认路径存在才加载（aria2 语义）
            if (!conf_path.empty() || std::filesystem::exists(path)) {
                auto result = falcon::daemon::apply_config_file(
                    path, rpc_config, daemon_config, task_db_path,
                    enable_rpc, run_as_daemon, download_config, p2sp_config,
                    browse_config, account_gate_config, search_config);
                if (!result.ok) {
                    std::cerr << "Error loading config file: " << result.error << "\n";
                    return 1;
                }
                for (const auto& warning : result.warnings) {
                    std::cerr << "Warning: " << warning << "\n";
                }
                active_conf_path = path;
            }
        }
    }

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            show_help();
            return 0;
        }

        // RPC options
        if (arg == "--conf-path" && i + 1 < argc) {
            ++i;  // 已在上方配置文件加载阶段消费
            continue;
        }
        if (arg == "--no-conf") {
            continue;
        }
        if (arg == "--enable-rpc") {
            enable_rpc = true;
            continue;
        }
        if (arg.rfind("--enable-rpc=", 0) == 0) {
            enable_rpc = parse_bool(arg.substr(std::strlen("--enable-rpc=")), true);
            continue;
        }
        if (arg == "--rpc-listen-port" && i + 1 < argc) {
            rpc_config.listen_port = static_cast<uint16_t>(std::stoi(argv[++i]));
            continue;
        }
        if (arg == "--rpc-secret" && i + 1 < argc) {
            rpc_config.secret = argv[++i];
            continue;
        }
        if (arg == "--rpc-allow-origin-all") {
            rpc_config.allow_origin_all = true;
            continue;
        }
        if (arg == "--rpc-listen-host" && i + 1 < argc) {
            rpc_config.bind_address = argv[++i];
            continue;
        }
        if (arg == "--enable-mcp") {
            rpc_config.mcp_enabled = true;
            continue;
        }
        if (arg.rfind("--enable-mcp=", 0) == 0) {
            rpc_config.mcp_enabled = parse_bool(arg.substr(std::strlen("--enable-mcp=")), true);
            continue;
        }

        // Daemon options
        if (arg == "-d" || arg == "--daemon") {
            run_as_daemon = true;
            continue;
        }
        if (arg == "--pid-file" && i + 1 < argc) {
            daemon_config.pid_file = argv[++i];
            daemon_config.create_pid_file = true;
            continue;
        }
        if (arg == "--working-dir" && i + 1 < argc) {
            daemon_config.working_dir = argv[++i];
            continue;
        }
        if (arg == "--log-file" && i + 1 < argc) {
            daemon_config.log_file = argv[++i];
            continue;
        }
        if (arg == "--task-db" && i + 1 < argc) {
            task_db_path = argv[++i];
            continue;
        }
#ifdef _WIN32
        // Windows Service options
        if (arg == "--install-service") {
            install_service = true;
            continue;
        }
        if (arg == "--uninstall-service") {
            uninstall_service = true;
            continue;
        }
        if (arg == "--service-name" && i + 1 < argc) {
            service_name = argv[++i];
            continue;
        }
#endif

        std::cerr << "Unknown argument: " << arg << "\n";
        std::cerr << "Use --help to see options.\n";
        return 1;
    }

    // MCP 端点与 JSON-RPC 同端口同进程：启用 MCP 隐含启用 RPC
    //（配置文件路径同样受益——mcp.enabled 已在上方的文件加载阶段写入）
    if (rpc_config.mcp_enabled) {
        enable_rpc = true;
    }

#ifdef _WIN32
    // Windows Service management
    if (install_service) {
        falcon::daemon::DaemonManager dm(daemon_config);
        // Get current executable path
        char exe_path[MAX_PATH];
        GetModuleFileNameA(nullptr, exe_path, MAX_PATH);
        if (dm.install_service(exe_path, "Falcon Download Daemon",
                               "High-performance multi-protocol download daemon")) {
            std::cout << "Service installed successfully\n";
            return 0;
        }
        std::cerr << "Failed to install service: " << dm.get_last_error() << "\n";
        return 1;
    }

    if (uninstall_service) {
        falcon::daemon::DaemonManager dm(daemon_config);
        if (dm.uninstall_service()) {
            std::cout << "Service uninstalled successfully\n";
            return 0;
        }
        std::cerr << "Failed to uninstall service: " << dm.get_last_error() << "\n";
        return 1;
    }
#endif

    // Set default PID file if daemon mode and not specified
    if (run_as_daemon && daemon_config.pid_file.empty()) {
        daemon_config.pid_file = falcon::daemon::get_default_pid_file();
    }

    try {
        // Create daemon manager
        falcon::daemon::DaemonManager daemon_manager(daemon_config);

        // Daemonize if requested
        if (run_as_daemon) {
            if (!daemon_manager.daemonize()) {
                std::cerr << "Failed to daemonize: " << daemon_manager.get_last_error() << "\n";
                return 1;
            }
            // After daemonize, we're in the background
        } else {
            // 前台模式：daemonize() 未被调用，需显式安装信号处理器，
            // 否则 SIGTERM 按默认行为直接杀死进程，无法优雅退出（exit 0）。
            daemon_manager.setup_signal_handlers();
            // --working-dir 此前只在 daemonize 路径生效（daemonize 内部第 5
            // 步才 chdir），前台运行（容器/compose 部署均为前台）相对输出
            // 路径全部落在进程 CWD 而非指定目录（NAS-003 实证：下载落
            // /config 而非 /downloads）。前台同样切换，daemonize 内再切一次幂等。
            if (!daemon_config.working_dir.empty()) {
                std::error_code ec;
                std::filesystem::current_path(daemon_config.working_dir, ec);
                if (ec) {
                    std::cerr << "Failed to change working directory to "
                              << daemon_config.working_dir << ": "
                              << ec.message() << "\n";
                    return 1;
                }
            }
        }

#ifdef FALCON_HAS_SQLITE3
        // Segment-store callbacks can outlive the RPC server during unwinding.
        std::unique_ptr<falcon::daemon::TaskStorage> task_storage;
#endif
        falcon::EngineConfig engine_config;
        // Initialize task storage if SQLite3 is available
#ifdef FALCON_HAS_SQLITE3
        falcon::daemon::TaskStorageConfig storage_config;
        if (task_db_path.empty()) {
            storage_config.db_path = falcon::daemon::get_default_config_dir() + "/tasks.db";
        } else {
            storage_config.db_path = task_db_path;
        }
        storage_config.auto_create_tables = true;
        storage_config.enable_wal_mode = true;

        // Ensure config directory exists
        std::filesystem::path db_path(storage_config.db_path);
        if (db_path.has_parent_path()) {
            falcon::daemon::create_directories(db_path.parent_path().string());
        }

        task_storage = std::make_unique<falcon::daemon::TaskStorage>(storage_config);
        std::shared_ptr<falcon::daemon::TaskCheckpointWriter> checkpoints;
        if (task_storage->initialize()) {
            checkpoints = std::make_shared<falcon::daemon::TaskCheckpointWriter>(*task_storage);
            engine_config.checkpoint_sink = checkpoints;
        } else {
            FALCON_LOG_WARN_STREAM("Failed to initialize task storage: " << task_storage->get_last_error());
            task_storage.reset();
        }
#endif
        // Create download engine
        auto engine_owner = falcon::create_download_engine(engine_config);
        falcon::DownloadEngine& engine = *engine_owner;

        // 应用配置文件的下载参数（引擎运行时可调，SIGHUP 重载同样走这里）
        if (download_config.max_concurrent_tasks) {
            engine.set_max_concurrent_tasks(*download_config.max_concurrent_tasks);
        }
        if (download_config.max_overall_speed_limit) {
            engine.set_global_speed_limit(*download_config.max_overall_speed_limit);
        }

        // HTTP 数据面统一走 V1（libcurl）；任务恢复沿用同一续传布局。

#ifdef FALCON_HAS_SQLITE3
        if (task_storage) {
            // P2SP-S3-2 分片位图接缝（p2sp-segmented-pull.md §4）：protocols 层
            // 不链 daemon 存储（依赖方向单向），位图落库经此接缝反注册到
            // TaskStorage。任务键 = 数值 TaskId 的字符串形态（恢复的任务保留
            // 原 id，跨重启仍是同一位图）。停机回调先清空接缝再排水
            // （在途拉取持 shared_ptr 式的接缝快照，排空后不再有回调）。
            falcon::SegmentBitmapStore segment_store;
            segment_store.load_completed =
                [storage = task_storage.get()](const std::string& task_key) {
                    const auto rows = storage->load_pull_segments(task_key);
                    std::vector<falcon::SegmentRangeRecord> out;
                    out.reserve(rows.size());
                    for (const auto& row : rows) {
                        falcon::SegmentRangeRecord rec;
                        rec.offset = row.offset;
                        rec.length = row.length;
                        rec.source = row.source;
                        out.push_back(rec);
                    }
                    return out;
                };
            segment_store.upsert_completed =
                [storage = task_storage.get()](
                    const std::string& task_key,
                    const falcon::SegmentRangeRecord& rec) {
                    return storage->upsert_pull_segment(task_key, rec.offset,
                                                        rec.length, rec.source);
                };
            segment_store.clear =
                [storage = task_storage.get()](const std::string& task_key) {
                    return storage->clear_pull_segments(task_key);
                };
            engine.set_segment_bitmap_store(std::move(segment_store));

        }
#else
        FALCON_LOG_INFO_STREAM("Task persistence disabled (SQLite3 not available)");
#endif

        // P2SP 入站数据服务（§10.3，阶段 2 增量 1）：对象恒存在（停机态），
        // share 翻开时 start、翻关/停机时 stop。绑定点从 advertise_addr
        // 派生（"ip:port" → 按公告端口绑定；解析失败回落 0.0.0.0:0）。
        // 绑定失败仅告警不阻断——数据面是共享的增量能力。
        // 声明在 announcer 之前（announcer 持其指针）。
        falcon::daemon::SwarmDataService swarm_data_service{
            falcon::daemon::make_data_service_config(
                p2sp_config.rendezvous.advertise_addr)};
        auto sync_data_service = [&swarm_data_service](bool enabled) {
            if (enabled) {
                std::string data_error;
                if (!swarm_data_service.start(&data_error)) {
                    FALCON_LOG_WARN_STREAM("P2SP data service start failed: "
                                           << data_error);
                }
            } else {
                swarm_data_service.stop();
            }
        };

        // P2SP 公告：SwarmClient 只用于 announce；无 CURL / 未构建
        // swarmd client 时工厂返回 nullptr，由 make_swarm_announcer 自行降级。
        std::shared_ptr<falcon::swarm::SwarmClient> swarm_client;

        // P2SP query plane (P2SP-S3-001, p2sp-network.md 10.4): SwarmClient ->
        // SwarmSourceProvider -> per-engine source provider seam. Built when share
        // is on (query and announce share one client session; the query plane is
        // independent of announce success/failure -- a failure only warns, the
        // seam stays empty = no query plane = existing single-source behaviour).
        // Registered once, process-wide; removed by the stop callback (no new
        // queries are issued during drain).
        std::shared_ptr<falcon::daemon::SwarmSourceProvider> swarm_source_provider;
        std::shared_ptr<falcon::daemon::SwarmSourceInjector> swarm_source_injector;
        auto ensure_swarm_query = [&]() {
            if (swarm_source_provider) return true;
            if (!swarm_client) {
                swarm_client = falcon::daemon::make_swarm_client(p2sp_config);
                if (!swarm_client) return false;
            }
            // 动态加入源（S3-003，§3）：须在 client start 之前挂通知观察器。
            // make_swarm_source_injector 返回 nullptr 时（无 CURL/未构建）只
            // 告警，不阻断查询面——降级语义与 provider 同构（§11）。
            swarm_source_injector =
                falcon::daemon::make_swarm_source_injector(swarm_client);
            if (!swarm_source_injector) {
                FALCON_LOG_WARN_STREAM("P2SP source-join injector unavailable; "
                                       "announcer continues without it");
            }
            swarm_source_provider =
                falcon::daemon::make_swarm_source_provider(swarm_client);
            if (!swarm_source_provider) return false;
            engine.set_pull_source_provider(
                [swarm_source_provider](const std::string& sha256_hex) {
                    return swarm_source_provider->sources_for(sha256_hex);
                });
            return true;
        };

        // P2SP 共享公告（设计文档 §16.4）：share.enabled 时构建
        // SwarmAnnouncer 并注册进引擎事件——on_completed 只做过滤+入队，
        // 哈希与公告全部在组件自有工作线程。工厂在 FALCON_HAS_SWARM
        // 缺席（无 CURL / 未构建 swarmd client）时返回 nullptr，优雅降级。
        std::unique_ptr<falcon::daemon::SwarmAnnouncer> swarm_announcer;
        if (p2sp_config.share.enabled) {
            // Query-plane readiness is part of the announce plane (they share
            // one client session); a failure only warns -- announcing still works
            // on its own (seam empty = no query plane)
            if (!ensure_swarm_query()) {
                FALCON_LOG_WARN_STREAM("P2SP swarm query provider unavailable; "
                                       "announcer continues without it");
            }
            sync_data_service(true);
            swarm_announcer = falcon::daemon::make_swarm_announcer(
                p2sp_config, &engine, swarm_client, &swarm_data_service);
            if (swarm_announcer) {
                std::string announce_error;
                if (swarm_announcer->start(&announce_error)) {
                    engine.add_listener(swarm_announcer.get());
                    FALCON_LOG_INFO_STREAM("P2SP share announcer started (mode="
                                           << p2sp_config.share.mode << ")");
                } else {
                    FALCON_LOG_WARN_STREAM("P2SP share announcer failed to start: "
                                           << announce_error);
                    swarm_announcer.reset();
                }
            }
        }
        // 摘除是注册方责任（EventDispatcher 以裸指针持有监听者）：声明在
        // announcer 之后，逆序析构时先 remove_listener 再停工作线程。
        // 持 unique_ptr 引用而非注册时刻的裸指针——SIGHUP 热启用路径
        // 会替换 announcer，快照指针要么漏摘要么指向已析构的旧实例
        struct SwarmAnnouncerDetacher {
            falcon::DownloadEngine& engine;
            std::unique_ptr<falcon::daemon::SwarmAnnouncer>& announcer;
            ~SwarmAnnouncerDetacher() {
                engine.remove_listener(announcer.get());
            }
        } swarm_announcer_detacher{engine, swarm_announcer};

        // announcer 指针护栏：SIGHUP 热更（主线程）与 falcon.swarm.* RPC
        // 处理器（RPC 工作线程）并发访问 announcer 指针与 p2sp 配置基线；
        // announcer 内部自持锁，护栏只护指针交换/判空/快照
        auto swarm_guard = std::make_shared<std::mutex>();
        // 热启用路径（SIGHUP reload 与 falcon.swarm.setShare 共用）：数据服务
        // 起听 + 构建 + 启动 + 注册监听后换入指针；全程持
        // swarm_guard（构建/启动非快速操作，但热启用本身罕见且两个调用方
        // 本就经该锁串行化）；任一步失败清理并返回 false
        auto hot_enable_announcer = [&](const falcon::daemon::P2spConfig& cfg) {
            std::lock_guard<std::mutex> lock(*swarm_guard);
            // The query plane is hot-enabled on the announce path (same client
            // session); a failure only warns
            if (!ensure_swarm_query()) {
                FALCON_LOG_WARN_STREAM("P2SP swarm query provider unavailable; "
                                       "announcer continues without it");
            }
            sync_data_service(true);
            auto announcer = falcon::daemon::make_swarm_announcer(
                cfg, &engine, swarm_client, &swarm_data_service);
            if (!announcer) return false;
            std::string announce_error;
            if (!announcer->start(&announce_error)) {
                FALCON_LOG_WARN_STREAM("P2SP share announcer failed to start: "
                                       << announce_error);
                return false;
            }
            engine.add_listener(announcer.get());
            swarm_announcer = std::move(announcer);
            return true;
        };

#ifdef FALCON_HAS_SQLITE3
        // A session can finish inside the first scheduler turn. Register all
        // listeners, bitmap stores and optional source providers before that.
        if (task_storage) {
            falcon::daemon::TaskRecoveryService recovery(engine, *task_storage);
            auto result = recovery.restore();
            recovery.schedule(result);
            FALCON_LOG_INFO_STREAM("Task recovery: " << result.restored << "/"
                << result.stored << " restored, " << result.terminal_skipped
                << " terminal skipped, " << result.started << " restarted, "
                << result.paused << " paused");
            for (const auto id : result.unresolved_files) {
                FALCON_LOG_ERROR_STREAM("Inspect task_file_operations for task " << id
                    << " and reconcile its source and target before restarting");
            }
            for (const auto id : result.restore_failures) {
                FALCON_LOG_WARN_STREAM("Could not restore persisted task " << id);
            }
            for (const auto id : result.start_failures) {
                FALCON_LOG_WARN_STREAM("Could not restart persisted task " << id);
            }
        }
#endif

        // 停机排水：暂停（而非取消）所有任务并等待引擎安静。
        // 取消会把任务落库为 Cancelled 导致重启后不再恢复；
        // 暂停则让未完成任务以可恢复状态（Paused/Downloading）入库。
        auto drain_engine = [&engine]() {
            FALCON_LOG_INFO_STREAM("Shutting down...");
            for (const auto id : engine.drain_for_shutdown(std::chrono::seconds(5))) {
                FALCON_LOG_ERROR_STREAM("Task " << id
                    << " still unwinding at shutdown deadline. Check the saved bytes before resuming.");
            }
        };

#ifdef FALCON_HAS_SQLITE3
        auto stop_persistence = [&checkpoints]() {
            if (!checkpoints) return;
            if (!checkpoints->drain(std::chrono::seconds(5))) {
                FALCON_LOG_ERROR_STREAM("Incomplete persistence. Check the task database before restart.");
                for (const auto id : checkpoints->outstanding()) {
                    FALCON_LOG_ERROR_STREAM("Check task " << id << " against its last durable checkpoint");
                }
            }
            checkpoints->shutdown();
        };
#else
        auto stop_persistence = []() {};
#endif

        // Start RPC server if enabled
        std::unique_ptr<falcon::daemon::rpc::JsonRpcServer> rpc_server;
        // 回收站（todo UI-DL-011）：软删除暂存区落在 daemon 所在机器的
        // 配置目录；启动即清理超过保留期的条目（falcon.trashTask 时还会
        // 再清一次——保留期常量在此，测试可自定时刻驱动到期路径）
        constexpr int kTrashRetentionDays = 30;
        falcon::TrashStore trash_store(
            falcon::daemon::get_default_config_dir() + "/falcon-trash");
        trash_store.purge_expired(
            kTrashRetentionDays,
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());

        // Web 端目录浏览（todo NAS-011）：下载根缺省 = 进程工作目录
        //（下载任务相对输出基准——compose 容器里即 --working-dir 指向
        // 的 /downloads 卷）；显式 browse.downloads_dir 优先（"~/" 展开
        // 已在配置解析期完成）
        std::vector<falcon::daemon::rpc::BrowseStorageDef> browse_defs;
        for (const auto& entry : browse_config.storages) {
            falcon::daemon::rpc::BrowseStorageDef def;
            def.name = entry.name;
            def.type = entry.type;
            def.endpoint = entry.endpoint;
            def.username = entry.username;
            def.password = entry.password;
            def.access_key = entry.access_key;
            def.secret_key = entry.secret_key;
            def.region = entry.region;
            def.bucket = entry.bucket;
            def.timeout_seconds = entry.timeout_seconds;
            browse_defs.push_back(std::move(def));
        }
        falcon::daemon::rpc::BrowseService browse_service(
            browse_config.downloads_dir.empty()
                ? std::filesystem::current_path().generic_string()
                : browse_config.downloads_dir,
            std::move(browse_defs));

        // 资源搜索（falcon.search）：仅在 search.enabled=true 时装配注入，
        // 默认关不向第三方搜索站发任何外网请求。engines_path 缺省 = 配置
        // 目录 engines.json（与桌面发现页同一份）。本地域后端用任务历史
        // （task_storage，无 SQLite 时为空该域返回空集）、云盘域后端用
        // BrowseService（已配置存储）。须活到 RPC 服务停止。
        std::unique_ptr<falcon::daemon::rpc::SearchService> search_service;
        if (search_config.enabled) {
            const std::string engines_path = search_config.engines_path.empty()
                ? falcon::daemon::get_default_config_dir() + "/engines.json"
                : search_config.engines_path;
            search_service =
                std::make_unique<falcon::daemon::rpc::SearchService>(
                    engines_path,
#ifdef FALCON_HAS_SQLITE3
                    task_storage.get(),
#else
                    nullptr,
#endif
                    &browse_service);
        }

        // Web 端设备配对（todo NAS-012）：配对码会话 + 已配对设备台账
        // 落在 daemon 所在机器的配置目录（falcon-pairing.json）
        falcon::daemon::rpc::PairingService pairing_service(
            falcon::daemon::get_default_config_dir() + "/falcon-pairing.json");
        // 本端对外基址（UI-D2D-001 临时寻址的「自报」源）：bind 0.0.0.0
        // 时如实自报 127.0.0.1（跨机寻址待 DDC-003a 信令候选交换）
        const std::string self_endpoint_base =
            (rpc_config.bind_address.empty() ||
                     rpc_config.bind_address == "0.0.0.0"
                 ? "127.0.0.1"
                 : rpc_config.bind_address)
                .append(1, ':')
                .append(std::to_string(rpc_config.listen_port));
        // 发起侧泵缝（DDC-004a）：pairEnter 的协议帧经 JSON-RPC 投到
        // 对端 daemon 的 falcon.pairExchange（免 token；授权 = 一次性
        // 码知识）。对端基址容忍 host:port / http://host:port 形态，
        // 统一拼 /jsonrpc 端点；每帧一个短连接客户端（泵调用频率 =
        // 协议帧数，个位数）。params[1] 随帧自报本端基址：应答侧完成
        // 入册时存台账（UI-D2D-001 回帧寻址）
        pairing_service.set_pair_pump(
            [&self_endpoint_base](const std::string& base_url,
                                  const std::string& frame_hex)
                -> falcon::daemon::rpc::RpcDispatchOutcome {
                std::string base = base_url;
                if (base.rfind("http://", 0) != 0) base = "http://" + base;
                while (!base.empty() && base.back() == '/') base.pop_back();
                const std::string endpoint =
                    base.size() >= 8 && base.compare(base.size() - 8, 8, "/jsonrpc") == 0
                        ? base
                        : base + "/jsonrpc";
                falcon::daemon::rpc::JsonRpcClientConfig config;
                config.url = endpoint;
                config.secret.clear();
                config.timeout_seconds = 10;
                falcon::daemon::rpc::JsonRpcClient client(config);
                falcon::daemon::rpc::JsonRpcError err;
                auto result = client.call(
                    "falcon.pairExchange",
                    nlohmann::json::array({frame_hex, self_endpoint_base}), &err);
                if (!result) {
                    return falcon::daemon::rpc::RpcDispatchFailure{
                        err.code, err.message};
                }
                return *result;
            });
        // 设备连接状态（todo DDC-005a）：台账（配对）同源清单 + 真实
        // UDP 回声探活 + 渠道观察缝
        falcon::daemon::rpc::DeviceConnectionService device_connection_service;
        device_connection_service.set_pairing_service(&pairing_service);
        // UI-D2D-001 在线探针：按台账 endpoint 发一次短超时 RPC ping
        //（system.listMethods），desktop 设备选择器以此判「在线/离线」
        device_connection_service.set_rpc_probe(
            [](const std::string& endpoint) {
                std::string base = endpoint;
                if (base.rfind("http://", 0) != 0) base = "http://" + base;
                while (!base.empty() && base.back() == '/') base.pop_back();
                const std::string url =
                    base.size() >= 8 && base.compare(base.size() - 8, 8, "/jsonrpc") == 0
                        ? base
                        : base + "/jsonrpc";
                falcon::daemon::rpc::JsonRpcClientConfig config;
                config.url = url;
                config.secret.clear();
                config.timeout_seconds = 2;
                falcon::daemon::rpc::JsonRpcClient client(config);
                falcon::daemon::rpc::JsonRpcError err;
                return client.call("system.listMethods", nlohmann::json::array(),
                                   &err)
                    .has_value();
            });
        // 设备传送（todo DDC-005b）：台账单一事实源。传输缝 = RPC 帧泵
        //（UI-D2D-001 临时传输面；DDC-002b 设备通道落地后换装）
        falcon::daemon::rpc::TransferService transfer_service(
            falcon::daemon::rpc::TransferService::Config{
                {}, {}, 30,
                falcon::daemon::get_default_config_dir() + "/received"});
        falcon::daemon::rpc::RpcTransferTransport rpc_transfer_transport(
            falcon::daemon::rpc::RpcTransferTransport::Deps{
                self_endpoint_base,
                [&pairing_service](const std::string& device_id)
                    -> std::string {
                    // 台账寻址（UI-D2D-001 临时；配对期双向学到的基址）
                    for (const auto& d : pairing_service.devices()) {
                        if (d.id == device_id) return d.endpoint;
                    }
                    return {};
                },
                [&transfer_service](const std::vector<std::uint8_t>& frame) {
                    transfer_service.enqueue_inbound(frame);
                },
                [](const std::string& endpoint, const std::string& frame_hex,
                   const std::string& self_base)
                    -> falcon::daemon::rpc::RpcDispatchOutcome {
                    // 出站帧泵：POST 对端 falcon.transferFrame（token 闸
                    // 按对端配置如实裁决；失败由引擎看门狗收口）。基址
                    // 归一化与 pair 泵同形
                    std::string base = endpoint;
                    if (base.rfind("http://", 0) != 0) base = "http://" + base;
                    while (!base.empty() && base.back() == '/') base.pop_back();
                    const std::string url =
                        base.size() >= 8
                                && base.compare(base.size() - 8, 8, "/jsonrpc") == 0
                            ? base
                            : base + "/jsonrpc";
                    falcon::daemon::rpc::JsonRpcClientConfig config;
                    config.url = url;
                    config.secret.clear();
                    config.timeout_seconds = 10;
                    falcon::daemon::rpc::JsonRpcClient client(config);
                    falcon::daemon::rpc::JsonRpcError err;
                    auto result = client.call(
                        "falcon.transferFrame",
                        nlohmann::json::array({frame_hex, self_base}), &err);
                    if (!result) {
                        return falcon::daemon::rpc::RpcDispatchFailure{
                            err.code, err.message};
                    }
                    return *result;
                }});
        transfer_service.bind_transport(&rpc_transfer_transport.transport());
        // 路由登记缝：transfer id → 对端台账 endpoint（出站帧的寻址源）
        transfer_service.set_submit_observer(
            [&rpc_transfer_transport](const std::string& id,
                                      const std::string& device_id) {
                rpc_transfer_transport.observe_submit(id, device_id);
            });
        if (enable_rpc) {
#ifdef FALCON_HAS_SQLITE3
            rpc_server = std::make_unique<falcon::daemon::rpc::JsonRpcServer>(&engine, rpc_config, task_storage.get());
#else
            rpc_server = std::make_unique<falcon::daemon::rpc::JsonRpcServer>(&engine, rpc_config, nullptr);
#endif
            rpc_server->set_trash_store(&trash_store);
            // falcon.listDir / listStorages / listStorageDir（NAS-011）
            rpc_server->set_browse_service(&browse_service);
            // falcon.search：仅 search.enabled=true 时注入（未注入报 -32603）
            if (search_service) {
                rpc_server->set_search_service(search_service.get());
            }
            // falcon.pairStart / pairStatus / pairConfirm / pairCancel /
            // pairRemoveDevice（NAS-012）
            rpc_server->set_pairing_service(&pairing_service);
            // falcon.connectionStatus / connectionProbe（DDC-005a）
            rpc_server->set_device_connection_service(&device_connection_service);
            // falcon.transferSubmit / transferStatus / transferCancel（DDC-005b）
            rpc_server->set_transfer_service(&transfer_service);
            // falcon.transferFrame（UI-D2D-001 临时传输面入站）
            rpc_server->set_transfer_transport(&rpc_transfer_transport);
            // 按设备能力门（DDC-008b/008c）：设备表模式（ACC-SRV-006）下
            // 验签身份先经 falcon.accountBind 本机设备表放行，这里叠加
            // DevicePermissionStore 授权表。
            // 只在设备表模式挂门——见下方 FALCON_HAS_ACCOUNT 分支：
            // 配了账号服务地址 + 服务令牌才算是设备表模式。单机本地
            // daemon（没配账号服务、没配对设备）不挂门，否则
            // DevicePermissionStore 是 default-deny（非法/空 peer 直接拒），
            // 本地 CLI 与集成测试连 falcon.task.get 都拿 -32002
            // "Device unauthorized"。35aa30f 曾无条件挂门，就是这样把
            // MainIntegrationTest.RestoreDownloadingTaskAutoStarts 和
            // ShutdownDrainsActiveDownloadTask 打成红的。
            device_registry =
                std::make_unique<falcon::daemon::rpc::DeviceRegistryService>(
                    falcon::daemon::get_default_config_dir() +
                    "/falcon-device-registry.json");
#ifdef FALCON_HAS_ACCOUNT
            // 强身份门（ACC-SRV-006）：配了账号服务地址 + 服务令牌才设岗；
            // 设岗后 X-Falcon-Device 须为签名声明（本地验签 + lookup 归属）；
            // 设备表（falcon.accountBind 增删）非空时能力面按本表放行
            if (!account_gate_config.url.empty() &&
                !account_gate_config.service_token.empty()) {
                {
                    falcon::daemon::rpc::DeviceRegistryService* registry =
                        device_registry.get();
                    rpc_server->set_capability_gate(
                        [registry](const std::string& peer,
                                   falcon::net::DeviceCapability cap) {
                            return registry->check_permission(peer, cap);
                        });
                }
                strong_identity_owner =
                    falcon::accountd::DeviceClaimVerifier::from_core(
                        account_gate_config.url,
                        account_gate_config.service_token,
                        account_gate_config.timeout_ms);
                account_device_store =
                    std::make_unique<falcon::daemon::rpc::AccountDeviceStore>(
                        account_gate_config.devices_file.empty()
                            ? falcon::daemon::get_default_config_dir() +
                                  "/falcon-account-devices.json"
                            : account_gate_config.devices_file);
                rpc_server->set_account_device_store(account_device_store.get());
                falcon::accountd::DeviceClaimVerifier* verifier =
                    strong_identity_owner.get();
                rpc_server->set_strong_identity_verifier(
                    [verifier](const std::string& header) {
                        const auto caller = verifier->verify_header(header);
                        return caller ? caller->device_id : std::string{};
                    });
            }
#endif
            // falcon.daemon.shutdown/shutdown → 走正常停机流程（排水 + 落库）
            rpc_server->set_shutdown_handler([&daemon_manager]() { daemon_manager.request_stop(); });
#ifdef FALCON_HAS_SWARM
            // P2SP swarm RPC（§16.5）。announcer 为空时 status 返回禁用
            // 快照；setShare 在空位上 enabled=true 现场热启用（与 SIGHUP
            // 热启用同路径），空位 + enabled=false 为幂等成功
            auto swarm_status_json = [&swarm_announcer, &swarm_guard]() -> nlohmann::json {
                std::lock_guard<std::mutex> lock(*swarm_guard);
                if (!swarm_announcer) {
                    return nlohmann::json{{"enabled", false},
                                          {"registered", false},
                                          {"node_id", ""},
                                          {"session", ""},
                                          {"announced_count", 0},
                                          {"queue_depth", 0}};
                }
                const auto snap = swarm_announcer->status();
                return nlohmann::json{{"enabled", snap.enabled},
                                      {"registered", snap.registered},
                                      {"node_id", snap.node_id},
                                      {"session", snap.session},
                                      {"announced_count", snap.announced_count},
                                      {"queue_depth", snap.queue_depth}};
            };
            rpc_server->set_swarm_status_handler(swarm_status_json);
            rpc_server->set_swarm_share_handler(
                [&swarm_announcer, &p2sp_config, &swarm_guard,
                 &hot_enable_announcer, &swarm_status_json,
                 &sync_data_service](bool enabled) -> falcon::daemon::rpc::RpcDispatchOutcome {
                    bool have = false;
                    falcon::daemon::P2spConfig snapshot;
                    {
                        std::lock_guard<std::mutex> lock(*swarm_guard);
                        have = (swarm_announcer != nullptr);
                        if (have) {
                            swarm_announcer->set_share_enabled(enabled);
                        } else {
                            // 基线读经护栏（SIGHUP 采纳基线的写侧同锁）
                            snapshot = p2sp_config;
                        }
                    }
                    if (!have && enabled) {
                        snapshot.share.enabled = true;
                        if (!hot_enable_announcer(snapshot)) {
                            return falcon::daemon::rpc::RpcDispatchFailure{
                                1, "Failed to start swarm announcer"};
                        }
                    }
                    // 数据服务与生效位同步（start 幂等；stop 对未运行服务
                    // 是无操作——热启用路径已在内部起听）
                    sync_data_service(enabled);
                    return swarm_status_json();
                });
#endif
            if (!rpc_server->start()) {
                std::cerr << "Failed to start JSON-RPC server\n";
                return 1;
            }
            FALCON_LOG_INFO_STREAM("JSON-RPC server started on "
                          << rpc_config.bind_address << ":" << rpc_config.listen_port);
        } else {
            FALCON_LOG_INFO_STREAM("RPC disabled (start with --enable-rpc)");
        }

        // Run main loop；stop 回调在收到停止信号/服务停止时执行
        falcon::daemon::DaemonLifecycle lifecycle({
            // Disable new swarm work before draining workers that may still
            // hold snapshots of these providers.
            [&engine] { engine.set_pull_source_provider({}); },
            [&engine] { engine.set_segment_bitmap_store({}); },
            [&rpc_server] { if (rpc_server) rpc_server->stop(); },
            [&sync_data_service] { sync_data_service(false); },
            drain_engine,
            stop_persistence,
        });
        daemon_manager.run(
            [&lifecycle]() { lifecycle.shutdown(); },
            [&]() {
                // Reload callback：重读 daemon.json，热更认证项，其余告警需重启。
                // 失败时保持现有配置继续运行（区别于启动时的硬失败）。
                if (active_conf_path.empty()) {
                    FALCON_LOG_INFO_STREAM("Config reload skipped: no config file in use");
                    return;
                }

                falcon::daemon::rpc::JsonRpcServerConfig new_rpc = rpc_config;
                falcon::daemon::DaemonConfig new_daemon = daemon_config;
                falcon::daemon::DownloadConfig new_download = download_config;
                falcon::daemon::P2spConfig new_p2sp = p2sp_config;
                falcon::daemon::BrowseConfig new_browse = browse_config;
                falcon::daemon::AccountGateConfig new_account_gate =
                    account_gate_config;
                falcon::daemon::SearchConfig new_search = search_config;
                std::string new_task_db = task_db_path;
                bool new_enable_rpc = enable_rpc;
                bool new_run_as_daemon = run_as_daemon;
                const auto result = falcon::daemon::apply_config_file(
                    active_conf_path, new_rpc, new_daemon, new_task_db,
                    new_enable_rpc, new_run_as_daemon, new_download, new_p2sp,
                    new_browse, new_account_gate, new_search);
                if (!result.ok) {
                    FALCON_LOG_WARN_STREAM("Config reload failed, keeping current config: "
                                         << result.error);
                    return;
                }
                for (const auto& warning : result.warnings) {
                    FALCON_LOG_WARN_STREAM("Config reload: " << warning);
                }

                // 可热更：RPC 认证（对后续请求立即生效；secret 不落日志）
                if (rpc_server &&
                    (new_rpc.secret != rpc_config.secret ||
                     new_rpc.allow_origin_all != rpc_config.allow_origin_all)) {
                    rpc_server->update_auth(new_rpc.secret, new_rpc.allow_origin_all);
                    FALCON_LOG_INFO_STREAM("RPC auth settings updated (applied immediately)");
                }

                // 可热更：下载参数（引擎 setter 运行时可调；optional 语义下
                // 节值未变则不动引擎，变了的键重新应用）
                if (new_download.max_concurrent_tasks != download_config.max_concurrent_tasks ||
                    new_download.max_overall_speed_limit != download_config.max_overall_speed_limit) {
                    if (new_download.max_concurrent_tasks) {
                        engine.set_max_concurrent_tasks(*new_download.max_concurrent_tasks);
                    }
                    if (new_download.max_overall_speed_limit) {
                        engine.set_global_speed_limit(*new_download.max_overall_speed_limit);
                    }
                    FALCON_LOG_INFO_STREAM("Download settings updated (applied immediately)");
                }

                // 可热更：P2SP share（§16.5：share.* 全热更；生效位翻关
                // → announcer 内全量 retract + 清活跃表）。announcer 未
                // 启动而配置翻开 → 现场构建（热启用）
                if (new_p2sp.share.enabled != p2sp_config.share.enabled ||
                    new_p2sp.share.mode != p2sp_config.share.mode ||
                    new_p2sp.share.one_way != p2sp_config.share.one_way ||
                    new_p2sp.share.ttl_s != p2sp_config.share.ttl_s ||
                    new_p2sp.share.hash_delay_s != p2sp_config.share.hash_delay_s ||
                    new_p2sp.share.announce_mirrors != p2sp_config.share.announce_mirrors) {
                    bool have_announcer = false;
                    {
                        std::lock_guard<std::mutex> lock(*swarm_guard);
                        have_announcer = (swarm_announcer != nullptr);
                        if (have_announcer) {
                            swarm_announcer->apply_share(new_p2sp.share);
                        }
                    }
                    if (have_announcer) {
                        FALCON_LOG_INFO_STREAM("P2SP share settings updated (applied immediately)");
                    } else if (new_p2sp.share.enabled) {
                        if (hot_enable_announcer(new_p2sp)) {
                            FALCON_LOG_INFO_STREAM("P2SP share announcer started on reload");
                        }
                    }
                    // 数据服务与生效位同步（热启用路径已在内部起听，
                    // 此处幂等；翻关路径停听）
                    sync_data_service(new_p2sp.share.enabled);
                }
                // rendezvous 接入参数变化需重启（SwarmClient 连接在工厂
                // 构造期装配，不热更）
                if (new_p2sp.rendezvous.host != p2sp_config.rendezvous.host ||
                    new_p2sp.rendezvous.port != p2sp_config.rendezvous.port ||
                    new_p2sp.rendezvous.server_token != p2sp_config.rendezvous.server_token ||
                    new_p2sp.rendezvous.group_token != p2sp_config.rendezvous.group_token ||
                    new_p2sp.rendezvous.advertise_addr != p2sp_config.rendezvous.advertise_addr ||
                    new_p2sp.rendezvous.advertise_direct !=
                        p2sp_config.rendezvous.advertise_direct) {
                    FALCON_LOG_WARN_STREAM("Config reload: p2sp.rendezvous settings changed, "
                                         "restart required to apply");
                }

                // 需重启：监听、存储、守护化相关
                if (new_enable_rpc != enable_rpc ||
                    new_rpc.listen_port != rpc_config.listen_port ||
                    new_rpc.bind_address != rpc_config.bind_address) {
                    FALCON_LOG_WARN_STREAM("Config reload: RPC listen settings changed, "
                                         "restart required to apply");
                }
                if (new_rpc.mcp_enabled != rpc_config.mcp_enabled) {
                    FALCON_LOG_WARN_STREAM("Config reload: rpc mcp settings changed, "
                                         "restart required to apply");
                }
                if (new_task_db != task_db_path) {
                    FALCON_LOG_WARN_STREAM("Config reload: task_db_path changed, "
                                         "restart required to apply");
                }
                // 需重启：Web 端目录浏览（浏览根与浏览器实例缓存在服务
                // 构造期定型，SIGHUP 不重建）
                if (new_browse.downloads_dir != browse_config.downloads_dir
                    || new_browse.storages.size() != browse_config.storages.size()) {
                    FALCON_LOG_WARN_STREAM("Config reload: browse settings changed, "
                                         "restart required to apply");
                }
                // 需重启：强身份门（验签器在启动期装配）
                if (new_account_gate.url != account_gate_config.url ||
                    new_account_gate.service_token !=
                        account_gate_config.service_token ||
                    new_account_gate.timeout_ms !=
                        account_gate_config.timeout_ms ||
                    new_account_gate.devices_file !=
                        account_gate_config.devices_file) {
                    FALCON_LOG_WARN_STREAM("Config reload: account gate settings changed, "
                                         "restart required to apply");
                }
                if (new_run_as_daemon != run_as_daemon ||
                    new_daemon.pid_file != daemon_config.pid_file ||
                    new_daemon.working_dir != daemon_config.working_dir ||
                    new_daemon.log_file != daemon_config.log_file) {
                    FALCON_LOG_WARN_STREAM("Config reload: daemon settings changed, "
                                         "restart required to apply");
                }

                // 采纳为新基线，下一次重载据此对比
                rpc_config = new_rpc;
                daemon_config = new_daemon;
                download_config = new_download;
                {
                    // p2sp 基线被 falcon.swarm.setShare 处理器并发快照读
                    std::lock_guard<std::mutex> lock(*swarm_guard);
                    p2sp_config = new_p2sp;
                }
                task_db_path = new_task_db;
                enable_rpc = new_enable_rpc;
                run_as_daemon = new_run_as_daemon;
                browse_config = new_browse;
                account_gate_config = new_account_gate;
                FALCON_LOG_INFO_STREAM("Configuration reloaded from " << active_conf_path);
            }
        );

        return 0;
    } catch (const std::exception& e) {
        std::cerr << "Fatal: " << e.what() << "\n";
        return 1;
    }
}
