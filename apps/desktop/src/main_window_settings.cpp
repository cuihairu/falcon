#include "main_window.hpp"
#include "platform/file_manager_entry.hpp"
#include "widgets/top_bar.hpp"
#include "widgets/status_bar.hpp"
#include "widgets/speed_float_widget.hpp"
#include "widgets/toast_host.hpp"
#include "widgets/tray_menu.hpp"
#include "navigation/sidebar.hpp"
#include "pages/download_page.hpp"
#include "pages/communication_pages.hpp"
#include "pages/upload_page.hpp"
#include "pages/download_stats_page.hpp"
#include "pages/cloud_page.hpp"
#include "pages/discovery_page.hpp"
#include "pages/trash_page.hpp"
#include "pages/settings_page.hpp"
#include "pages/device_pages.hpp"
#include "pages/social_pages.hpp"
#include "dialogs/add_download_dialog.hpp"
#include "dialogs/flow_dialogs.hpp"
#include "dialogs/nas_tasks_dialog.hpp"
#include "services/nas_claim_signer.hpp"
#include "services/group_key_service.hpp"
#include "utils/clipboard_monitor.hpp"
#include "utils/url_detector.hpp"
#include "utils/theme_manager.hpp"
#include "utils/status_style.hpp"
#include "ipc/http_server.hpp"
#include "services/autostart.hpp"
#include "services/download_service.hpp"
#include "services/download_backend.hpp"
#include "services/diagnostics_store.hpp"
#include "services/diagnostics_uploader.hpp"
#include "services/extraction_service.hpp"
#include "services/task_order.hpp"
#include "services/task_visibility.hpp"
#include "services/update_checker.hpp"
#include "utils/icon_utils.hpp"
#include "utils/format_utils.hpp"

#include <rpc/json_rpc_client.hpp>  // Falcon Daemon 节点下发（todo NAS-009）

#include <QHBoxLayout>
#include <QDateTime>
#include <QNetworkProxy>

#include <algorithm>
#include <QWidget>
#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QEvent>
#include <QMouseEvent>
#include <QResizeEvent>
#include <QWindow>
#include <QDir>
#include <QDesktopServices>
#include <QFileInfo>
#include <QMessageBox>
#include <QSettings>
#include <QScreen>
#include <QAction>
#include <QMenu>
#include <QUrl>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QFutureWatcher>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <optional>

namespace falcon::desktop {

void MainWindow::load_settings()
{
    if (!settings_page_) {
        return;
    }

    QSettings settings;
    settings.beginGroup("desktop");

    // 剪贴板监听默认开启（主流下载器语义）：首次启动（无持久化记录）
    // 即生效；用户显式关闭后按持久化值保持关闭
    settings_page_->set_clipboard_monitoring_enabled(
        settings.value("clipboard_monitoring_enabled", true).toBool());
    // Feature flags（todo F-FLAG-001）：默认全开（首次启动见完整侧栏），
    // 用户关闭的组按持久化值保持隐藏；同时把可见性直接刷到侧栏——
    // load_settings 在 setup_ui 之后跑，此时侧栏已构建完成
    const bool cross_device_feature =
        settings.value("cross_device_feature_enabled", true).toBool();
    const bool account_feature =
        settings.value("account_feature_enabled", true).toBool();
    bool file_manager_entry = platform::file_manager_entry_enabled();
    const bool requested = settings.value("file_manager_entry_enabled", file_manager_entry).toBool();
    if (platform::file_manager_entry_supported() && requested != file_manager_entry &&
        platform::set_file_manager_entry_enabled(requested)) {
        file_manager_entry = requested;
    }
    settings_page_->set_cross_device_feature_enabled(cross_device_feature);
    settings_page_->set_account_feature_enabled(account_feature);
    settings_page_->set_file_manager_entry_enabled(file_manager_entry);
    side_bar_->set_cross_device_visible(cross_device_feature);
    sync_account_navigation();
    const bool stats_bar_enabled = settings.value("stats_bar_enabled", true).toBool();
    settings_page_->set_stats_bar_enabled(stats_bar_enabled);
    sync_status_position();
    // 当前停在被关掉的组内页面时兜底跳回下载页（启动态即隐藏时
    // content_stack 默认在下载页，此分支只在用户改开关后重进时命中）
    const int current = content_stack_->currentIndex();
    if (!cross_device_feature
        && (current == MainWindow::PAGE_CROSS_DEVICE
            || current == MainWindow::PAGE_NAS_NODES
            || current == MainWindow::PAGE_NAS_WEB)) {
        content_stack_->setCurrentIndex(MainWindow::PAGE_DOWNLOAD);
    }
    if (!account_feature
        && (current == MainWindow::PAGE_ACCOUNT
            || current == MainWindow::PAGE_FRIENDS
            || current == MainWindow::PAGE_AIRDROP
            || current == MainWindow::PAGE_SHARE_GROUPS
            || current == MainWindow::PAGE_SHARE_RECORDS)) {
        content_stack_->setCurrentIndex(MainWindow::PAGE_DOWNLOAD);
    }
    settings_page_->set_clipboard_detection_delay(
        settings.value("clipboard_detection_delay_ms", 1000).toInt());
    settings_page_->set_default_download_dir(
        settings.value("default_download_dir", QDir::homePath() + "/Downloads").toString());
    settings_page_->set_max_concurrent_downloads(
        settings.value("max_concurrent_downloads", 3).toInt());
    settings_page_->set_default_connections(
        settings.value("default_connections", 4).toInt());
    settings_page_->set_connection_timeout(
        settings.value("connection_timeout_seconds", 30).toInt());
    settings_page_->set_retry_count(
        settings.value("retry_count", 3).toInt());
    settings_page_->set_task_speed_limit(
        settings.value("task_speed_limit_kb", 0).toInt());
    settings_page_->set_global_speed_limit(
        settings.value("global_speed_limit_kb", 0).toInt());
    settings_page_->set_global_upload_speed_limit(
        settings.value("global_upload_speed_limit_kb", 0).toInt());
    settings_page_->set_seed_ratio(
        settings.value("seed_ratio", 1.0).toDouble());
    settings_page_->set_seed_time_minutes(
        settings.value("seed_time_minutes", 0).toInt());
    settings_page_->set_action_when_completed(
        settings.value("action_when_completed", 3).toInt());
    settings_page_->set_completed_double_click_action(
        settings.value("completed_double_click_action", 0).toInt());
    // 自动解压全局开关（todo F-DL-EXTRACT）：持久化与读取都在
    // ExtractionService 静态面（键 extraction/），启动只回显
    settings_page_->set_auto_extract_enabled_display(
        ExtractionService::auto_extract_enabled());
    settings_page_->set_notifications_enabled(
        settings.value("notifications_enabled", true).toBool());
    settings_page_->set_sound_notifications_enabled(
        settings.value("sound_notifications_enabled", false).toBool());
    settings_page_->set_daemon_mode_enabled(
        settings.value("daemon_mode_enabled", false).toBool());
    settings_page_->set_daemon_rpc_url(
        settings.value("daemon_rpc_url", "http://127.0.0.1:6800/jsonrpc").toString());
    settings_page_->set_daemon_rpc_secret(
        settings.value("daemon_rpc_secret", "").toString());
    settings_page_->set_check_updates_on_startup_enabled(
        settings.value("check_updates_on_startup", true).toBool());
    settings_page_->set_update_channel(settings.value("update_channel", 0).toInt());
    settings_page_->set_update_interval_days(settings.value("update_interval_days", 1).toInt());
    settings_page_->set_trash_retention_days(
        settings.value("trash_retention_days", 7).toInt());
    const auto diagnostics = DiagnosticsPolicy::from_settings();
    settings_page_->set_diagnostics_crash_collection_enabled(
        diagnostics.crash_collection_enabled);
    settings_page_->set_diagnostics_stall_monitoring_enabled(
        diagnostics.stall_monitoring_enabled);
    settings_page_->set_diagnostics_auto_send_enabled(
        diagnostics.auto_send_summary_enabled);
    settings_page_->set_diagnostics_upload_endpoint(diagnostics.upload_endpoint);
    settings_page_->set_diagnostics_retention_days(diagnostics.retention_days);
    settings_page_->set_diagnostics_capacity_mb(diagnostics.max_total_mb);
    // 悬浮速度窗显示策略：三态键 float_policy 由设置页构造函数自恢复
    // （含旧布尔键 desktop/float_widget_enabled 的迁移映射），此处不再回写
    settings_page_->set_float_show_active_tasks(
        settings.value("float_show_active_tasks", true).toBool());
    settings_page_->set_float_show_total_progress(
        settings.value("float_show_total_progress", true).toBool());
    settings_page_->set_float_size_preset(
        settings.value("float_size_preset", 0).toInt()); // B21①: 默认紧凑档
    const bool float_shape_compact =
        settings.value("float_shape", QStringLiteral("compact")).toString() !=
        QStringLiteral("detail");
    settings_page_->set_float_shape_compact(float_shape_compact);
    if (speed_float_) speed_float_->setCompact(float_shape_compact);
    settings_page_->set_float_opacity_percent(
        settings.value("float_opacity_percent", 90).toInt());
    settings_page_->set_float_click_through(
        settings.value("float_click_through", false).toBool());
    // 手动排序（"3,1,2" 逗号串；无记录/全垃圾 → 空序 = id 升序默认行为）
    const QString task_order_text = settings.value("task_order", QString()).toString();
    // 任务列表视图：首次/无记录默认卡片（grid）；"table" = 用户手动切过列表
    const bool task_view_grid =
        settings.value("task_display_style", QStringLiteral("grid")).toString() !=
        QStringLiteral("table");

    settings.endGroup();

    if (download_page_) {
        download_page_->set_task_order(
            task_order::deserialize(task_order_text.toStdString()));
        download_page_->set_display_style(
            task_view_grid ? TaskDisplayStyle::Grid : TaskDisplayStyle::Table);
    }
    if (settings_page_) {
        settings_page_->set_task_view_grid(task_view_grid);
    }
}

void MainWindow::save_settings() const
{
    if (!settings_page_) {
        return;
    }

    QSettings settings;
    settings.beginGroup("desktop");
    settings.setValue("clipboard_monitoring_enabled", settings_page_->is_clipboard_monitoring_enabled());
    // Only a successful user toggle writes file_manager_entry_enabled.
    // A temporary Explorer registration failure must not overwrite intent.
    settings.setValue("clipboard_detection_delay_ms", settings_page_->get_clipboard_detection_delay());
    settings.setValue("default_download_dir", settings_page_->get_default_download_dir());
    settings.setValue("max_concurrent_downloads", settings_page_->get_max_concurrent_downloads());
    settings.setValue("default_connections", settings_page_->get_default_connections());
    settings.setValue("connection_timeout_seconds", settings_page_->get_connection_timeout());
    settings.setValue("retry_count", settings_page_->get_retry_count());
    settings.setValue("task_speed_limit_kb", settings_page_->get_task_speed_limit());
    settings.setValue("global_speed_limit_kb", settings_page_->get_global_speed_limit());
    settings.setValue("global_upload_speed_limit_kb",
                      settings_page_->get_global_upload_speed_limit());
    settings.setValue("seed_ratio", settings_page_->get_seed_ratio());
    settings.setValue("seed_time_minutes", settings_page_->get_seed_time_minutes());
    settings.setValue("action_when_completed", settings_page_->get_action_when_completed());
    settings.setValue("completed_double_click_action",
                      settings_page_->get_completed_double_click_action());
    settings.setValue("notifications_enabled", settings_page_->is_notifications_enabled());
    settings.setValue("sound_notifications_enabled", settings_page_->is_sound_notifications_enabled());
    settings.setValue("daemon_mode_enabled", settings_page_->is_daemon_mode_enabled());
    settings.setValue("daemon_rpc_url", settings_page_->get_daemon_rpc_url());
    settings.setValue("daemon_rpc_secret", settings_page_->get_daemon_rpc_secret());
    settings.setValue("check_updates_on_startup",
                      settings_page_->is_check_updates_on_startup_enabled());
    settings.setValue("update_channel", settings_page_->get_update_channel());
    settings.setValue("update_interval_days", settings_page_->get_update_interval_days());
    settings.setValue("trash_retention_days",
                      settings_page_->get_trash_retention_days());

    DiagnosticsPolicy diagnostics;
    diagnostics.crash_collection_enabled =
        settings_page_->is_diagnostics_crash_collection_enabled();
    diagnostics.stall_monitoring_enabled =
        settings_page_->is_diagnostics_stall_monitoring_enabled();
    diagnostics.auto_send_summary_enabled =
        settings_page_->is_diagnostics_auto_send_enabled();
    diagnostics.retention_days = settings_page_->get_diagnostics_retention_days();
    diagnostics.max_total_mb = settings_page_->get_diagnostics_capacity_mb();
    diagnostics.upload_endpoint = settings_page_->get_diagnostics_upload_endpoint();
    {
        const auto previous = DiagnosticsPolicy::from_settings();
        diagnostics.install_id = previous.install_id;
    }
    diagnostics.to_settings();
    DiagnosticsStore::apply_retention(DiagnosticsPolicy::default_directory(), diagnostics);
    if (QCoreApplication::instance()) {
        auto* app = QCoreApplication::instance();
        app->setProperty("falcon_diagnostics_stall_enabled",
                         diagnostics.stall_monitoring_enabled);
        if (auto* uploader = qobject_cast<DiagnosticsUploader*>(
                app->property("falcon_diagnostics_uploader").value<QObject*>())) {
            DiagnosticsUploadConfig config;
            config.enabled = diagnostics.auto_send_summary_enabled;
            config.endpoint = diagnostics.upload_endpoint;
            config.install_id = diagnostics.install_id;
            uploader->configure(config);
        }
    }
    settings.setValue("float_widget_enabled",
                      settings_page_->is_float_widget_enabled());
    settings.setValue("float_show_active_tasks",
                      settings_page_->is_float_show_active_tasks());
    settings.setValue("float_show_total_progress",
                      settings_page_->is_float_show_total_progress());
    settings.setValue("float_size_preset",
                      settings_page_->get_float_size_preset());
    settings.setValue("float_shape", settings_page_->is_float_shape_compact()
                                      ? QStringLiteral("compact")
                                      : QStringLiteral("detail"));
    settings.setValue("float_opacity_percent",
                      settings_page_->get_float_opacity_percent());
    settings.setValue("float_click_through",
                      settings_page_->is_float_click_through());
    // Feature flags (todo F-FLAG-001): the toggle handler saves these
    // immediately, but a full save must not reset an off flag to the form
    // default (load_settings then shows the group again on relaunch).
    settings.setValue("cross_device_feature_enabled",
                      settings_page_->is_cross_device_feature_enabled());
    settings.setValue("account_feature_enabled",
                      settings_page_->is_account_feature_enabled());
    settings.setValue("stats_bar_enabled", settings_page_->is_stats_bar_enabled());
    settings.endGroup();
    settings.sync();
}

void MainWindow::restore_startup_page()
{
    // 常规设置「启动时打开」：0=下载任务（默认），1=上次页面
    const QSettings settings;
    const int startup_page =
        settings.value(QStringLiteral("general/startup_page"), 0).toInt();
    if (startup_page == 1 && content_stack_) {
        const int last =
            settings.value(QStringLiteral("general/last_page_index"), 0).toInt();
        if (last >= 0 && last < content_stack_->count()) {
            content_stack_->setCurrentIndex(last);
        }
    }
    startup_restore_done_ = true;
}

void MainWindow::check_for_updates_on_startup()
{
    if (!update_check_timer_) {
        update_check_timer_ = new QTimer(this);
        update_check_timer_->setInterval(60 * 60 * 1000);
        connect(update_check_timer_, &QTimer::timeout,
                this, &MainWindow::check_for_updates_on_startup);
        update_check_timer_->start();
    }
    if (!settings_page_ || !settings_page_->is_check_updates_on_startup_enabled()) {
        return;
    }

    QSettings settings;
    settings.beginGroup("desktop");
    const int update_channel = settings_page_->get_update_channel();
    const QString last_check_key = update_channel == 1
        ? QStringLiteral("last_update_check_dev_utc")
        : QStringLiteral("last_update_check_stable_utc");
    const QDateTime last_check = settings.value(last_check_key).toDateTime();
    const int interval_days = std::clamp(settings_page_->get_update_interval_days(), 1, 30);
    if (last_check.isValid()
        && last_check.toUTC().secsTo(QDateTime::currentDateTimeUtc()) < interval_days * 86400) {
        settings.endGroup();
        return;
    }
    settings.setValue(last_check_key, QDateTime::currentDateTimeUtc());
    settings.endGroup();
    settings.sync();

    if (!update_checker_) {
        update_checker_ = new UpdateChecker(this);
        connect(update_checker_, &UpdateChecker::update_available, this,
                [this](const QString& latest, const QString& url) {
        // 启动静默检查仅托盘通知（发现页/设置页不打扰）；url 需用户
        // 自行前往设置页查看或访问 GitHub 发布页，不接入 messageClicked
        Q_UNUSED(url);
        if (system_tray_ && system_tray_->isVisible()) {
            system_tray_->showMessage(
                tr("发现新版本"),
                tr("Falcon %1 已发布，可在设置页检查更新获取发布页链接。").arg(latest),
                QSystemTrayIcon::Information, 8000);
        }
    });
    }

    update_checker_->check_for_updates(
        update_channel == 1 ? UpdateChecker::Channel::Dev : UpdateChecker::Channel::Stable);
}

void MainWindow::apply_settings_to_runtime()
{
    if (!settings_page_) {
        return;
    }

    if (clipboard_monitor_) {
        clipboard_monitor_->set_detection_delay(settings_page_->get_clipboard_detection_delay());
        clipboard_monitor_->set_enabled(settings_page_->is_clipboard_monitoring_enabled());
    }

    if (download_service_) {
        download_service_->apply_global_settings(
            static_cast<std::size_t>(settings_page_->get_max_concurrent_downloads()),
            static_cast<std::size_t>(settings_page_->get_global_speed_limit()) * 1024,
            static_cast<std::size_t>(settings_page_->get_global_upload_speed_limit()) * 1024);
        download_service_->apply_seed_defaults(
            settings_page_->get_seed_ratio(),
            static_cast<std::size_t>(settings_page_->get_seed_time_minutes()));
        download_service_->set_trash_retention_days(
            settings_page_->get_trash_retention_days());
    }

    upload_page_->set_limit(settings_page_->get_global_upload_speed_limit());
    if (speed_float_) {
        sync_float_visibility();
        speed_float_->set_show_active_tasks(
            settings_page_->is_float_show_active_tasks());
        speed_float_->set_show_total_progress(
            settings_page_->is_float_show_total_progress());
        speed_float_->set_size_preset(
            static_cast<SpeedFloatWidget::SizePreset>(
                settings_page_->get_float_size_preset()));
        speed_float_->set_opacity_percent(
            settings_page_->get_float_opacity_percent());
        speed_float_->set_click_through(
            settings_page_->is_float_click_through());
    }
}

void MainWindow::sync_float_visibility()
{
    if (!speed_float_) {
        return;
    }
    // 三态策略（ui-next 悬浮速度窗组）：0=永久关闭 / 1=总显示 /
    // 2=仅下载时显示。策略键自持久化在顶层 QSettings（float_policy），
    // 兼容旧布尔键由设置页恢复时迁移。
    const QSettings settings;
    const int policy = settings.value(QStringLiteral("float_policy"), 1).toInt();
    bool visible = policy != 0;
    if (policy == 2) {
        visible = std::any_of(
            latest_task_snapshots_.begin(), latest_task_snapshots_.end(),
            [](const auto& snap) {
                return snap.status == falcon::TaskStatus::Downloading
                       || snap.status == falcon::TaskStatus::Preparing;
            });
    }
    speed_float_->setVisible(visible);
}

void MainWindow::apply_proxy_settings()
{
    // 全局代理（ui-next 网络连接组）：应用层 QNetworkProxy。
    // 硬规则——局域网发现与 daemon RPC 走 httplib/socket 不经 Qt 网络栈，
    // 始终直连；Qt 侧（更新检查、云盘/账号 API 等）按此代理出网。
    const QSettings settings;
    const int mode = settings.value(QStringLiteral("proxy/mode"), 0).toInt();
    if (mode == 1) {
        // 系统代理：Qt 按平台设置解析
        QNetworkProxyFactory::setUseSystemConfiguration(true);
        return;
    }
    QNetworkProxyFactory::setUseSystemConfiguration(false);
    if (mode != 2) {
        QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
        return;
    }
    QNetworkProxy proxy;
    proxy.setType(settings.value(QStringLiteral("proxy/type"), 0).toInt() == 1
                      ? QNetworkProxy::Socks5Proxy
                      : QNetworkProxy::HttpProxy);
    proxy.setHostName(settings.value(QStringLiteral("proxy/host")).toString());
    proxy.setPort(static_cast<quint16>(
        settings.value(QStringLiteral("proxy/port"), 0).toInt()));
    const QString user = settings.value(QStringLiteral("proxy/user")).toString();
    if (!user.isEmpty()) {
        proxy.setUser(user);
        proxy.setPassword(
            settings.value(QStringLiteral("proxy/password")).toString());
    }
    if (proxy.hostName().isEmpty()) {
        // 手动模式但未填主机：视为不代理，避免全部请求黑洞
        QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
        return;
    }
    QNetworkProxy::setApplicationProxy(proxy);
}

} // namespace falcon::desktop
