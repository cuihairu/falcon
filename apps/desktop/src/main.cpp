/**
 * @file main.cpp
 * @brief Falcon Desktop 应用入口
 * @author Falcon Team
 * @date 2025-12-27
 */

#include <QApplication>
#include <QAbstractNativeEventFilter>
#include <QIcon>
#include <QFont>
#include <QTimer>
#include "utils/ui_fonts.hpp"
#include <QTranslator>
#include <QLibraryInfo>
#include <QStandardPaths>
#include <QLocale>
#include <QCoreApplication>
#include <QVariant>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/drives/plugin_loader.hpp>
#include <falcon/protocols/host_api.hpp>
#include <falcon/thread_watchdog.hpp>
#include <falcon/crash_reporter.hpp>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "main_window.hpp"
#include "services/diagnostics_store.hpp"
#include "services/diagnostics_uploader.hpp"
#include "services/localsend_transfer_service.hpp"
#include "utils/deep_link.hpp"
#include "utils/single_instance.hpp"

namespace {

QString extract_falcon_url_from_argv(const QStringList& args)
{
    for (const auto& arg : args) {
        if (arg.startsWith("falcon://", Qt::CaseInsensitive) || arg.startsWith("falcon:", Qt::CaseInsensitive)) {
            return arg;
        }
    }
    return {};
}

/// 「此电脑」Falcon 入口等外部唤起携带的 `--page <route>` 参数
QString extract_page_route_from_argv(const QStringList& args)
{
    for (int i = 0; i + 1 < args.size(); ++i) {
        if (args.at(i) == QStringLiteral("--page")) {
            return args.at(i + 1);
        }
    }
    return {};
}

/// Reset the watchdog baseline when the OS resumes from suspend. Without this
/// a sleep/wake gap can be mistaken for a main-thread freeze.
class WatchdogWakeFilter final : public QAbstractNativeEventFilter
{
public:
    explicit WatchdogWakeFilter(falcon::ThreadWatchdog& watchdog)
        : watchdog_(watchdog)
    {
    }

#if defined(_WIN32)
    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr*) override
    {
        if (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG") {
            const auto* msg = static_cast<const MSG*>(message);
            if (msg && msg->message == WM_POWERBROADCAST &&
                msg->wParam == PBT_APMRESUMEAUTOMATIC) {
                watchdog_.reset_baseline();
            }
        }
        return false;
    }
#else
    bool nativeEventFilter(const QByteArray&, void*, qintptr*) override
    {
        return false;
    }
#endif

private:
    falcon::ThreadWatchdog& watchdog_;
};

} // namespace

int main(int argc, char* argv[])
{
    // 启动自检：列出编译期启用的内置协议
    const auto builtin_protocols = falcon::describe_builtin_protocols();
    if (builtin_protocols.empty()) {
        std::fprintf(stderr, "Falcon: no protocol handlers compiled in\n");
    }

    QApplication app(argc, argv);
    app.setApplicationName("Falcon");
    app.setApplicationVersion("0.1.0");
    app.setOrganizationName("FalconTeam");

    // DIAG-001: install the local crash handler before protocol/plugin work.
    // A missing handler is non-fatal by design.
    falcon::CrashReporterConfig crash_config;
    crash_config.report_directory = falcon::desktop::DiagnosticsPolicy::default_directory();
    crash_config.handler_path =
        std::filesystem::path(app.applicationDirPath().toStdString()) /
        "falcon-crash-handler.exe";
    crash_config.process_name = "falcon-desktop";
    std::string crash_error;
    (void)falcon::install_crash_reporter(crash_config, &crash_error);

    // Hidden DIAG-001 self-test: verify the real desktop process can write a
    // readable local crash report without touching the running user session.
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--crash-test") {
#ifdef _WIN32
            ::RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
#endif
            std::abort();
        }
    }

    const auto diagnostics_policy = falcon::desktop::DiagnosticsPolicy::from_settings();
    std::string cleanup_error;
    (void)falcon::cleanup_crash_reports(
        crash_config.report_directory,
        diagnostics_policy.retention_days,
        diagnostics_policy.max_total_mb,
        &cleanup_error);
    app.setProperty("falcon_diagnostics_stall_enabled",
                    diagnostics_policy.stall_monitoring_enabled);

    // DIAG-006: opt-in summary uploader. It stays inert unless the persisted
    // policy has an explicit authorization and a valid service endpoint.
    auto* diagnostics_uploader = new falcon::desktop::DiagnosticsUploader(
        nullptr, falcon::desktop::DiagnosticsPolicy::default_directory(), &app);
    falcon::desktop::DiagnosticsUploadConfig upload_config;
    upload_config.enabled = diagnostics_policy.auto_send_summary_enabled;
    upload_config.endpoint = diagnostics_policy.upload_endpoint;
    upload_config.install_id = diagnostics_policy.install_id;
    diagnostics_uploader->configure(upload_config);
    app.setProperty("falcon_diagnostics_uploader",
                    QVariant::fromValue<QObject*>(diagnostics_uploader));

    // LAN-003: LocalSend v2 sender. HTTPS announcements are displayed but not
    // used until their certificate fingerprint can be verified.
    auto* localsend_transfer = new falcon::desktop::LocalSendTransferService(nullptr, &app);
    app.setProperty("falcon_localsend_transfer",
                    QVariant::fromValue<QObject*>(localsend_transfer));

    falcon::desktop::install_ui_fonts(app);

    // DIAG-003: main-loop heartbeat and off-thread stall sampling. The long
    // suspend/resume gap is ignored by the watchdog baseline reset.
    falcon::ThreadWatchdog watchdog(std::chrono::milliseconds(2000),
                                    std::chrono::milliseconds(5000));
#ifdef _WIN32
    const std::uint64_t native_thread_id = static_cast<std::uint64_t>(::GetCurrentThreadId());
#else
    const std::uint64_t native_thread_id = 0;
#endif
    watchdog.start(native_thread_id);
    WatchdogWakeFilter wake_filter(watchdog);
    app.installNativeEventFilter(&wake_filter);
    QObject::connect(&app, &QGuiApplication::applicationStateChanged, &app,
                     [&watchdog](Qt::ApplicationState state) {
                         if (state == Qt::ApplicationSuspended ||
                             state == Qt::ApplicationActive) {
                             watchdog.reset_baseline();
                         }
                     });
    QTimer heartbeat;
    heartbeat.setInterval(100);
    QObject::connect(&heartbeat, &QTimer::timeout, &app, [&watchdog] {
        watchdog.heartbeat();
    });
    heartbeat.start();
    QTimer watchdog_drain;
    watchdog_drain.setInterval(2000);
    QObject::connect(&watchdog_drain, &QTimer::timeout, &app,
                     [&watchdog, diagnostics_uploader] {
        const bool report_enabled =
            QCoreApplication::instance()
                ->property("falcon_diagnostics_stall_enabled").toBool();
        auto policy = falcon::desktop::DiagnosticsPolicy::from_settings();
        policy.stall_monitoring_enabled = report_enabled;
        for (const auto& event : watchdog.take_events()) {
            std::fprintf(stderr,
                         "Falcon: main thread stalled %lld ms (stack %s)\n",
                         static_cast<long long>(event.duration.count()),
                         event.stack_sampled ? "sampled" : "unavailable");
            if (!report_enabled) continue;
            const std::string summary =
                "main thread stalled " + std::to_string(event.duration.count()) + " ms";
            const auto report_id =
                falcon::desktop::DiagnosticsStore::append_stall_report(
                    falcon::desktop::DiagnosticsPolicy::default_directory(),
                    policy, summary, event.stack_frames);
            if (!report_id.empty()) {
                diagnostics_uploader->enqueue_report(
                    QString::fromStdString(report_id));
            }
        }
    });
    watchdog_drain.start();

    // 在加载任何 Drives 插件之前注入宿主服务表（含协议层 HTTP 能力），
    // 第三方插件经 falcon_plugin_set_host 收到后即可调用内核协议。
    falcon::drives::PluginLoader::set_host_api(falcon::protocols::host_api());

    const QString falcon_arg = extract_falcon_url_from_argv(app.arguments());
    const QString deep_link_url = falcon_arg.isEmpty()
        ? QString()
        : falcon::desktop::falcon_deep_link_url(falcon_arg);
    const QString page_route = extract_page_route_from_argv(app.arguments());
    falcon::desktop::SingleInstance single_instance(
        QStringLiteral("falcon-desktop"),
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    if (!single_instance.error_string().isEmpty()) {
        const QByteArray error = single_instance.error_string().toLocal8Bit();
        std::fprintf(stderr, "Falcon: could not start single-instance service: %s\n",
                     error.constData());
        return 1;
    }
    if (!single_instance.is_primary()) {
        // 「此电脑」入口等 --page 唤起：转发页面路由标记给主实例
        const QString message = !page_route.isEmpty()
            ? QStringLiteral("falcon-page:") + page_route
            : deep_link_url;
        if (single_instance.forward_to_primary(message)) {
            return 0;
        }
        std::fprintf(stderr,
                     "Falcon: another instance is running but could not be reached\n");
        return 1;
    }

    // Use the Falcon brand logo for the application window and taskbar.
    app.setWindowIcon(QIcon(":/icons/falcon.svg"));

    // Qt base translations (widgets, dialogs, etc)
    QTranslator qt_translator;
    const QString locale = QLocale::system().name(); // e.g. zh_CN
    (void)qt_translator.load("qtbase_" + locale, QLibraryInfo::path(QLibraryInfo::TranslationsPath));
    app.installTranslator(&qt_translator);

    // App translations (optional; may not exist in dev builds)
    QTranslator app_translator;
    if (!app_translator.load(":/i18n/falcon_desktop_" + locale + ".qm")) {
        (void)app_translator.load("falcon_desktop_" + locale, QCoreApplication::applicationDirPath() + "/i18n");
    }
    app.installTranslator(&app_translator);

    falcon::desktop::MainWindow window;
    QObject::connect(&single_instance, &falcon::desktop::SingleInstance::message_received,
                     &window, [&window](const QString& url) {
        if (window.isMinimized() || !window.isVisible()) {
            window.showNormal();
        }
        window.raise();
        window.activateWindow();
        if (url.startsWith(QStringLiteral("falcon-page:"))) {
            window.open_page_route(url.mid(QStringLiteral("falcon-page:").size()));
        } else if (!url.isEmpty()) {
            window.open_url(url);
        }
    });
    window.show();

    // 主实例启动即携带 --page（如「此电脑」入口）：首帧后打开目标页
    if (!page_route.isEmpty()) {
        QMetaObject::invokeMethod(&window, [&window, page_route]() {
            window.open_page_route(page_route);
        }, Qt::QueuedConnection);
    }

    // Optional: handle `falcon://add?url=...` deep-link
    if (!deep_link_url.isEmpty()) {
        QMetaObject::invokeMethod(&window, [deep_link_url, &window]() {
            window.open_url(deep_link_url);
        }, Qt::QueuedConnection);
    }

    const int result = app.exec();
    watchdog.stop();
    falcon::shutdown_crash_reporter();
    return result;
}
