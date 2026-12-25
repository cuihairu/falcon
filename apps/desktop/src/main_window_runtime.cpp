/**
 * @file main_window_runtime.cpp
 * @brief 主窗口实现
 * @author Falcon Team
 * @date 2025-12-27
 */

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

namespace {
constexpr quint16 kIpcPort = 51337;

/** TaskStatus → 扩展任务面板使用的 aria2 风格状态串 */
QByteArray ipc_status_text(falcon::TaskStatus status)
{
    switch (status) {
    case falcon::TaskStatus::Pending:
    case falcon::TaskStatus::Preparing:
        return "waiting";
    case falcon::TaskStatus::Downloading:
        return "active";
    case falcon::TaskStatus::Paused:
        return "paused";
    case falcon::TaskStatus::Completed:
        return "complete";
    case falcon::TaskStatus::Failed:
        return "error";
    case falcon::TaskStatus::Cancelled:
        return "removed";
    }
    return "unknown";
}

/** 序列化任务快照为 /v1/tasks 响应体（Qt JSON，含转义处理） */
QByteArray build_ipc_tasks_json(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks)
{
    QJsonArray arr;
    for (const auto& snap : tasks) {
        QJsonObject o;
        o.insert("id", static_cast<qint64>(snap.id));
        o.insert("url", QString::fromStdString(snap.url));
        o.insert("path", QString::fromStdString(snap.output_path));
        o.insert("status", QString::fromUtf8(ipc_status_text(snap.status)));
        o.insert("progress", snap.progress);
        o.insert("totalBytes", static_cast<qint64>(snap.total_bytes));
        o.insert("downloadedBytes", static_cast<qint64>(snap.downloaded_bytes));
        o.insert("speed", static_cast<qint64>(snap.speed));
        if (!snap.error_message.empty()) {
            o.insert("error", QString::fromStdString(snap.error_message));
        }
        arr.append(o);
    }
    QJsonObject root;
    root.insert("ok", true);
    root.insert("tasks", arr);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

/** 序列化全局统计为 /v1/stats 响应体 */
QByteArray build_ipc_stats_json(const falcon::daemon::rpc::GlobalStats& stats)
{
    QJsonObject root;
    root.insert("ok", true);
    root.insert("downloadSpeed", static_cast<qint64>(stats.download_speed));
    root.insert("activeTasks", static_cast<int>(stats.active_tasks));
    root.insert("waitingTasks", static_cast<int>(stats.waiting_tasks));
    root.insert("stoppedTasks", static_cast<int>(stats.stopped_tasks));
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

// 无边框窗口边缘缩放带宽度(像素)
constexpr int kResizeEdgeBand = 6;

/** 缩放边组合 → 对应的系统缩放光标形状 */
Qt::CursorShape cursor_shape_for_edges(Qt::Edges edges)
{
    if (edges == (Qt::TopEdge | Qt::LeftEdge)
            || edges == (Qt::BottomEdge | Qt::RightEdge)) {
        return Qt::SizeFDiagCursor;
    }
    if (edges == (Qt::TopEdge | Qt::RightEdge)
            || edges == (Qt::BottomEdge | Qt::LeftEdge)) {
        return Qt::SizeBDiagCursor;
    }
    if (edges & (Qt::LeftEdge | Qt::RightEdge)) {
        return Qt::SizeHorCursor;
    }
    if (edges & (Qt::TopEdge | Qt::BottomEdge)) {
        return Qt::SizeVerCursor;
    }
    return Qt::ArrowCursor;
}
} // namespace

void MainWindow::setup_clipboard_monitor()
{
    QClipboard* clipboard = QApplication::clipboard();
    clipboard_monitor_ = new ClipboardMonitor(clipboard, this);

    // 连接URL检测信号
    connect(clipboard_monitor_, &ClipboardMonitor::url_detected, this, &MainWindow::on_url_detected);

    // 默认不启动，由设置页面控制
    // clipboard_monitor_->start();
}

void MainWindow::setup_speed_float()
{
    speed_float_ = new SpeedFloatWidget(nullptr); // 独立顶层悬浮窗
    speed_float_->apply_theme(theme_manager_->current_theme());
    // 家族同样要显式喂一次：set_family() 在构造期（本方法之前）就发射过
    // family_changed，此时浮窗尚未创建、槽未连接，信号已错过；不显式应用
    // 则 family_ 恒为默认 Warm，冷灰两族下浮窗颜色与主窗不同源
    speed_float_->apply_family(theme_manager_->family());

    // 拖动结束即持久化位置（不等设置页"应用"——位置是即时的空间状态）
    connect(speed_float_, &SpeedFloatWidget::position_changed, this,
            [this](const QPoint& pos) {
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("float_pos_x", pos.x());
                settings.setValue("float_pos_y", pos.y());
                settings.endGroup();
            });

    connect(theme_manager_, &ThemeManager::theme_changed, speed_float_,
            &SpeedFloatWidget::apply_theme);

    // 家族切换与主题切换对称:家族仅改色相不动主题类型,浮窗经
    // apply_family 重取家族×主题 token 重渲(theme_changed 不发射)
    connect(theme_manager_, &ThemeManager::family_changed, speed_float_,
            &SpeedFloatWidget::apply_family);

    // 浮窗按钮/右键菜单的暂停/继续请求 → 下载服务（与下载页行内按钮同路径）
    connect(speed_float_, &SpeedFloatWidget::pause_resume_requested, this,
            [this](std::uint64_t task_id, bool pause) {
                if (!download_service_) {
                    return;
                }
                const falcon::TaskId id = static_cast<falcon::TaskId>(task_id);
                if (pause) {
                    download_service_->pause_task(id);
                } else {
                    download_service_->resume_task(id);
                }
            });

    // B21③: 右键「关闭浮窗」= 关闭并持久化隐藏。回写设置页复选框
    // （setChecked 触发 toggled → float_widget_toggled 处理器统一收口
    // 显隐 + 落盘，无第二路径）
    connect(speed_float_, &SpeedFloatWidget::close_requested, this, [this]() {
        if (settings_page_) {
            settings_page_->set_float_widget_enabled(false);
        } else if (speed_float_) {
            speed_float_->setVisible(false);
        }
    });

    connect(speed_float_, &SpeedFloatWidget::open_main_requested, this, [this]() {
        showNormal();
        raise();
        activateWindow();
    });

    // 恢复上次位置；无记录默认停靠主屏右下角
    QSettings settings;
    settings.beginGroup("desktop");
    const bool has_position = settings.contains("float_pos_x") && settings.contains("float_pos_y");
    const int x = settings.value("float_pos_x", -1).toInt();
    const int y = settings.value("float_pos_y", -1).toInt();
    settings.endGroup();
    if (has_position && QGuiApplication::screenAt(QPoint(x, y))) {
        speed_float_->move(x, y);
    } else if (const QScreen* screen = QGuiApplication::primaryScreen()) {
        const QRect available = screen->availableGeometry();
        speed_float_->move(available.right() - speed_float_->width() - 24,
                           available.bottom() - speed_float_->height() - 48);
    }
}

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
    const bool file_manager_entry =
        settings.value("file_manager_entry_enabled",
                       platform::file_manager_entry_enabled()).toBool();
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
    settings.setValue("file_manager_entry_enabled",
                      settings_page_->is_file_manager_entry_enabled());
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

void MainWindow::setup_ipc_server()
{
    ipc_server_ = new HttpIpcServer(this);
    connect(ipc_server_, &HttpIpcServer::download_requested, this, &MainWindow::on_download_requested);
    // 只读查询端点的数据源（缓存由 on_tasks_refreshed/on_stats_refreshed 更新，
    // 两者都在 GUI 线程，与本服务器同线程，回调内直接读无并发问题）
    ipc_server_->set_tasks_provider([this]() {
        return build_ipc_tasks_json(latest_task_snapshots_);
    });
    ipc_server_->set_stats_provider([this]() {
        return build_ipc_stats_json(latest_stats_);
    });
    ipc_server_->start(kIpcPort);
}

// ============================================================
// Falcon Daemon 节点下发任务（todo NAS-009）
// ============================================================
void MainWindow::open_dispatch_task_dialog(const NasNode& node)
{
    proto::DispatchTaskDialog dialog(node.name, this);
    connect(&dialog, &proto::DispatchTaskDialog::dispatch_requested, this,
            [&dialog, &node, this](const QString& url, const QString& directory) {
                dialog.accept();
                run_node_dispatch(node, url, directory);
            });
    dialog.exec();
}

void MainWindow::open_nas_tasks_panel(const NasNode& node)
{
    if (node.endpoint.isEmpty()) {
        QMessageBox::warning(this, tr("任务面板"),
                             tr("节点 %1 缺少 RPC Endpoint。").arg(node.name));
        return;
    }

    // The device signing identity lives in the ShareGroupsPage-owned
    // GroupKeyService (loaded from the secure store by UI-SOC-005). It is
    // empty until sign-in plus device binding, and the panel says so.
    auto* share_groups_page = findChild<proto::ShareGroupsPage*>();
    auto* key_service =
        share_groups_page ? share_groups_page->group_key_service() : nullptr;
    std::vector<std::uint8_t> seed =
        key_service ? key_service->device_signing_seed()
                    : std::vector<std::uint8_t>{};
    if (seed.empty()) {
        QMessageBox::warning(
            this, tr("任务面板"),
            tr("本机设备身份不可用；请先在账号页完成登录与设备绑定。"));
        return;
    }

    NasClaimSigner signer(std::move(seed));
    if (!signer.ready()) {
        QMessageBox::warning(this, tr("任务面板"),
                             tr("设备签名身份无效，无法访问节点任务。"));
        return;
    }

    NasTaskClient client(node.endpoint, node.secret_key, &signer);
    NasTasksDialog dialog(node.name, &client,
                          [](std::function<void()> body) {
                              QtConcurrent::run(std::move(body));
                          },
                          this);
    dialog.exec();
}

void MainWindow::run_node_dispatch(const NasNode& node, const QString& url,
                                   const QString& directory)
{
    namespace rpc = falcon::daemon::rpc;

    if (node.endpoint.isEmpty()) {
        QMessageBox::warning(this, tr("下发任务"),
                             tr("节点 %1 缺少 RPC Endpoint。").arg(node.name));
        return;
    }

    rpc::JsonRpcClientConfig config;
    config.url = node.endpoint.toStdString();
    // 节点的 Secret Key 字段复用为 RPC token（添加节点对话框约定）
    config.secret = node.secret_key.toStdString();
    config.timeout_seconds = 30;

    // 同步 RPC 放 worker 线程，UI 继续响应；超时只结束等待，不阻塞 GUI
    using DispatchResult = std::pair<std::optional<std::string>, rpc::JsonRpcError>;
    auto* watcher = new QFutureWatcher<DispatchResult>(this);
    watcher->setProperty("timedOut", false);
    auto* wait_timer = new QTimer(watcher);
    wait_timer->setSingleShot(true);
    connect(wait_timer, &QTimer::timeout, watcher, [this, watcher, node_name = node.name]() {
        watcher->setProperty("timedOut", true);
        QMessageBox::warning(this, tr("下发任务"),
                             tr("节点 %1 无响应（30s 超时），任务未确认下发。")
                                 .arg(node_name));
    });
    connect(watcher, &QFutureWatcher<DispatchResult>::finished, watcher,
            [this, watcher, wait_timer, node_name = node.name]() {
                wait_timer->stop();
                wait_timer->deleteLater();
                if (watcher->property("timedOut").toBool()) {
                    watcher->deleteLater();
                    return;
                }
                const DispatchResult result = watcher->result();
                watcher->deleteLater();
                if (result.first) {
                    QMessageBox::information(
                        this, tr("下发任务"),
                        tr("已提交到 %1（任务 ID %2）。节点将独立执行，桌面端退出不影响下载。")
                            .arg(node_name, QString::fromStdString(*result.first)));
                } else {
                    QMessageBox::warning(
                        this, tr("下发任务"),
                        tr("下发到 %1 失败：%2")
                            .arg(node_name, QString::fromStdString(result.second.message)));
                }
            });

    const std::string url_utf8 = url.toStdString();
    const std::string dir_utf8 = directory.toStdString();
    watcher->setFuture(QtConcurrent::run([config, url_utf8, dir_utf8]() {
        rpc::JsonRpcClient client(config);
        rpc::JsonRpcError err;
        auto gid = client.add_uri(
            {url_utf8}, nlohmann::json{{"dir", dir_utf8}}, &err);
        return std::make_pair(gid, err);
    }));
    wait_timer->start(30000);
}

void MainWindow::setup_system_tray()
{
    // 检查系统是否支持托盘
    if (!QSystemTrayIcon::isSystemTrayAvailable()) {
        return;
    }

    // 创建托盘图标
    system_tray_ = new QSystemTrayIcon(this);

    // 设置托盘图标：应用 logo + 状态徽标（todo UI-TRAY-001 四态，初始空闲）
    tray_activity_ = TrayActivity::Idle;
    system_tray_->setIcon(tray_icon(TrayActivity::Idle));

    // 创建托盘菜单（装配在 widgets/tray_menu：sandbox 走查与测试共用同一装配）
    TrayMenuHooks hooks;
    hooks.toggle_main = [this]() { on_tray_show_clicked(); };
    hooks.new_task = [this]() { on_new_task_requested(); };

    // 原型 ui-next 屏24：全部暂停（遍历最近一轮快照中的活动任务，逐任务走既有暂停链路）
    hooks.pause_all = [this]() {
        if (!download_service_) {
            return;
        }
        for (const auto& snap : latest_task_snapshots_) {
            if (snap.status == falcon::TaskStatus::Downloading
                || snap.status == falcon::TaskStatus::Preparing) {
                download_service_->pause_task(snap.id);
            }
        }
    };
    hooks.resume_paused = [this]() {
        if (!download_service_) {
            return;
        }
        for (const auto& snap : latest_task_snapshots_) {
            if (snap.status == falcon::TaskStatus::Paused) {
                download_service_->resume_task(snap.id);
            }
        }
    };
    hooks.task_action_counts = [this]() {
        int pauseable = 0;
        int resumable = 0;
        for (const auto& snap : latest_task_snapshots_) {
            if (snap.status == falcon::TaskStatus::Downloading
                || snap.status == falcon::TaskStatus::Preparing) {
                ++pauseable;
            } else if (snap.status == falcon::TaskStatus::Paused) {
                ++resumable;
            }
        }
        return qMakePair(pauseable, resumable);
    };
    // 原型 ui-next 屏24：展示传送码（复用已本地闭环的 ShowCodeDialog）
    hooks.show_code = [this]() { open_show_code_dialog(); };  // 菜单入口=配对码（默认 airdrop）
    // 悬浮速度窗三态策略子菜单（ui-next）：走设置页 setter →
    // currentIndexChanged 自持久化 + 信号统一收口显隐
    hooks.set_float_policy = [this](int policy) {
        if (settings_page_) {
            settings_page_->set_float_policy(policy);
        } else {
            QSettings().setValue(QStringLiteral("float_policy"), policy);
            sync_float_visibility();
        }
    };
    hooks.float_policy = [] {
        return QSettings().value(QStringLiteral("float_policy"), 1).toInt();
    };
    // 开机自动启动开关（todo UI-TRAY-002）：平台注册本体即持久化，
    // 勾选态按实际注册回填，不另落 QSettings
    hooks.set_autostart = [](bool on, QString* error) -> bool {
        return autostart::set_enabled(on, QString(), error);
    };
    // 偏好设置：切到设置页
    hooks.open_settings = [this]() {
        show();
        raise();
        content_stack_->setCurrentIndex(PAGE_SETTINGS);
    };
    hooks.quit = [this]() { on_tray_quit_clicked(); };
    hooks.summary = [this]() {
        return tr("%1 个任务 · %2")
            .arg(latest_stats_.active_tasks)
            .arg(fmt::speed(static_cast<std::uint64_t>(latest_stats_.download_speed)));
    };

    bool float_enabled = true;
    {
        QSettings settings;
        float_enabled =
            settings.value(QStringLiteral("desktop/float_widget_enabled"), true).toBool();
    }
    tray_menu_ = build_tray_menu(this, hooks, float_enabled, autostart::enabled());

    system_tray_->setContextMenu(tray_menu_);

    // 连接托盘激活信号
    connect(system_tray_, &QSystemTrayIcon::activated, this, &MainWindow::on_tray_activated);

    // 显示托盘图标
    system_tray_->show();

    // 设置托盘提示（状态 + 活动任务计数，todo UI-TRAY-001）
    system_tray_->setToolTip(tray_tooltip_text(
        latest_task_snapshots_, static_cast<std::uint64_t>(latest_stats_.download_speed)));
}

void MainWindow::update_tray_activity(
    const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks)
{
    if (!system_tray_) {
        return;
    }
    const TrayActivity activity = tray_activity(tasks);
    // 提示文本随活动/暂停计数变化，状态不变也刷新；图标仅在状态变化时换
    system_tray_->setToolTip(tray_tooltip_text(
        tasks, static_cast<std::uint64_t>(latest_stats_.download_speed)));
    if (activity == tray_activity_) {
        return;
    }
    tray_activity_ = activity;
    system_tray_->setIcon(tray_icon(activity));
}

void MainWindow::on_tray_activated(QSystemTrayIcon::ActivationReason reason)
{
    switch (reason) {
        case QSystemTrayIcon::Trigger:
        case QSystemTrayIcon::DoubleClick:
            // 单击或双击托盘图标，切换窗口可见性
            if (isVisible()) {
                hide();
            } else {
                showNormal();
                activateWindow();
                raise();
            }
            break;
        case QSystemTrayIcon::MiddleClick:
            // 中键点击显示主窗口
            showNormal();
            activateWindow();
            raise();
            break;
        default:
            break;
    }
}

void MainWindow::on_tray_show_clicked()
{
    showNormal();
    activateWindow();
    raise();
}

void MainWindow::on_tray_quit_clicked()
{
    // 保存设置后退出
    save_settings();
    // B21③: 托盘退出显式收窗——悬浮窗是独立顶层窗口，显式 close 保证
    // 与主窗同步消失不残留（QApplication::quit 只是退出事件循环）
    if (speed_float_) {
        speed_float_->close();
    }
    QApplication::quit();
}

void MainWindow::on_theme_mode_changed(int mode)
{
    if (!theme_manager_) {
        return;
    }
    // 下拉索引与 ThemeMode 枚举对齐(0=浅色 1=深色 2=跟随系统);越界防御
    if (mode < static_cast<int>(ThemeMode::Light) ||
        mode > static_cast<int>(ThemeMode::System)) {
        return;
    }
    theme_manager_->set_theme_mode(static_cast<ThemeMode>(mode));

    // 持久化模式键(构造器同款字符串口径);解析出的主题同步写入 theme
    // 键,保持旧读取路径(theme 作 theme_mode 缺省)与顶栏切换路径一致
    QSettings settings;
    settings.beginGroup("desktop");
    const auto m = static_cast<ThemeMode>(mode);
    settings.setValue("theme_mode",
                      m == ThemeMode::System ? "system"
                      : (m == ThemeMode::Dark ? "dark" : "light"));
    settings.setValue("theme",
                      theme_manager_->current_theme() == ThemeType::Dark ? "dark" : "light");
    settings.endGroup();
    settings.sync();
}

void MainWindow::on_theme_family_changed(int family)
{
    if (!theme_manager_) {
        return;
    }
    if (family < 0 || family >= theme_family_count) return;
    theme_manager_->set_family(static_cast<ThemeFamily>(family));

    QSettings settings;
    settings.beginGroup("desktop");
    settings.setValue("theme_family", QString::fromLatin1(theme_family_keys[family]));
    settings.endGroup();
    settings.sync();
}

void MainWindow::on_url_detected(const UrlInfo& url_info)
{
    show_add_download_dialog(url_info, nullptr);
}

void MainWindow::on_download_requested(const IncomingDownloadRequest& request)
{
    const UrlInfo url_info = UrlDetector::parse_url(request.url);
    if (!url_info.is_valid) {
        QMessageBox::warning(this, tr("Invalid URL"), tr("Unrecognized download URL:\n%1").arg(request.url));
        return;
    }

    show_add_download_dialog(url_info, &request);
}

void MainWindow::on_new_task_requested()
{
    // 直接进 Fluent 添加对话框,URL 在对话框内输入(协议/文件名随输入
    // 联动);旧 QInputDialog 两段式路径是 UI 重做前的遗留,无主题样式
    show_add_download_dialog(UrlDetector::parse_url(QString()), nullptr);
}

void MainWindow::on_configured_download_requested(const QString& url)
{
    open_url(url);
}

void MainWindow::on_direct_download_requested(const QString& url, bool start_immediately)
{
    add_download_task(url, start_immediately);
}

void MainWindow::on_remove_task_requested(falcon::TaskId id)
{
    if (!download_service_) {
        return;
    }

    // 进程内后端走回收站（文件暂存可恢复）；daemon 后端保持旧行为
    if (download_service_->trash_available()) {
        download_service_->remove_task_to_trash(id);
    } else {
        download_service_->remove_task(id);
    }
}

void MainWindow::on_purge_task_requested(falcon::TaskId id)
{
    if (!download_service_) {
        return;
    }

    // 彻底删除：文件与记录一起永久删除，不进回收站（todo UI-DL-001）
    download_service_->purge_task(id);
}

void MainWindow::on_rename_task_requested(falcon::TaskId id, const QString& new_name)
{
    if (!download_service_) {
        return;
    }

    // 重命名已完成文件（todo UI-DL-006）：结果经 task_rename_finished 弹窗
    download_service_->rename_task(id, new_name);
}

void MainWindow::on_task_rename_finished(falcon::TaskId id, bool ok, const QString& reason)
{
    (void)id;
    if (!ok) {
        QMessageBox::warning(this, tr("重命名"),
                             tr("重命名失败：%1").arg(reason));
    }
}

void MainWindow::on_move_task_requested(falcon::TaskId id, const QString& target_dir)
{
    if (!download_service_) {
        return;
    }

    // 移动已完成文件（todo UI-DL-009）：结果经 task_move_finished 弹窗
    download_service_->move_task(id, target_dir);
}

void MainWindow::on_task_move_finished(falcon::TaskId id, bool ok, const QString& reason)
{
    (void)id;
    if (!ok) {
        // 失败时源文件原地完好（后端保证），仅报错即可
        QMessageBox::warning(this, tr("移动文件"),
                             tr("移动失败：%1").arg(reason));
    }
}

void MainWindow::on_remove_finished_tasks_requested()
{
    if (!download_service_) {
        return;
    }

    download_service_->remove_finished_tasks();
}

void MainWindow::on_redownload_requested(const QString& url, const QString& output_dir)
{
    // 重新下载（todo UI-DL-008）：沿用原链接与保存目录并立即开始，
    // 同名目标不覆盖（auto_file_renaming 自动改名）
    add_download_task(url, true, output_dir, true);
}

void MainWindow::show_redownload_dialog(const QString& url, const QString& output_dir)
{
    UrlInfo info = UrlDetector::parse_url(url);
    info.original_url = info.decoded_url = url;
    const QString file_name = QFileInfo(url).fileName();
    if (!file_name.isEmpty()) {
        info.file_name = file_name;
    }
    info.is_valid = true;

    AddDownloadDialog dialog(info, this);
    if (!output_dir.isEmpty()) {
        dialog.set_default_save_path(output_dir);
    }
    dialog.show();
    dialog.raise();
    dialog.activateWindow();
    if (dialog.exec() != QDialog::Accepted) {
        return;  // 用户取消：不建任务
    }
    add_download_task(url, true, dialog.get_save_path(), true);
}

void MainWindow::on_priority_changed(falcon::TaskId id, falcon::TaskPriority priority)
{
    if (!download_service_) {
        return;
    }

    download_service_->set_priority(id, priority);
}

//==============================================================================
// 无边框窗口:边缘缩放 + 最大化状态同步
//==============================================================================

void MainWindow::resizeEvent(QResizeEvent* event)
{
    QMainWindow::resizeEvent(event);
    if (toast_host_) toast_host_->reposition();
}

void MainWindow::notify_user(const QString& title, const QString& message, bool error)
{
    if (!settings_page_) {
        return;
    }
    // UIP-013: completion and error reminders are judged independently (disabling completion reminder no longer mutes errors)
    if (error) {
        if (!settings_page_->is_notify_error_enabled()) {
            return;
        }
    } else if (!settings_page_->is_notifications_enabled()) {
        return;
    }
    // UIP-014: notifications passing completion/error gates play sound when Sound is enabled (foreground toast and background system notification alike)
    if (settings_page_->is_sound_notifications_enabled()) {
        play_notification_sound();
    }
    // 两层模型：前台 + 「前台时仅应用内提醒」→ toast；后台/托盘 → 系统通知
    const bool foreground = isVisible() && !isMinimized();
    if (foreground && settings_page_->is_notify_foreground_inapp_enabled()) {
        if (!toast_host_) {
            toast_host_ = new ToastHost(this);
            if (theme_manager_) {
                toast_host_->set_theme_tokens(tokens_for(theme_manager_->family(), theme_manager_->current_theme()));
            }
        }
        toast_host_->show_toast(title, message, error);
        return;
    }
    if (system_tray_ && system_tray_->isVisible()) {
        system_tray_->showMessage(
            title, message,
            error ? QSystemTrayIcon::Critical : QSystemTrayIcon::Information,
            error ? 5000 : 3000);
    }
}

std::function<void()> MainWindow::notification_sound_hook_;

void MainWindow::play_notification_sound()
{
    if (notification_sound_hook_) {
        notification_sound_hook_();
        return;
    }
    QApplication::beep();
}

void MainWindow::changeEvent(QEvent* event)
{
    if (event->type() == QEvent::WindowStateChange && top_bar_) {
        // 最大化/还原切换顶栏按钮图标(Square ↔ Restore)
        top_bar_->set_maximized(isMaximized());
    }
    QMainWindow::changeEvent(event);
}

bool MainWindow::eventFilter(QObject* obj, QEvent* event)
{
    const QEvent::Type type = event->type();
    if (auto* dialog = qobject_cast<QDialog*>(obj);
        dialog && dialog->isModal() && dialog->parentWidget() == this) {
        if (type == QEvent::Show) {
            if (!modal_scrim_) {
                modal_scrim_ = new QWidget(centralWidget());
                modal_scrim_->setObjectName(QStringLiteral("modalScrim"));
                modal_scrim_->setAttribute(Qt::WA_StyledBackground, true);
                modal_scrim_->setStyleSheet(
                    QStringLiteral("background-color: rgba(18, 16, 14, 112);"));
            }
            modal_scrim_->setGeometry(centralWidget()->rect());
            modal_scrim_->show();
            modal_scrim_->raise();
            dialog->raise();
        } else if (type == QEvent::Hide || type == QEvent::Close) {
            if (modal_scrim_) {
                modal_scrim_->hide();
            }
        }
    }
    if (type == QEvent::MouseMove || type == QEvent::MouseButtonPress) {
        auto* widget = qobject_cast<QWidget*>(obj);
        // 只关心本窗口内的控件;菜单/tooltip/combo 弹窗是独立顶层窗口,
        // window() 比较天然排除。缩放仅在非最大化时生效。
        if (widget && widget->window() == static_cast<QWidget*>(this) && !isMaximized()) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            const Qt::Edges edges = resize_edge_for(mouse->globalPosition().toPoint());
            if (edges != 0) {
                if (type == QEvent::MouseButtonPress
                        && mouse->button() == Qt::LeftButton && windowHandle()) {
                    windowHandle()->startSystemResize(edges);
                    return true;
                }
                if (type == QEvent::MouseMove) {
                    setCursor(cursor_shape_for_edges(edges));
                    resize_cursor_active_ = true;
                    return false;
                }
            } else if (type == QEvent::MouseMove && resize_cursor_active_) {
                // 仅在曾设过缩放光标时恢复,避免覆盖子控件自己的光标
                // (如 QLineEdit 的 IBeam)
                setCursor(Qt::ArrowCursor);
                resize_cursor_active_ = false;
            }
        }
    }
    return QMainWindow::eventFilter(obj, event);
}

Qt::Edges MainWindow::resize_edge_for(const QPoint& global_pos) const
{
    const QPoint local = mapFromGlobal(global_pos);
    const QRect frame = rect();

    Qt::Edges edges;
    if (local.x() <= kResizeEdgeBand) {
        edges |= Qt::LeftEdge;
    }
    if (local.x() >= frame.width() - kResizeEdgeBand) {
        edges |= Qt::RightEdge;
    }
    if (local.y() <= kResizeEdgeBand) {
        edges |= Qt::TopEdge;
    }
    if (local.y() >= frame.height() - kResizeEdgeBand) {
        edges |= Qt::BottomEdge;
    }
    return edges;
}

void MainWindow::on_minimize_requested()
{
    showMinimized();
}

void MainWindow::on_maximize_requested()
{
    if (isMaximized()) {
        showNormal();
    } else {
        showMaximized();
    }
}

void MainWindow::on_close_requested()
{
    // UIP-003: title bar close and Alt+F4/system close unify through close() -> closeEvent
    close();
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    // General settings: minimize to tray on close (default on and tray visible); otherwise save Apply-type settings and exit
    const QSettings settings;
    const bool close_to_tray =
        settings.value(QStringLiteral("general/close_to_tray"), true).toBool();
    if (close_to_tray && system_tray_ && system_tray_->isVisible()) {
        if (event) event->ignore();
        hide();
        return;
    }
    save_settings();
    if (event) event->accept();
}

//==============================================================================
// DownloadService Events（信号已从 worker 线程排队投递到 GUI 线程）
//==============================================================================

void MainWindow::on_tasks_refreshed(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks)
{
    // 浏览器扩展 IPC /v1/tasks 的数据源
    latest_task_snapshots_ = tasks;
    upload_page_->set_tasks(tasks);
    upload_history_page_->set_tasks(tasks);
    if (download_stats_page_) {
        download_stats_page_->set_tasks(tasks);
    }

    if (side_bar_) {
        const int download_count = static_cast<int>(std::count_if(
            tasks.begin(), tasks.end(), [](const auto& snapshot) {
                return task_visibility::visible_in_downloading(snapshot.status);
            }));
        side_bar_->set_download_count(download_count);
        side_bar_->set_upload_count(static_cast<int>(std::count_if(tasks.begin(), tasks.end(),
            UploadPage::is_upload)));
    }

    // 托盘四态跟随任务状态（todo UI-TRAY-001）
    update_tray_activity(tasks);

    // 悬浮速度窗「仅下载时显示」策略：活动任务数变化时重估显隐
    sync_float_visibility();

    // 状态栏语义徽标:按 semantic::status_key 同一映射分组计数(下载中/
    // 已完成/暂停+取消/失败),与表格状态列着色一一对应(UI-ELEVATION-001
    // 三轮:success/warn/danger 语义色在主界面的常驻消费点)。
    if (status_bar_) {
        int running = 0;
        int done = 0;
        int warn = 0;
        int failed = 0;
        for (const auto& snap : tasks) {
            const QString key = semantic::status_key(snap.status);
            if (key == QLatin1String("running")) {
                ++running;
            } else if (key == QLatin1String("done")) {
                ++done;
            } else if (key == QLatin1String("warn")) {
                ++warn;
            } else if (key == QLatin1String("failed")) {
                ++failed;
            }
        }
        status_bar_->set_status_chips(running, done, warn, failed);
        int uploading = 0, seeding = 0;
        for (const auto& task : tasks) {
            if (task.upload_active) ++uploading;
            if (task.seeding_active) ++seeding;
        }
        status_bar_->set_upload_counts(uploading, seeding);
        status_bar_->set_engine(active_daemon_config_ && !daemon_is_loopback());
        {
            // UIP-004: dot reflects whether the daemon backend is in use.
            const auto t = tokens_for(theme_manager_->family(), theme_manager_->current_theme());
            status_bar_->set_engine_online(
                active_daemon_config_.has_value(),
                active_daemon_config_.has_value() ? t.success : t.danger);
        }
    }

    // 维护 id → URL 映射，供错误通知显示文件名
    task_url_by_id_.clear();
    task_url_by_id_.reserve(static_cast<int>(tasks.size()) * 2);
    for (const auto& snap : tasks) {
        task_url_by_id_.insert(static_cast<qulonglong>(snap.id),
                               QString::fromStdString(snap.url));
    }

    if (download_page_) {
        download_page_->update_tasks(tasks);
    }

    // 悬浮速度窗预览任务:第一个 Downloading,否则第一个 Paused
    // (B21: 标题行显示任务名 + 暂停/继续钮;无活动/暂停任务时 has_task=false)
    if (speed_float_) {
        SpeedFloatWidget::TaskPreview preview;
        for (const auto& snap : tasks) {
            if (snap.status != falcon::TaskStatus::Downloading
                && snap.status != falcon::TaskStatus::Paused) {
                continue;
            }
            preview.has_task = true;
            preview.task_id = static_cast<std::uint64_t>(snap.id);
            preview.running = snap.status == falcon::TaskStatus::Downloading;
            preview.url = QString::fromStdString(snap.url);
            const QFileInfo file_info(
                QString::fromStdString(snap.output_path));
            preview.file_name = file_info.fileName();
            preview.directory = file_info.absolutePath();
            preview.progress = snap.progress;
            break;
        }
        speed_float_->update_task_preview(preview);

        // 悬停任务明细（ui-next）：全部下载中任务的进度与速度；
        // 悬停/贴边开关自持久化，此处顺带热应用（设置页改完即时生效）
        const QSettings float_settings;
        speed_float_->set_hover_detail_enabled(
            float_settings.value(QStringLiteral("float_hover_detail"), true).toBool());
        speed_float_->set_edge_dock_enabled(
            float_settings.value(QStringLiteral("float_edge_dock"), true).toBool());
        QVector<SpeedFloatWidget::TaskDetail> details;
        for (const auto& snap : tasks) {
            if (snap.status != falcon::TaskStatus::Downloading) {
                continue;
            }
            SpeedFloatWidget::TaskDetail detail;
            detail.file_name = QFileInfo(QString::fromStdString(snap.output_path)).fileName();
            detail.progress = snap.progress;
            detail.speed = static_cast<std::uint64_t>(snap.speed);
            details.append(detail);
        }
        speed_float_->update_task_list(details);
    }
}

void MainWindow::on_stats_refreshed(falcon::daemon::rpc::GlobalStats stats)
{
    // 浏览器扩展 IPC /v1/stats 的数据源
    latest_stats_ = stats;

    if (system_tray_) {
        system_tray_->setToolTip(tray_tooltip_text(
            latest_task_snapshots_, static_cast<std::uint64_t>(stats.download_speed)));
    }

    if (status_bar_) {
        status_bar_->set_download_speed(static_cast<uint64_t>(stats.download_speed));
        status_bar_->set_task_counts(static_cast<int>(stats.active_tasks),
                                     static_cast<int>(stats.stopped_tasks));
    }

    std::uint64_t upload_speed = 0;
    for (const auto& task : latest_task_snapshots_) upload_speed += task.upload_speed;
    if (status_bar_) status_bar_->set_upload_speed(upload_speed);
    if (side_bar_) {
        side_bar_->set_rates(fmt::speed(static_cast<std::uint64_t>(stats.download_speed)),
                             fmt::speed(upload_speed));
    }

    // 悬浮速度窗:速度/活跃任务数取自统计快照;总进度 = 活跃任务平均进度
    // (来自最近一轮任务快照,同一刷新周期内最多滞后半拍)
    if (speed_float_) {
        SpeedFloatWidget::Stats fs;
        fs.download_speed = static_cast<std::uint64_t>(stats.download_speed);
        fs.active_tasks = static_cast<int>(stats.active_tasks);
        fs.upload_speed = upload_speed;
        int downloading = 0;
        double progress_sum = 0.0;
        for (const auto& snap : latest_task_snapshots_) {
            if (snap.status == falcon::TaskStatus::Downloading) {
                ++downloading;
                progress_sum += snap.progress;
            }
        }
        if (downloading > 0) {
            fs.overall_progress = progress_sum / downloading;
        }
        speed_float_->update_stats(fs);
    }
}

void MainWindow::on_task_add_failed(const QString& url, const QString& reason)
{
    const QString name = QUrl(url).fileName();
    messages_->record_download_error(name.isEmpty() ? tr("新建下载") : name, reason);
    QMessageBox::warning(this, tr("Download"),
                         tr("Failed to add download task:\n%1\n\n%2").arg(url, reason));
}


void MainWindow::show_toast_with_actions(const QString& title, const QString& message, bool error,
                                         const QVector<ToastAction>& actions)
{
    if (!settings_page_) return;
    if (error && !settings_page_->is_notify_error_enabled()) return;
    const bool foreground = isVisible() && !isMinimized();
    if (foreground && settings_page_->is_notify_foreground_inapp_enabled()) {
        if (settings_page_->is_sound_notifications_enabled()) play_notification_sound();
        if (!toast_host_) {
            toast_host_ = new ToastHost(this);
            if (theme_manager_) {
                toast_host_->set_theme_tokens(tokens_for(theme_manager_->family(), theme_manager_->current_theme()));
            }
        }
        toast_host_->show_toast(title, message, error, actions);
        return;
    }
    notify_user(title, message, error);
}

void MainWindow::flush_completion_toasts()
{
    if (toast_batch_timer_) toast_batch_timer_->stop();
    const auto batch = pending_completion_toasts_;
    pending_completion_toasts_.clear();
    if (batch.isEmpty() || !settings_page_) return;
    if (!settings_page_->is_notifications_enabled()) return;

    QPointer<MainWindow> self(this);
    if (batch.size() == 1) {
        const QString path = batch.first().path;
        const QString dir = QFileInfo(path).absolutePath();
        show_toast_with_actions(
            tr("下载完成"), batch.first().name, false,
            {ToastAction{tr("打开文件"), [path]() { QDesktopServices::openUrl(QUrl::fromLocalFile(path)); }},
             ToastAction{tr("打开文件夹"), [dir]() { QDesktopServices::openUrl(QUrl::fromLocalFile(dir)); }}});
    } else {
        quint64 total = 0;
        for (const auto& item : batch) total += item.bytes;
        show_toast_with_actions(
            tr("%1 个任务已完成 · 共 %2").arg(batch.size()).arg(fmt::bytes(total)),
            tr("已合并短时间内的完成任务，点击查看已完成列表。"), false,
            {ToastAction{tr("查看已完成"), [self]() {
                if (!self) return;
                self->download_page_->set_view_mode(DownloadViewMode::Completed);
                self->content_stack_->setCurrentIndex(PAGE_DOWNLOAD);
            }}});
    }
}

void MainWindow::open_task_detail_snapshot(const falcon::daemon::rpc::TaskSnapshot& snap)
{
    setProperty("lastDetailOpenedTaskId", QVariant::fromValue<qulonglong>(static_cast<qulonglong>(snap.id)));
    proto::TaskDetailDialog dialog(snap, extraction_service_, this);
    dialog.exec();
}

void MainWindow::on_task_failed(falcon::TaskId id, const QString& error_message)
{
    QString name;
    for (const auto& task : latest_task_snapshots_) {
        if (task.id == id) {
            name = QFileInfo(QString::fromStdString(task.output_path)).fileName();
            break;
        }
    }
    if (name.isEmpty()) name = QUrl(task_url_by_id_.value(id)).fileName();
    if (name.isEmpty()) name = tr("任务 #%1").arg(static_cast<qulonglong>(id));
    messages_->record_download_error(name, error_message);
    // UIP-083: failure toast carries View action jumping to task detail; capture snapshot by value
    // so late clicks work even after subsequent snapshot refreshes rotate latest_task_snapshots_.
    falcon::daemon::rpc::TaskSnapshot snap;
    bool have_snap = false;
    for (const auto& task : latest_task_snapshots_) {
        if (task.id == id) { snap = task; have_snap = true; break; }
    }
    if (!have_snap) {
        snap.id = id;
        snap.status = falcon::TaskStatus::Failed;
        snap.url = task_url_by_id_.value(id).toStdString();
        snap.output_path = name.toStdString();
        snap.error_message = error_message.toStdString();
    }
    QPointer<MainWindow> self(this);
    show_toast_with_actions(tr("下载失败"), tr("%1\n%2").arg(name, error_message), true,
                            {ToastAction{tr("查看"), [self, snap]() {
                                if (self) self->open_task_detail_snapshot(snap);
                            }}});
}

void MainWindow::on_task_completed(falcon::TaskId id, const QString& output_path)
{
    const auto name = QFileInfo(output_path).fileName();
    messages_->record_event(tr("下载完成"), name.isEmpty() ? tr("任务 #%1").arg(static_cast<qulonglong>(id)) : name);
    // F-DL-EXTRACT: 自动解压判定与「完成时动作」设置无关，先行处理
    maybe_auto_extract(id, output_path);

    if (!settings_page_) {
        return;
    }

    const int action = settings_page_->get_action_when_completed();

    // UIP-083: aggregate completions within ~1.5s window into one toast with actions.
    quint64 total_bytes = 0;
    for (const auto& snap : latest_task_snapshots_) {
        if (snap.id == id) {
            total_bytes = snap.total_bytes;
            break;
        }
    }
    if (total_bytes == 0) total_bytes = qMax<qint64>(0, QFileInfo(output_path).size());
    pending_completion_toasts_.push_back(
        PendingCompletionToast{name.isEmpty() ? tr("task") : name, output_path, total_bytes});
    if (!toast_batch_timer_) {
        toast_batch_timer_ = new QTimer(this);
        toast_batch_timer_->setSingleShot(true);
        connect(toast_batch_timer_, &QTimer::timeout, this, &MainWindow::flush_completion_toasts);
    }
    if (!toast_batch_timer_->isActive()) {
        const int window_ms = property("toastBatchIntervalMs").isValid()
            ? property("toastBatchIntervalMs").toInt() : 1500;
        toast_batch_timer_->start(qMax(20, window_ms));
    }

    switch (action) {
        case 1:  // Open file
        {
            QDesktopServices::openUrl(QUrl::fromLocalFile(output_path));
            break;
        }

        case 2:  // Open folder
        {
            const QFileInfo file_info(output_path);
            QDesktopServices::openUrl(QUrl::fromLocalFile(file_info.absolutePath()));
            break;
        }

        case 0:  // legacy config no-action: notification only
        case 3:  // Show notification only
        default:
            break;
    }
}

void MainWindow::maybe_auto_extract(falcon::TaskId id,
                                    const QString& output_path)
{
    // 仅压缩包成品 + libarchive 已接入 + 自动解压语义命中才起作业；
    // 缺省（全局关且无每任务覆盖）什么都不做——自动行为默认关是硬要求
    if (!extraction_service_
        || !ExtractionService::available()
        || !ExtractionService::is_archive_path(output_path)) {
        return;
    }
    const QString gid = QString::number(static_cast<qulonglong>(id));
    if (!ExtractionService::should_auto_extract(gid)) {
        return;
    }
    if (extraction_service_->active_job_for(output_path) > 0) {
        return; // 同包已有作业在跑（右键手动解压中）
    }
    extraction_service_->extract_to(
        output_path, ExtractionService::default_dest_for(output_path));
}

} // namespace falcon::desktop
