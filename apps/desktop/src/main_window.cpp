#include <algorithm>
#include <QClipboard>
#include <QStatusBar>
/**
 * @file main_window.cpp
 * @brief 主窗口实现
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "main_window.hpp"
#include "widgets/top_bar.hpp"
#include "widgets/toast_host.hpp"
#include "widgets/status_bar.hpp"
#include "widgets/speed_float_widget.hpp"
#include "navigation/sidebar.hpp"
#include "pages/download_page.hpp"
#include "pages/upload_page.hpp"
#include "pages/library_page.hpp"
#include "pages/my_library_page.hpp"
#include "pages/communication_pages.hpp"
#include "pages/plugin_market.hpp"
#include "pages/lan_resources_page.hpp"
#include "pages/download_stats_page.hpp"
#include "pages/cloud_page.hpp"
#include "pages/discovery_page.hpp"
#include "pages/trash_page.hpp"
#include "pages/settings_page.hpp"
#include "platform/file_manager_entry.hpp"
#include "pages/device_pages.hpp"
#include "pages/social_pages.hpp"
#include "dialogs/add_download_dialog.hpp"
#include "dialogs/batch_download_dialog.hpp"
#include <QScopedValueRollback>
#include "dialogs/device_picker_dialog.hpp"
#include "services/device_transfer_types.hpp"
#include "dialogs/flow_dialogs.hpp"
#include "dialogs/link_favorites_dialog.hpp"
#include "utils/clipboard_monitor.hpp"
#include "utils/url_detector.hpp"
#include "utils/theme_manager.hpp"
#include "ipc/http_server.hpp"
#include "services/download_service.hpp"
#include "services/download_request_service.hpp"
#include "services/friend_transfer.hpp"
#include "services/device_transfer_service.hpp"
#include "services/download_backend.hpp"
#include "services/extraction_service.hpp"
#include "services/task_order.hpp"
#include "services/local_store.hpp"
#include "services/update_checker.hpp"
#include "services/account_client.hpp"
#include "services/diagnostics_store.hpp"
#include "services/diagnostics_uploader.hpp"
#include "services/localsend_transfer_service.hpp"
#include "utils/icon_utils.hpp"

#include <QHBoxLayout>
#include <QWidget>
#include <QDialog>
#include <QApplication>
#include <QInputDialog>
#include <QEvent>
#include <QMouseEvent>
#include <QWindow>
#include <QDir>
#include <QDesktopServices>
#include <QProcess>
#include <QFileDialog>
#include <QFileInfo>
#include <QHostAddress>
#include <QMessageBox>
#include <QFutureWatcher>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <QSettings>
#include <QScreen>
#include <QAction>
#include <QMenu>
#include <QUrl>
#include <QUrlQuery>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#endif

namespace falcon::desktop {

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent)
    , side_bar_(nullptr)
    , status_bar_(nullptr)
    , content_stack_(nullptr)
    , download_page_(nullptr)
    , trash_page_(nullptr)
    , settings_page_(nullptr)
    , clipboard_monitor_(nullptr)
    , ipc_server_(nullptr)
    , system_tray_(nullptr)
    , tray_menu_(nullptr)
    , theme_manager_(nullptr)
    , speed_float_(nullptr)
    , download_service_(nullptr)
    , update_checker_(nullptr)
{
    // 初始化主题管理器（必须在 setup_ui 之前）
    theme_manager_ = new ThemeManager(this);
    // 从设置加载主题家族与模式（模式缺省回落旧 theme 键，兼容既有安装；
    // 先家族后模式——家族切换清缓存重渲，模式再解析亮暗）
    QSettings settings;
    settings.beginGroup("desktop");
    const QString family_str = settings.value("theme_family", "warm").toString();
    const QString mode_str = settings.value("theme_mode",
                                            settings.value("theme", "light")).toString();
    settings.endGroup();
    theme_manager_->set_family(theme_family_from_key(family_str));
    theme_manager_->set_theme_mode(
        mode_str == "system" ? ThemeMode::System
        : (mode_str == "dark" ? ThemeMode::Dark : ThemeMode::Light));

    setup_ui();
    setup_speed_float();
    setup_clipboard_monitor();
    setup_system_tray();
    load_settings();
    apply_settings_to_runtime();
    apply_proxy_settings();
    setup_ipc_server();
    ensure_download_service();
    check_for_updates_on_startup();
    restore_startup_page();
}

MainWindow::~MainWindow()
{
    qApp->removeEventFilter(this);
    if (clipboard_monitor_) {
        clipboard_monitor_->stop();
    }
    if (ipc_server_) {
        ipc_server_->stop();
    }
    // DownloadService 是 QObject 子对象，但 worker 线程必须在窗口析构前停掉
    if (download_service_) {
        download_service_->stop();
    }
}

void MainWindow::setup_ui()
{
    // 启用自定义标题栏（无边框窗口）
    setWindowFlags(Qt::WindowType::FramelessWindowHint);

    resize(1120, 720);
    setMinimumSize(960, 640);

    // 创建中心部件（设置不透明背景，否则窗口会透明）
    auto* central_widget = new QWidget(this);
    central_widget->setObjectName("centralWidget");  // 用于 QSS 样式
    setCentralWidget(central_widget);

    // 主布局（垂直：顶部栏 + 内容区域 + 状态栏）
    auto* main_layout = new QVBoxLayout(central_widget);
    main_layout->setContentsMargins(0, 0, 0, 0);
    main_layout->setSpacing(0);

    // 创建顶部工具栏
    create_top_bar();
    main_layout->addWidget(top_bar_);

    // 创建水平布局容器（侧边栏 + 内容区域）
    auto* content_layout = new QHBoxLayout();
    content_layout->setContentsMargins(0, 0, 0, 0);
    content_layout->setSpacing(0);
    main_layout->addLayout(content_layout, 1); // 内容区域占据剩余空间

    // 创建侧边栏
    create_side_bar();
    content_layout->addWidget(side_bar_);

    // 创建内容区域
    create_content_area();
    content_layout->addWidget(content_stack_, 1); // 内容区域占据剩余空间

    // 创建底部状态栏
    status_bar_ = new StatusBar(this);
    main_layout->addWidget(status_bar_);
    connect(status_bar_, &StatusBar::rateClicked, this, &MainWindow::edit_rate_limit);
    connect(status_bar_, &StatusBar::pageRequested, this, [this](const QString& key) {
        // UIP-004: engine entry lands on the Connection settings category.
        if (key == "settings-connection") {
            content_stack_->setCurrentIndex(PAGE_SETTINGS);
            settings_page_->show_connection_settings();
            return;
        }
        if (key == "seeding" || key == "active-uploads") open_workspace_page(key);
        else side_bar_->activate_page(key);
    });

    // 无边框窗口边缘缩放必须监听 qApp 级事件（见 eventFilter 注释）
    qApp->installEventFilter(this);

}

void MainWindow::showEvent(QShowEvent* event)
{
    QMainWindow::showEvent(event);
#ifdef Q_OS_WIN
    // FramelessWindowHint creates a popup-style HWND. Apply the preference
    // after Qt has shown the final native handle so DWM can anti-alias the
    // actual window corners at the current display scale.
    constexpr auto kWindowCornerPreferenceAttribute =
        static_cast<DWMWINDOWATTRIBUTE>(33);
    const DWM_WINDOW_CORNER_PREFERENCE preference = DWMWCP_ROUND;
    DwmSetWindowAttribute(reinterpret_cast<HWND>(winId()),
                          kWindowCornerPreferenceAttribute,
                          &preference, sizeof(preference));
#endif
}

void MainWindow::create_top_bar()
{
    top_bar_ = new TopBar(this);
    connect(top_bar_, &TopBar::newTaskClicked, this, &MainWindow::on_new_task_requested);

    // 差异 50：原型「新建链接任务」与托盘「新建任务」均标 Ctrl N。动作挂窗口
    // （窗口级快捷键），三入口（顶栏/托盘/快捷键）走同一对话框路径
    new_task_action_ = new QAction(tr("新建任务"), this);
    new_task_action_->setShortcut(QKeySequence::New);
    connect(new_task_action_, &QAction::triggered, this, &MainWindow::on_new_task_requested);
    addAction(new_task_action_);

    connect(top_bar_, &TopBar::minimizeClicked, this, &MainWindow::on_minimize_requested);
    connect(top_bar_, &TopBar::maximizeClicked, this, &MainWindow::on_maximize_requested);
    connect(top_bar_, &TopBar::closeClicked, this, &MainWindow::on_close_requested);

    // Preview local results while typing; Enter searches configured resource engines or applies the active scope.
    connect(top_bar_, &TopBar::searchPreviewRequested, this,
            [this](const QString& query, int category) {
                if (cloud_page_) cloud_page_->cancel_remote_search();
                update_global_search_results(query, category);
            });
    connect(top_bar_, &TopBar::searchRequested, this,
            [this](const QString& text, int raw_category) {
        const QString query = text.trimmed();
        if (query.isEmpty()) {
            return;
        }
        const UrlInfo url_info = UrlDetector::parse_url(query);
        if (url_info.is_valid) {
            top_bar_->hide_search_popup();
            show_add_download_dialog(url_info, nullptr);
            top_bar_->clear_search();
            return;
        }

        const auto category = static_cast<GlobalSearchCategory>(raw_category);
        switch (category) {
        case GlobalSearchCategory::Downloads:
            top_bar_->hide_search_popup();
            side_bar_->activate_downloading_tab();
            download_page_->set_text_filter(query);
            break;
        case GlobalSearchCategory::Cloud: {
            side_bar_->activate_cloud_page();
            top_bar_->set_search_results({}, tr("正在搜索已连接云盘…"));
            top_bar_->set_search_status(QString());
            cloud_page_->search_remote_tree(query);
            break;
        }
        case GlobalSearchCategory::Devices:
            top_bar_->hide_search_popup();
            side_bar_->activate_devices_page();
            break;
        case GlobalSearchCategory::All:
            if (!top_bar_->activate_first_search_result() && discovery_page_) {
                top_bar_->hide_search_popup();
                side_bar_->activate_discovery();
                discovery_page_->search_keyword(query);
            }
            break;
        case GlobalSearchCategory::Links:
            update_global_search_results(query, raw_category);
            break;
        case GlobalSearchCategory::Favorites:
        case GlobalSearchCategory::History:
            top_bar_->activate_first_search_result();
            break;
        }
    });

    connect(top_bar_, &TopBar::searchResultActivated,
            this, &MainWindow::activate_global_search_result);
    connect(top_bar_, &TopBar::webSearchRequested, this, [this](const QString& text) {
        side_bar_->activate_discovery();
        if (!text.trimmed().isEmpty()) discovery_page_->search_keyword(text.trimmed());
    });
    connect(top_bar_, &TopBar::sidebarToggled, this, [this] {
        side_bar_->setVisible(side_bar_->isHidden());
        sync_status_position();
    });
    connect(top_bar_, &TopBar::loginClicked, this, &MainWindow::open_login_dialog);
    connect(top_bar_, &TopBar::accountClicked, this, [this] { side_bar_->activate_page("account"); });
    connect(top_bar_, &TopBar::messagesClicked, this, [this] {
        // UIP-046: guard direct jump to messages - show login dialog when account feature off or signed out instead of entering page
        if (!settings_page_ || !settings_page_->is_account_feature_enabled()
            || !account_client_ || !account_client_->is_signed_in()) {
            open_login_dialog();
            return;
        }
        messages_->show_system();
        content_stack_->setCurrentWidget(messages_);
    });
    auto* refresh = new QAction(tr("刷新任务"), this);
    refresh->setShortcut(QKeySequence::Refresh);
    connect(top_bar_, &TopBar::refreshRequested, refresh, &QAction::trigger);
    connect(refresh, &QAction::triggered, this, [this] {
        if (download_service_) download_service_->request_refresh();
    });
    addAction(refresh);
}

void MainWindow::sync_account_navigation()
{
    const bool enabled = settings_page_->is_account_feature_enabled();
    const bool signed_in = account_client_ && account_client_->is_signed_in();
    top_bar_->set_account_state(enabled, signed_in);
    if (messages_) messages_->set_account_state(enabled, signed_in);
    if (auto* cross = findChild<proto::CrossDevicePage*>())
        cross->set_account_state(enabled, signed_in);
    if (signed_in) {
        const auto identity = account_client_->identity();
        const auto name = identity.nickname.isEmpty() ? identity.falcon_id : identity.nickname;
        top_bar_->set_avatar(name, identity.avatar_url.isEmpty() ? QString() : avatar_path_);
    } else {
        avatar_path_.clear();
    }
    side_bar_->set_account_features_visible(enabled);
    side_bar_->set_signed_in(signed_in);
    if (library_) {
        const auto identity = signed_in ? account_client_->identity() : AccountIdentity{};
        library_->set_identity(identity.falcon_id, identity.nickname);
    }
    if ((!signed_in || !enabled) && content_stack_) {
        // UIP-047: on sign-out or account switch off, if on private library route or messages also return to download page;
        // public pages with other author and public catalog allowed
        const int idx = content_stack_->currentIndex();
        const QString lib_route = library_ ? library_->property("route").toString() : QString();
        const QString lib_author = library_ ? library_->property("author").toString() : QString();
        const bool private_library = (content_stack_->currentWidget() == library_)
            && (lib_route == QLatin1String("following") || lib_route == QLatin1String("favorites")
                || (lib_route == QLatin1String("profile") && lib_author.isEmpty()));
        if (idx == PAGE_ACCOUNT || idx == PAGE_FRIENDS || private_library
            || content_stack_->currentWidget() == messages_) {
            content_stack_->setCurrentIndex(PAGE_DOWNLOAD);
            side_bar_->activate_downloading_tab();
        }
    }
}

void MainWindow::sync_status_position()
{
    const bool sidebar = settings_page_->is_stats_bar_enabled() && !side_bar_->isHidden();
    side_bar_->set_stats_bar_visible(sidebar);
    status_bar_->set_groups_enabled(settings_page_->is_cross_device_feature_enabled(),
                                    settings_page_->is_account_feature_enabled());
    status_bar_->setVisible(!sidebar);
    top_bar_->set_sidebar_width(side_bar_->isHidden() ? 0 : side_bar_->width());
}

void MainWindow::edit_rate_limit(bool upload)
{
    bool ok = false;
    const int current = upload ? settings_page_->get_global_upload_speed_limit()
                               : settings_page_->get_global_speed_limit();
    const int limit = QInputDialog::getInt(this, upload ? tr("上传限速") : tr("下载限速"),
        tr("全局限速（KB/s，0 表示不限速）"), current, 0, 1024 * 1024, 1, &ok);
    if (!ok) return;
    if (upload) settings_page_->set_global_upload_speed_limit(limit);
    else settings_page_->set_global_speed_limit(limit);
    save_settings();
    apply_settings_to_runtime();
}

void MainWindow::update_global_search_results(const QString& query, int raw_category)
{
    if (!top_bar_) return;

    const int last_category = static_cast<int>(GlobalSearchCategory::History);
    const auto category = raw_category >= 0 && raw_category <= last_category
        ? static_cast<GlobalSearchCategory>(raw_category)
        : GlobalSearchCategory::All;
    auto& store = LocalStore::instance();
    const QList<RemoteResourceInfo> cloud_entries = cloud_page_
        ? cloud_page_->search_loaded_entries(query) : QList<RemoteResourceInfo>{};
    const auto paired_devices = store.paired_devices();
    const auto nas_nodes = store.nas_nodes();
    const auto favorites = LinkFavoritesDialog::load_favorites();
    const auto share_records = store.share_records();
    const auto synced_downloads = store.synced_downloads();

    const auto response = GlobalSearchService::search(
        query, category, latest_task_snapshots_, cloud_entries, paired_devices,
        nas_nodes, favorites, share_records, synced_downloads);
    top_bar_->set_search_results(response.results, response.empty_message);
}

void MainWindow::activate_global_search_result(const QString& action, const QString& value)
{
    if (action == QLatin1String("copylink")) {
        copy_text_to_clipboard(value);
        return;
    }
    if (action == QLatin1String("link")) {
        const UrlInfo url_info = UrlDetector::parse_url(value);
        if (url_info.is_valid) {
            show_add_download_dialog(url_info, nullptr);
            // UIP-006: clear the search box once a link has become a task dialog.
            top_bar_->clear_search();
        }
    } else if (action == QLatin1String("download")) {
        side_bar_->activate_downloading_tab();
        download_page_->set_text_filter(value);
    } else if (action == QLatin1String("cloud")) {
        side_bar_->activate_cloud_page();
        cloud_page_->focus_search_result(value);
    } else if (action == QLatin1String("device")) {
        side_bar_->activate_devices_page();
    } else if (action == QLatin1String("nas")) {
        side_bar_->activate_nas_nodes_page();
    } else if (action == QLatin1String("share")) {
        side_bar_->activate_share_records_page();
    }
}

void MainWindow::copy_text_to_clipboard(const QString& text)
{
    // The clipboard monitor polls with a timer, and Qt waits for the clipboard
    // inside a nested event loop while writing. Left unsuspended, the poll can
    // fire mid-write, read the clipboard and deadlock both calls (the whole UI
    // freezes on "copy link" whenever clipboard monitoring is enabled).
    const bool monitor_owned = clipboard_monitor_ != nullptr;
    if (monitor_owned) {
        clipboard_monitor_->set_suspended(true);
    }
    QGuiApplication::clipboard()->setText(text);
    if (monitor_owned) {
        clipboard_monitor_->set_suspended(false);
        // A self-write is not user-pasted content; adopt it as the baseline so
        // the monitor does not offer to download the link we just copied.
        clipboard_monitor_->note_self_written_text(text);
    }
}

void MainWindow::open_url(const QString& url)
{
    const UrlInfo url_info = UrlDetector::parse_url(url);
    if (!url_info.is_valid) {
        QMessageBox::warning(this, tr("Invalid URL"), tr("Unrecognized download URL:\n%1").arg(url));
        return;
    }
    on_url_detected(url_info);
}

void MainWindow::open_page_route(const QString& route)
{
    if (isMinimized() || !isVisible()) {
        showNormal();
    }
    raise();
    activateWindow();
    open_workspace_page(route);
}

/// 按设置页「播放」组解析播放器并拉起；系统默认走文件关联
void MainWindow::play_media_file(const QString& path)
{
    const QSettings settings;
    const int player = settings.value(QStringLiteral("playback/player"), 0).toInt();
    QString program;
    switch (player) {
    case 1: program = QStringLiteral("mpv"); break;
    case 2: program = QStringLiteral("PotPlayerMini64"); break;
    case 3: program = QStringLiteral("vlc"); break;
    case 4: program = settings.value(QStringLiteral("playback/custom_path")).toString(); break;
    default: break;
    }
    if (program.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        return;
    }
    const auto arguments = player == 1 && my_library_page_
        ? my_library_page_->mpv_arguments(path) : QStringList{QDir::toNativeSeparators(path)};
    if (!QProcess::startDetached(program, arguments)) {
        // 播放器启动失败（未安装/路径失效）回退系统默认，不静默吞掉
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    }
}

void MainWindow::ensure_download_service()
{
    if (download_service_) {
        return;
    }

    // 按设置选择后端：daemon 模式经 JSON-RPC 访问 falcon-daemon，
    // 否则维持进程内引擎直连。回收站由下载任务的执行节点管理。
    std::unique_ptr<IDownloadBackend> backend;
    std::string trash_dir;
    if (settings_page_ && settings_page_->is_daemon_mode_enabled()) {
        falcon::daemon::rpc::JsonRpcClientConfig config;
        config.url = settings_page_->get_daemon_rpc_url().toStdString();
        config.secret = settings_page_->get_daemon_rpc_secret().toStdString();
        config.timeout_seconds = 5;
        active_daemon_config_ = config;
        backend = make_daemon_rpc_backend(std::move(config));
    } else {
        backend = make_inprocess_backend();
        if (settings_page_) {
            trash_dir = settings_page_->get_default_download_dir().toStdString()
                        + "/.falcon-trash";
        }
    }

    // 解压作业服务（todo F-DL-EXTRACT）：右键「解压到…」与完成时自动解压
    // 共用；作业结果经托盘通知反馈（StatusBar 无消息位，同 on_task_failed 口径）
    extraction_service_ = new ExtractionService(this);
    connect(extraction_service_, &ExtractionService::job_started, this,
            [this](int job_id, const QString& archive_path, const QString&) {
                Q_UNUSED(job_id);
                notify_user(tr("解压中"),
                            tr("%1\n正在解压压缩包…").arg(
                                QFileInfo(archive_path).fileName()));
            });
    connect(extraction_service_, &ExtractionService::job_finished, this,
            [this](int job_id, const QString& archive_path,
                   falcon::desktop::ArchiveError error, const QString& dest_dir) {
                const QString name = QFileInfo(archive_path).fileName();
                if (error == ArchiveError::DiskFull) {
                    messages_->record_event(tr("磁盘空间不足"), tr("%1 · 请释放空间或更换解压目录后重试。").arg(name), true);
                } else if (error != ArchiveError::None && error != ArchiveError::Cancelled) {
                    messages_->record_event(tr("解压失败"), name, true);
                }
                if (error == falcon::desktop::ArchiveError::None) {
                    notify_user(tr("解压完成"),
                                tr("%1\n已解压到 %2").arg(name, dest_dir));
                } else if (error
                           != falcon::desktop::ArchiveError::Cancelled) {
                    notify_user(tr("解压失败"),
                                tr("%1\n错误码：%2").arg(
                                    name,
                                    QString::number(static_cast<int>(error))),
                                true);
                }
                Q_UNUSED(job_id);
            });

    download_service_ = new DownloadService(std::move(backend), std::move(trash_dir), this);
    connect(download_service_, &DownloadService::tasks_refreshed,
            this, &MainWindow::on_tasks_refreshed);
    // 我的资源页消费同一份快照（内部筛 Completed）
    if (my_library_page_) {
        my_library_page_->set_local_downloads(!active_daemon_config_.has_value());
        connect(download_service_, &DownloadService::tasks_refreshed,
                my_library_page_, &proto::MyLibraryPage::update_tasks);
    }
    connect(download_service_, &DownloadService::stats_refreshed,
            this, &MainWindow::on_stats_refreshed);
    connect(download_service_, &DownloadService::task_add_failed,
            this, &MainWindow::on_task_add_failed);
    connect(download_service_, &DownloadService::task_purge_failed, this,
            [this](const QString& reason) {
                QMessageBox::warning(this, tr("彻底删除"), reason);
            });
    connect(download_service_, &DownloadService::trash_operation_failed, this,
            [this](const QString& reason) {
                QMessageBox::warning(this, tr("回收站"), reason);
            });
    connect(download_service_, &DownloadService::task_rename_finished,
            this, &MainWindow::on_task_rename_finished);
    connect(download_service_, &DownloadService::task_move_finished,
            this, &MainWindow::on_task_move_finished);
    connect(download_service_, &DownloadService::task_completed,
            this, &MainWindow::on_task_completed);
    connect(download_service_, &DownloadService::task_failed,
            this, &MainWindow::on_task_failed);
    connect(download_service_, &DownloadService::seeding_stopped,
            this,             [this](falcon::TaskId id, const QString& output_path,
                        const QString& stop_reason) {
                Q_UNUSED(id);
                QString reason_text;
                if (stop_reason == QLatin1String("manual")) {
                    reason_text = tr("做种已手动停止。");
                } else if (stop_reason == QLatin1String("limit_reached")) {
                    reason_text = tr("做种已达份额/时长上限，自动停止。");
                } else {
                    reason_text = tr("做种已结束（达标或手动停止）。");
                }
                notify_user(tr("做种已停止"),
                            tr("%1\n%2").arg(output_path, reason_text));
            });
    // 回收站内容变化（入站/恢复/清理）→ 全量重拉并刷新回收站页
    connect(download_service_, &DownloadService::trash_changed,
            this, [this]() {
                if (trash_page_) {
                    trash_page_->set_entries(download_service_->trash_list());
                }
            });
    // 首次填充：清单在 TrashStore 构造时已加载，等变更才有数据会空一屏
    if (trash_page_) {
        trash_page_->set_entries(download_service_->trash_list());
    }

    // 全局设置（并发数/限速/做种默认值/回收站保留天数）需在首次轮询前生效
    if (settings_page_) {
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

    // 500ms 仅作兜底轮询：daemon RPC 后端经 WebSocket 事件流收到通知
    // （任务状态变更/进度推送）会即时触发刷新，进程内后端保持周期驱动
    download_service_->start(500);
    setup_device_transfers();
}

void MainWindow::show_add_download_dialog(UrlInfo url_info, const IncomingDownloadRequest* request_context)
{
    if (request_context) {
        if (!request_context->filename.trimmed().isEmpty()) {
            url_info.file_name = request_context->filename.trimmed();
        }
    }

    AddDownloadDialog dialog(url_info, this);
    if (!request_context && !batch_open_) dialog.enable_batch();
    if (settings_page_) {
        dialog.set_default_save_path(settings_page_->get_default_download_dir());
        dialog.set_default_connections(settings_page_->get_default_connections());
        dialog.set_seed_defaults(settings_page_->get_seed_ratio(),
                                 static_cast<std::size_t>(settings_page_->get_seed_time_minutes()));
    }

    if (request_context) {
        dialog.set_request_referrer(request_context->referrer);
        dialog.set_request_user_agent(request_context->user_agent);
        dialog.set_request_cookies(request_context->cookies);
    }

    // 主窗可能隐藏在托盘（剪贴板检测弹窗场景）：模态 exec 前显式
    // show/raise/activateWindow 保证对话框落到前台并获得焦点——否则
    // 在部分窗口管理器下对话框藏在其他窗口后面，用户看不到"没反应"
    dialog.show();
    dialog.raise();
    dialog.activateWindow();

    const int exec_result = dialog.exec();
    if (exec_result == AddDownloadDialog::BatchRequested) {
        show_batch_download_dialog({dialog.get_url()}, dialog.get_save_path());
        return;
    }
    if (exec_result != QDialog::Accepted) {
        return;
    }

    ensure_download_service();

    falcon::DownloadOptions options;
    options.max_connections = static_cast<std::size_t>(dialog.get_connections());
    options.output_directory = dialog.get_save_path().toStdString();
    options.output_filename = dialog.get_file_name().toStdString();
    options.user_agent = dialog.get_user_agent().toStdString();
    options.referer = dialog.get_referrer().toStdString();
    // 对话框路径显式携带做种策略（用户看到并确认的值，不被全局默认覆写）
    options.seed_ratio = dialog.get_seed_ratio();
    options.seed_time_minutes = dialog.get_seed_time_minutes();

    // 应用任务速度限制（KB/s -> bytes/s）+ 连接超时（停滞超时，aria2
    // --timeout 同语义）与重试次数——设置项此前保存却从不消费
    if (settings_page_) {
        const int task_limit_kb = settings_page_->get_task_speed_limit();
        options.speed_limit = static_cast<std::size_t>(task_limit_kb * 1024);
        options.timeout_seconds =
            static_cast<std::size_t>(settings_page_->get_connection_timeout());
        options.max_retries =
            static_cast<std::size_t>(settings_page_->get_retry_count());
    }

    const QString cookies = dialog.get_cookies();
    if (!cookies.isEmpty()) {
        options.headers["Cookie"] = cookies.toStdString();
    }

    // 异步提交；被拒绝时经 task_add_failed 信号提示（成功不打扰——
    // 任务行即刻出现在列表里，旧的无样式"已添加"确认框只会盖住它）
    download_service_->add_task(dialog.get_url(), options, true);
}

// ============================================================
// ============================================================
// ui-next 弹层入口（本地闭环：数据落 LocalStore）
// ============================================================
void MainWindow::apply_paired_devices_snapshot(const QVector<PairedDevice>& devices)
{
    if (auto* p = findChild<proto::CrossDevicePage*>()) p->set_paired_devices(devices);
    if (auto* p = findChild<proto::AirdropPage*>()) p->set_paired_devices(devices);
    if (auto* p = findChild<NearbyPage*>()) p->set_paired_devices(devices);
    if (auto* p = findChild<proto::NasWebPage*>()) p->set_paired_devices(devices);
}

void MainWindow::refresh_paired_devices_from_daemon()
{
    // Off daemon mode pages fall back to LocalStore directly (no override).
    if (!settings_page_ || !settings_page_->is_daemon_mode_enabled()) return;
    if (property("pairedLedgerFetchInFlight").toBool()) return;
    setProperty("pairedLedgerFetchInFlight", true);

    falcon::daemon::rpc::JsonRpcClientConfig config;
    config.url = settings_page_->get_daemon_rpc_url().toStdString();
    config.secret = settings_page_->get_daemon_rpc_secret().toStdString();
    config.timeout_seconds = 8;

    using LedgerResult = std::pair<bool, QVector<PairedDevice>>;
    auto* watcher = new QFutureWatcher<LedgerResult>(this);
    connect(watcher, &QFutureWatcher<LedgerResult>::finished, this, [this, watcher]() {
        setProperty("pairedLedgerFetchInFlight", false);
        const LedgerResult res = watcher->result();
        watcher->deleteLater();
        if (res.first) apply_paired_devices_snapshot(res.second);
    });
    watcher->setFuture(QtConcurrent::run([config]() -> LedgerResult {
        falcon::daemon::rpc::JsonRpcClient client(config);
        falcon::daemon::rpc::JsonRpcError error;
        const auto status = client.call("falcon.connectionStatus",
                                        nlohmann::json::array(), &error);
        QVector<PairedDevice> out;
        if (!status || !status->contains("devices") || !status->at("devices").is_array()) {
            return {false, out};
        }
        for (const auto& d : status->at("devices")) {
            if (!d.is_object()) continue;
            PairedDevice item;
            auto str_of = [&d](const char* k) -> QString {
                auto it = d.find(k);
                return (it != d.end() && it->is_string())
                    ? QString::fromStdString(it->get<std::string>()) : QString();
            };
            item.id = str_of("id");
            if (item.id.isEmpty()) continue;
            item.name = str_of("name");
            if (item.name.isEmpty()) item.name = item.id;
            item.platform = str_of("platform");
            if (item.platform.isEmpty()) item.platform = QStringLiteral("Falcon");
            item.online = (str_of("state") == QStringLiteral("online"));
            auto ls = d.find("last_seen");
            if (ls != d.end() && ls->is_number_integer()) item.paired_at = ls->get<qint64>();
            out.push_back(item);
        }
        return {true, out};
    }));
}

void MainWindow::refresh_proto_pages()
{
    // 通过 findChild 按类型刷新，避免在头文件新增 8 个成员指针
    if (auto* p = findChild<proto::CrossDevicePage*>()) p->refresh();
    if (auto* p = findChild<proto::NasNodesPage*>()) p->refresh();
    if (auto* p = findChild<proto::AirdropPage*>()) p->refresh();
    if (auto* p = findChild<proto::NasWebPage*>()) p->refresh();
    if (auto* p = findChild<proto::AccountPage*>()) p->refresh();
    if (auto* p = findChild<proto::FriendsPage*>()) p->refresh();
    if (auto* p = findChild<proto::ShareGroupsPage*>()) p->refresh();
    if (auto* p = findChild<proto::ShareRecordsPage*>()) p->refresh();
}

void MainWindow::open_show_code_dialog(const QString& purpose)
{
    proto::ShowCodeDialog dialog(this, purpose);
    // DDC-004a：daemon 模式展示真实配对码（falcon.pairStart，与对端
    // 手输码走同一条 SPAKE2 链）；注入后刷新一次，覆盖构造时的本地码
    if (settings_page_ && settings_page_->is_daemon_mode_enabled()) {
        const std::string url = settings_page_->get_daemon_rpc_url().toStdString();
        const std::string secret = settings_page_->get_daemon_rpc_secret().toStdString();
        dialog.set_code_provider([url, secret](QString* error) -> QString {
            falcon::daemon::rpc::JsonRpcClientConfig config;
            config.url = url;
            config.secret = secret;
            config.timeout_seconds = 10;
            falcon::daemon::rpc::JsonRpcClient client(config);
            falcon::daemon::rpc::JsonRpcError err;
            auto result = client.call("falcon.pairStart",
                                      nlohmann::json::array(), &err);
            if (!result || !result->contains("code")
                || !(*result)["code"].is_string()) {
                if (error) {
                    *error = QString::fromStdString(
                        err.message.empty() ? "daemon unreachable" : err.message);
                }
                return {};
            }
            return QString::fromStdString((*result)["code"].get<std::string>());
        });
        dialog.refresh_code();
    }
    dialog.exec();
}

void MainWindow::open_pair_code_dialog(const QString& endpoint)
{
    proto::PairCodeDialog dialog(this);
    QPointer<proto::PairCodeDialog> guard = &dialog;
    dialog.set_peer_endpoint(endpoint);
    connect(&dialog, &proto::PairCodeDialog::connect_requested, this,
            [this, guard](const QString& code, const QString& peer_endpoint) {
                if (!guard.isNull()) guard->set_connecting(true);
                run_real_pairing(code, peer_endpoint, guard);
            });
    dialog.exec();
}

void MainWindow::run_real_pairing(const QString& code, const QString& peer_endpoint,
                                 QPointer<proto::PairCodeDialog> dialog)
{
    namespace rpc = falcon::daemon::rpc;

    // UIP-029: daemon off / timeout / wrong code all show reason inside original dialog without closing; Cancel always closes
    if (!settings_page_ || !settings_page_->is_daemon_mode_enabled()) {
        const QString reason = tr("需要 daemon 模式：请在「设置 → Daemon」启用后重启应用再配对。");
        if (!dialog.isNull()) {
            dialog->set_connecting(false);
            dialog->show_pair_error(reason);
        } else {
            QMessageBox::warning(this, tr("匹配码配对"), reason);
        }
        return;
    }
    rpc::JsonRpcClientConfig config;
    config.url = settings_page_->get_daemon_rpc_url().toStdString();
    config.secret = settings_page_->get_daemon_rpc_secret().toStdString();
    config.timeout_seconds = 15;

    // 泵链同步跑秒级（SPAKE2 scrypt × 多帧 + 对端 HTTP 往返）：
    // QtConcurrent 放 worker，GUI 线程通过 watcher 异步接收结果
    using PairResult = std::pair<std::optional<nlohmann::json>, rpc::JsonRpcError>;
    auto* watcher = new QFutureWatcher<PairResult>(this);
    watcher->setProperty("timedOut", false);
    auto* wait_timer = new QTimer(watcher);
    wait_timer->setSingleShot(true);
    connect(wait_timer, &QTimer::timeout, watcher, [this, watcher, dialog]() {
        watcher->setProperty("timedOut", true);
        const QString reason = tr("配对超时（45s），请确认对方端点可达后重试。");
        if (!dialog.isNull()) {
            dialog->set_connecting(false);
            dialog->show_pair_error(reason);
        }
    });
    connect(watcher, &QFutureWatcher<PairResult>::finished, watcher,
            [this, watcher, wait_timer, dialog]() {
                wait_timer->stop();
                wait_timer->deleteLater();
                if (watcher->property("timedOut").toBool()) {
                    watcher->deleteLater();
                    return;
                }
                const PairResult result = watcher->result();
                watcher->deleteLater();
                if (result.first && result.first->value("state", "") == "completed") {
                    refresh_proto_pages();
                    refresh_paired_devices_from_daemon();
                    if (!dialog.isNull()) dialog->accept();
                    return;
                }
                const QString reason = result.second.message.empty()
                    ? tr("无法连接 daemon")
                    : tr("配对失败：%1").arg(QString::fromStdString(result.second.message));
                if (!dialog.isNull()) {
                    dialog->set_connecting(false);
                    dialog->show_pair_error(reason);
                }
            });

    const std::string code_utf8 = code.toStdString();
    const std::string endpoint_utf8 = peer_endpoint.toStdString();
    watcher->setFuture(QtConcurrent::run([config, code_utf8, endpoint_utf8]() {
        rpc::JsonRpcClient client(config);
        rpc::JsonRpcError err;
        auto result = client.call("falcon.pairEnter",
                                  nlohmann::json::array({code_utf8, endpoint_utf8}),
                                  &err);
        // 失败（对端拒码/确认失败/不可达）= nullopt + err 机器可读原因
        return std::make_pair(std::move(result), err);
    }));
    wait_timer->start(45000);
}

bool MainWindow::daemon_is_loopback() const
{
    if (!active_daemon_config_) {
        return false;
    }
    const QUrl url(QString::fromStdString(active_daemon_config_->url));
    const auto host = url.host();
    return url.isValid() && (host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0 ||
                             QHostAddress(host).isLoopback());
}

QString MainWindow::resolve_preferred_transfer_target(
    const QVector<DevicePickRow>& rows, const QString& preferred_device_id)
{
    if (preferred_device_id.isEmpty()) return {};
    for (const auto& row : rows) {
        if (row.id == preferred_device_id) {
            return row.online ? row.id : QString();
        }
    }
    return {};
}

void MainWindow::start_device_transfer(const QString& file_path,
                                       const QString& preferred_device_id)
{
    // 传输面依赖 daemon（配对台账 + 帧泵在 daemon 侧）；进程内引擎无对端
    if (!active_daemon_config_) {
        QMessageBox::warning(this, tr("发送到其他设备"),
                             tr("需要 daemon 模式：请在「设置 → Daemon」启用后重启应用。"));
        return;
    }
    auto config = *active_daemon_config_;
    config.timeout_seconds = 10;

    // 候选 = 已配对设备 + 逐台在线探针（falcon.connectionCheck 打台账
    // endpoint 的 RPC 面）。离线设备保留在候选里（置灰带原因），在线
    // 才可选——用户确认的设计方向
    using PickRows = QVector<falcon::desktop::DevicePickRow>;
    auto* watcher = new QFutureWatcher<PickRows>(this);
    watcher->setProperty("timedOut", false);
    auto* wait_timer = new QTimer(watcher);
    wait_timer->setSingleShot(true);
    connect(wait_timer, &QTimer::timeout, watcher, [this, watcher]() {
        watcher->setProperty("timedOut", true);
        QMessageBox::warning(this, tr("发送到其他设备"),
                             tr("获取设备状态超时，请确认 daemon 可达后重试。"));
    });
    connect(watcher, &QFutureWatcher<PickRows>::finished, watcher,
            [this, watcher, wait_timer, config, file_path, preferred_device_id]() {
                wait_timer->stop();
                wait_timer->deleteLater();
                if (watcher->property("timedOut").toBool()) {
                    watcher->deleteLater();
                    return;
                }
                const PickRows rows = watcher->result();
                watcher->deleteLater();

                // UIP-041: page-preselected receiver in online candidates used directly without re-popping picker; otherwise fall back to picker
                QString device_id = resolve_preferred_transfer_target(rows, preferred_device_id);
                if (device_id.isEmpty()) {
                    falcon::desktop::DevicePickerDialog dialog(this);
                    dialog.populate(rows);
                    if (dialog.exec() != QDialog::Accepted) {
                        return;
                    }
                    device_id = dialog.selected_device_id();
                    if (device_id.isEmpty()) {
                        return;
                    }
                }

                const std::string device_utf8 = device_id.toStdString();
                const std::string path_utf8 = file_path.toStdString();
                auto* submit_watcher = new QFutureWatcher<DeviceTransferSubmitResult>(this);
                connect(submit_watcher,
                        &QFutureWatcher<DeviceTransferSubmitResult>::finished,
                        this, [this, submit_watcher]() {
                            const auto result = submit_watcher->result();
                            submit_watcher->deleteLater();
                            if (result.response && result.response->contains("id")) {
                                if (system_tray_ && system_tray_->isVisible()) {
                                    system_tray_->showMessage(
                                        tr("发送到其他设备"),
                                        tr("已开始发送，进度见下载列表「设备间传输」。"),
                                        QSystemTrayIcon::Information, 3000);
                                }
                                return;
                            }
                            const QString reason = result.error.message.empty()
                                ? tr("无法连接 daemon")
                                : QString::fromStdString(result.error.message);
                            QMessageBox::warning(this, tr("发送到其他设备"),
                                                 tr("发送失败：%1").arg(reason));
                        });
                submit_watcher->setFuture(QtConcurrent::run(
                    [config, device_utf8, path_utf8]() {
                        return DeviceTransferService::submit(config, device_utf8,
                                                             path_utf8);
                    }));
            });
    watcher->setFuture(QtConcurrent::run([config]() {
        return DeviceTransferService::discover_devices(config);
    }));
    wait_timer->start(20000);
}

void MainWindow::setup_device_transfers()
{
    if (!active_daemon_config_) {
        return;
    }

    if (auto* airdrop = findChild<proto::AirdropPage*>()) {
        airdrop->set_file_sending_available(daemon_is_loopback());
    }
    download_page_->set_device_transfer_enabled(true);
    connect(download_page_, &DownloadPage::send_to_device_requested,
            this, [this](const QString& path) { start_device_transfer(path); });
    connect(download_page_, &DownloadPage::cancel_device_transfer_requested, this,
            [config = *active_daemon_config_](const QString& transfer_id) {
                const auto id = transfer_id.toStdString();
                (void)QtConcurrent::run([config, id]() {
                    DeviceTransferService::cancel(config, id);
                });
            });
    device_transfer_timer_ = new QTimer(this);
    connect(device_transfer_timer_, &QTimer::timeout, this, &MainWindow::poll_device_transfers);
    device_transfer_timer_->start(1000);
}

void MainWindow::poll_device_transfers()
{
    if (!active_daemon_config_ || device_transfer_poll_in_flight_) {
        return;
    }
    const auto config = *active_daemon_config_;
    device_transfer_poll_in_flight_ = true;

    // 1s 轮询走 worker 线程（GUI 不等 RPC）；结果经 finished 回主线程
    // 喂页面。watcher 挂 this：窗口销毁时 watcher 一并销毁，回调不落
    auto* watcher =
        new QFutureWatcher<std::vector<falcon::desktop::DeviceTransferSnapshot>>(
            this);
    connect(watcher,
            &QFutureWatcher<
                std::vector<falcon::desktop::DeviceTransferSnapshot>>::finished,
            this, [this, watcher]() {
                device_transfer_poll_in_flight_ = false;
                watcher->deleteLater();
                download_page_->update_device_transfers(watcher->result());
            });
    watcher->setFuture(QtConcurrent::run([config]() {
        return DeviceTransferService::list_transfers(config);
    }));
}

void MainWindow::open_add_node_dialog(const NearbyDevice* candidate)
{
    proto::AddNodeDialog dialog(this);
    const bool discovered = candidate != nullptr;
    if (discovered) dialog.apply_discovered_storage(*candidate);

    QString pending_test_name;
    connect(storage_service_.get(), &StorageService::connection_tested, &dialog,
            [this, &dialog, &pending_test_name](const QString& name, const QString& status,
                                                const QString& message) {
                if (name != pending_test_name) return;
                pending_test_name.clear();
                const bool ok = status == QStringLiteral("connected");
                // LAN-004: auth result is written back to the dialog; a failed
                // test leaves the discovered candidate unsaved.
                dialog.set_connection_verified(ok);
                if (ok) {
                    QMessageBox::information(this, tr("测试连接"), tr("连接成功。"));
                } else {
                    QMessageBox::warning(this, tr("测试连接"),
                                         tr("测试结论：%1").arg(message));
                }
            });

    connect(&dialog, &proto::AddNodeDialog::test_connection_requested, this,
            [this, &dialog, &pending_test_name, discovered](const proto::NodeDraft& draft) {
                const QString status_key = draft.protocol.toLower();
                if (!storage_service_->test_connection_supported(status_key)) {
                    pending_test_name.clear();
                    dialog.set_connection_verified(false);
                    QMessageBox::warning(this, tr("测试连接"),
                                         tr("该协议暂不支持真实连接测试（当前支持 WebDAV/S3/SFTP/SMB）。"));
                    return;
                }
                pending_test_name = discovered ? QStringLiteral("lan-storage-test")
                                               : QStringLiteral("node-test");
                CloudStorageConfig config;
                config.name = pending_test_name;
                config.protocol = status_key;
                config.endpoint = draft.endpoint;
                config.access_key = draft.access_key;
                config.secret_key = draft.secret_key;
                config.region = draft.region;
                config.bucket = status_key == QStringLiteral("s3") ? draft.bucket : QString();
                storage_service_->test_connection(config);
            });

    connect(&dialog, &proto::AddNodeDialog::save_requested, this,
            [this, &dialog, discovered](const proto::NodeDraft& draft) {
                if (discovered) {
                    if (!dialog.connection_verified()) {
                        QMessageBox::warning(this, tr("保存配置"),
                                             tr("未通过认证的存储候选不会保存。"));
                        return;
                    }
                    if (draft.protocol.compare(QStringLiteral("FalconDaemon"),
                                               Qt::CaseInsensitive) == 0) {
                        QMessageBox::warning(this, tr("保存配置"),
                                             tr("发现的存储不能保存为可执行任务的节点。"));
                        return;
                    }
                }
                NasNode node;
                node.name = draft.name;
                node.protocol = draft.protocol;
                node.endpoint = draft.endpoint;
                node.access_key = draft.access_key;
                node.secret_key = draft.secret_key;
                node.region = draft.region;
                node.bucket = draft.bucket;
                // Discovery never grants task dispatch capability.
                node.capabilities = discovered
                    ? (QStringList() << QStringLiteral("storage"))
                    : (QStringList() << draft.protocol);
                LocalStore::instance().add_nas_node(node);
                refresh_proto_pages();
                QMessageBox::information(this, tr("保存配置"),
                                         tr("节点「%1」已保存到本机。").arg(draft.name));
            });
    dialog.exec();
}

void MainWindow::open_login_dialog()
{
    // ACC-SRV-004：登录入口接账号服务端（邮箱验证注册/登录）。服务端地址取
    // QSettings，缺省本机 accountd 端口 8340（apps/accountd 默认 listen）。
    ensure_account_client();
    proto::LoginDialog dialog(this);
    dialog.set_account_client(account_client_);
    connect(&dialog, &proto::LoginDialog::login_succeeded, this, [this](const QString&) {
        refresh_proto_pages();
    });
    dialog.exec();
}

void MainWindow::ensure_account_client()
{
    if (account_client_) {
        return;
    }
    account_client_ = new AccountClient(this);
    const QString url =
        QSettings().value(QStringLiteral("desktop/account_service_url"),
                          QStringLiteral("http://127.0.0.1:8340"))
            .toString();
    if (!url.isEmpty()) {
        account_client_->set_server_url(url);
    }
    account_client_->restore_local_session();
    connect(account_client_, &AccountClient::signed_in, this, &MainWindow::sync_account_navigation);
    connect(account_client_, &AccountClient::signed_out, this, &MainWindow::sync_account_navigation);
    connect(account_client_, &AccountClient::signed_out, this,
            [this]() { refresh_proto_pages(); });
}

void MainWindow::open_edit_profile_dialog()
{
    proto::EditProfileDialog dialog(account_client_, this);
    dialog.exec();
    refresh_proto_pages();
}

bool MainWindow::add_download_task(const QString& url, bool start_immediately)
{
    return add_download_task(url, start_immediately, QString(), false);
}

bool MainWindow::add_download_task(const QString& url, bool start_immediately,
                                   const QString& output_directory, bool auto_rename)
{
    ensure_download_service();
    DownloadRequestService::submit(*download_service_, url, start_immediately,
                                   request_defaults(), output_directory, auto_rename);
    return true;
}

DownloadRequestDefaults MainWindow::request_defaults() const
{
    DownloadRequestDefaults defaults;
    if (settings_page_) {
        defaults.max_connections = static_cast<std::size_t>(settings_page_->get_default_connections());
        defaults.output_directory = settings_page_->get_default_download_dir().toStdString();
        // 应用任务速度限制（KB/s -> bytes/s）+ 连接超时与重试次数
        const int task_limit_kb = settings_page_->get_task_speed_limit();
        defaults.speed_limit = static_cast<std::size_t>(task_limit_kb * 1024);
        defaults.timeout_seconds =
            static_cast<std::size_t>(settings_page_->get_connection_timeout());
        defaults.max_retries =
            static_cast<std::size_t>(settings_page_->get_retry_count());
    }
    return defaults;
}

void MainWindow::show_batch_download_dialog(const QStringList& urls, const QString& directory)
{
    if (batch_open_) return;
    QScopedValueRollback<bool> guard(batch_open_, true);
    ensure_download_service();
    BatchDownloadDialog dialog(download_service_,
        DownloadRequestService::build_options(request_defaults(), directory), urls, this);
    dialog.show();
    dialog.raise();
    dialog.activateWindow();
    dialog.exec();
}

} // namespace falcon::desktop
