#include <algorithm>
#include <QClipboard>
#include <QStatusBar>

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

namespace falcon::desktop {

void MainWindow::create_side_bar()
{
    side_bar_ = new SideBar(this);
    top_bar_->set_sidebar_width(side_bar_->width());
    connect(side_bar_, &SideBar::appearanceRequested, this, [this] {
        // UIP-005: speed footer right-click lands on Appearance and focuses
        // the currently checked status-position segmented button.
        content_stack_->setCurrentIndex(PAGE_SETTINGS);
        settings_page_->show_appearance_settings();
        settings_page_->focus_status_position_buttons();
    });
    connect(side_bar_, &SideBar::rateClicked, this, &MainWindow::edit_rate_limit);
    connect(side_bar_, &SideBar::pageRequested, this,
            [this](const QString& key) { open_workspace_page(key); });

    // 连接侧边栏信号到页面切换
    // 每个 tab 各自设置视图模式,不再经 downloadClicked 无条件重置
    // (旧实现双信号 + 连接顺序导致"已完成/云添加"被覆盖回"下载中")
    connect(side_bar_, &SideBar::downloadingTabClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_DOWNLOAD);
        if (download_page_) {
            download_page_->set_view_mode(DownloadViewMode::Downloading);
        }
    });

    connect(side_bar_, &SideBar::completedTabClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_DOWNLOAD);
        if (download_page_) {
            download_page_->set_view_mode(DownloadViewMode::Completed);
        }
    });

    connect(side_bar_, &SideBar::sharingTabClicked, this, [this] {
        open_workspace_page("uploading");
    });

    connect(side_bar_, &SideBar::cloudClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_CLOUD);
    });

    connect(side_bar_, &SideBar::discoveryClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_DISCOVERY);
    });

    connect(side_bar_, &SideBar::trashClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_TRASH);
    });

    connect(side_bar_, &SideBar::settingsClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_SETTINGS);
    });
    connect(side_bar_, &SideBar::statsClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_DOWNLOAD_STATS);
    });

    // ui-next 新增页面导航
    connect(side_bar_, &SideBar::crossDeviceClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_CROSS_DEVICE);
    });
    connect(side_bar_, &SideBar::nasNodesClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_NAS_NODES);
    });
    connect(side_bar_, &SideBar::airdropClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_AIRDROP);
    });
    connect(side_bar_, &SideBar::nasWebClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_NAS_WEB);
    });
    connect(side_bar_, &SideBar::accountClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_ACCOUNT);
    });
    connect(side_bar_, &SideBar::friendsClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_FRIENDS);
    });
    connect(side_bar_, &SideBar::shareGroupsClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_SHARE_GROUPS);
    });
    connect(side_bar_, &SideBar::shareRecordsClicked, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_SHARE_RECORDS);
    });
}

void MainWindow::open_workspace_page(const QString& key)
{
    open_workspace_page(key, {}, 0);
}

void MainWindow::open_workspace_page(const QString& key, const QString& author, int section)
{
    const auto route = key == "seeding" || key == "active-uploads" ? QStringLiteral("uploading") : key;
    if (route == "share-management" || route == "catalog" || route == "profile" ||
        route == "favorites" || route == "following") {
        // UIP-047: own profile (empty author) / following / favorites are private routes and require login plus account feature
        const bool private_route = (route == QLatin1String("following")
                                    || route == QLatin1String("favorites")
                                    || (route == QLatin1String("profile") && author.isEmpty()));
        if (private_route && (!settings_page_ || !settings_page_->is_account_feature_enabled()
                              || !account_client_ || !account_client_->is_signed_in())) {
            open_login_dialog();
            return;
        }
        library_->open(route, author, section);
        content_stack_->setCurrentWidget(library_);
        return;
    }
    if (route == QLatin1String("cinema") && my_library_page_) {
        my_library_page_->show_cinema();
        content_stack_->setCurrentWidget(my_library_page_);
        side_bar_->select_page(route);
        return;
    }
    if (route == "messages") {
        if (!settings_page_->is_account_feature_enabled() || !account_client_->is_signed_in()) return;
        messages_->show_friends();
    }
    if (route == "uploading") upload_page_->reset_filters(key == "seeding", key == "active-uploads");
    // 全栈扫描：proto 页面（跨设备/好友/分享组/分享记录等）位于固定索引区，
    // 自 PAGE_DOWNLOAD_STATS+1 起扫会漏掉它们，导致 --page 路由静默落空
    for (int i = 0; i < content_stack_->count(); ++i) {
        auto* page = content_stack_->widget(i);
        if (page->property("route").toString() == route) {
            content_stack_->setCurrentWidget(page);
            side_bar_->select_page(route);
            return;
        }
    }
}

void MainWindow::create_content_area()
{
    content_stack_ = new QStackedWidget(this);
    // Hidden pages must not force a larger minimum size on the whole window.
    content_stack_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    create_pages();

    connect(content_stack_, &QStackedWidget::currentChanged, this, [this](int index) {
        const QStringList routes = {"download-card", "cloud", "discovery", "recycle",
            "settings", "cross-device", "nas-nodes", "airdrop", "nas-nodes", "account",
            "friends", "share-groups", "share-records", "download-card"};
        if (index == PAGE_DOWNLOAD) side_bar_->set_active_download_tab(static_cast<int>(download_page_->view_mode()));
        else if (index >= 0 && index < routes.size()) side_bar_->select_page(routes.at(index));
        else if (index >= 0) {
            const auto route = content_stack_->widget(index)->property("route").toString();
            side_bar_->select_page(route == "catalog" ? QString("discovery") : route);
        }
        // 「启动时打开 = 上次页面」的数据源：恢复完成前的构造期切换不回写
        if (startup_restore_done_ && index >= 0) {
            QSettings settings;
            settings.setValue(QStringLiteral("general/last_page_index"), index);
        }
        if (index >= 0) {
            QWidget* w = content_stack_->widget(index);
            if (w == findChild<proto::CrossDevicePage*>() ||
                w == findChild<proto::AirdropPage*>() ||
                w == findChild<NearbyPage*>() ||
                w == findChild<proto::NasWebPage*>()) {
                refresh_paired_devices_from_daemon();
            }
        }
    });
}

void MainWindow::create_pages()
{
    // 下载页面
    download_page_ = new DownloadPage(this);
    content_stack_->addWidget(download_page_);
    connect(download_page_, &DownloadPage::stats_requested, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_DOWNLOAD_STATS);
    });
    connect(download_page_, &DownloadPage::new_task_requested,
            this, &MainWindow::on_new_task_requested);
    connect(download_page_, &DownloadPage::discovery_requested, this, [this]() {
        content_stack_->setCurrentIndex(PAGE_DISCOVERY);
    });
    connect(download_page_, &DownloadPage::remove_task_requested,
            this, &MainWindow::on_remove_task_requested);
    connect(download_page_, &DownloadPage::purge_task_requested,
            this, &MainWindow::on_purge_task_requested);
    connect(download_page_, &DownloadPage::rename_task_requested,
            this, &MainWindow::on_rename_task_requested);
    connect(download_page_, &DownloadPage::move_task_requested,
            this, &MainWindow::on_move_task_requested);
    connect(download_page_, &DownloadPage::remove_finished_tasks_requested,
            this, &MainWindow::on_remove_finished_tasks_requested);
    connect(download_page_, &DownloadPage::redownload_requested,
            this, &MainWindow::show_redownload_dialog);
    connect(download_page_, &DownloadPage::priority_changed,
            this, &MainWindow::on_priority_changed);
    connect(download_page_, &DownloadPage::pause_requested,
            this, [this](falcon::TaskId id) {
                if (download_service_) {
                    download_service_->pause_task(id);
                }
            });
    connect(download_page_, &DownloadPage::resume_requested,
            this, [this](falcon::TaskId id) {
                if (download_service_) {
                    download_service_->resume_task(id);
                }
            });
    connect(download_page_, &DownloadPage::stop_seeding_requested,
            this, [this](falcon::TaskId id) {
                if (download_service_) {
                    download_service_->stop_seeding(id);
                }
            });
    // 拖拽排序 → 立即落 QSettings（不等待 save_settings：排序是即时
    // 动作，退出时机不可控，且 save_settings 是 const 只回写设置页字段）
    connect(download_page_, &DownloadPage::task_order_changed,
            this, [this](const QString& serialized) {
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("task_order", serialized);
                settings.endGroup();
                settings.sync();
            });

    // 显示样式手动切换 → 立即落 QSettings（B15：记住选择，首次/无记录默认卡片）
    // 并同步设置页下拉框
    connect(download_page_, &DownloadPage::display_style_changed, this,
            [this](bool grid_view) {
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("task_display_style",
                                  grid_view ? QStringLiteral("grid")
                                            : QStringLiteral("table"));
                settings.endGroup();
                settings.sync();
                if (settings_page_) {
                    settings_page_->set_task_view_grid(grid_view);
                }
            });

    // 视图模式（下载中/已完成）变化 → 侧栏高亮跟随（B20 双向联动的
    // 页签 → 侧栏方向；反向走 downloadingTabClicked/completedTabClicked
    // 既有接线。set_active_download_tab 内 QSignalBlocker 防回环）
    connect(download_page_, &DownloadPage::view_mode_changed, this,
            [this](DownloadViewMode mode) {
                if (side_bar_) {
                    side_bar_->set_active_download_tab(static_cast<int>(mode));
                }
            });

    // 共享存储服务（浏览器注册表单例：云盘页与 NAS 节点页同源，NAS-008
    // 后续可把已验证的 NAS 配置直接在云盘页复用）
    storage_service_ = QSharedPointer<StorageService>::create();

    // 云盘页面
    cloud_page_ = new CloudPage(this, storage_service_);
    content_stack_->addWidget(cloud_page_);
    connect(cloud_page_, &CloudPage::remote_search_finished, this,
            [this](const QString& query, bool truncated, const QString& error) {
                if (!top_bar_ || !top_bar_->search_popup_visible() ||
                    top_bar_->search_text().trimmed() != query ||
                    top_bar_->search_category() != GlobalSearchCategory::Cloud) {
                    return;
                }
                update_global_search_results(
                    query, static_cast<int>(GlobalSearchCategory::Cloud));
                top_bar_->set_search_status(
                    !error.isEmpty()
                        ? tr("部分云盘目录无法列出，结果可能不完整。请检查连接和目录读取权限。")
                        : (truncated
                               ? tr("索引范围或结果显示已达上限（索引最多 4096 个目录、32 层或 50000 项，结果最多显示 1000 项）。")
                               : tr("已搜索当前连接云盘；索引缓存 5 分钟，应用内文件变更后会重建。")));
                top_bar_->reopen_search_popup();
            });

    // 发现页面（UI-RD-003：旧 discovery 入口默认进入资源搜索，并与 sniff 路由并列）
    discovery_page_ = new DiscoveryPage(this);
    discovery_page_->setProperty("route", "discovery");
    content_stack_->addWidget(discovery_page_);
    connect(discovery_page_, &DiscoveryPage::configured_download_requested,
            this, &MainWindow::on_configured_download_requested);
    connect(discovery_page_, &DiscoveryPage::direct_download_requested,
            this, &MainWindow::on_direct_download_requested);
    connect(discovery_page_, &DiscoveryPage::manage_engines_requested,
            this, [this]() {
                content_stack_->setCurrentIndex(PAGE_SETTINGS);
                settings_page_->show_search_engines();
            });

    // 回收站页面（操作转发 DownloadService，trash_changed 回来后刷新）
    trash_page_ = new TrashPage(this);
    content_stack_->addWidget(trash_page_);
    connect(trash_page_, &TrashPage::restore_requested,
            this, [this](std::uint64_t id) {
                if (download_service_) {
                    download_service_->trash_restore(id);
                }
            });
    connect(trash_page_, &TrashPage::purge_requested,
            this, [this](std::uint64_t id) {
                if (download_service_) {
                    download_service_->trash_purge(id);
                }
            });
    connect(trash_page_, &TrashPage::clear_requested,
            this, [this]() {
                if (download_service_) {
                    download_service_->trash_clear();
                }
            });

    // 设置页面
    settings_page_ = new SettingsPage(this);
    content_stack_->addWidget(settings_page_);

    // 连接设置页面信号
    connect(settings_page_, &SettingsPage::clipboard_monitoring_toggled, this, [this](bool enabled) {
        if (clipboard_monitor_) {
            clipboard_monitor_->set_enabled(enabled);
        }
        // 即时落盘（沿悬浮窗位置范式）：开关是即时动作，不等「应用」按钮
        // 与退出兜底——用户勾选后直接关机也不丢
        QSettings settings;
        settings.beginGroup("desktop");
        settings.setValue("clipboard_monitoring_enabled", enabled);
        settings.endGroup();
    });
    // Feature flags（todo F-FLAG-001）：「跨设备与节点」/「账号与分享」开关
    // immediate effect + immediate persistence (clipboard pattern). Turning off hides only Cross-device and My Devices,
    // nearby devices and LAN resources kept (UIP-001); if on one of the above hidden pages, jump back to download page.
    connect(settings_page_, &SettingsPage::cross_device_feature_toggled, this,
            [this](bool enabled) {
                side_bar_->set_cross_device_visible(enabled);
                sync_status_position();
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("cross_device_feature_enabled", enabled);
                settings.endGroup();
                if (!enabled) {
                    const int current = content_stack_->currentIndex();
                    if (current == PAGE_CROSS_DEVICE || current == PAGE_NAS_NODES
                        || current == PAGE_NAS_WEB) {
                        content_stack_->setCurrentIndex(PAGE_DOWNLOAD);
                    }
                }
            });
    connect(settings_page_, &SettingsPage::account_feature_toggled, this,
            [this](bool enabled) {
                sync_account_navigation();
                sync_status_position();
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("account_feature_enabled", enabled);
                settings.endGroup();
                if (!enabled) {
                    const int current = content_stack_->currentIndex();
                    // UIP-002: share-management route (also hosted by library_) is not featAccount, do not jump
                    const bool on_account_library =
                        content_stack_->currentWidget() == library_ &&
                        library_->property("route").toString() != QStringLiteral("share-management");
                    if (on_account_library || current == PAGE_ACCOUNT || current == PAGE_FRIENDS
                        || current == PAGE_AIRDROP || current == PAGE_SHARE_GROUPS
                        || current == PAGE_SHARE_RECORDS) {
                        content_stack_->setCurrentIndex(PAGE_DOWNLOAD);
                    }
                }
            });
    connect(settings_page_, &SettingsPage::file_manager_entry_toggled, this,
            [this](bool enabled) {
                const bool applied = platform::set_file_manager_entry_enabled(enabled);
                if (!applied) {
                    settings_page_->set_file_manager_entry_enabled(platform::file_manager_entry_enabled());
                    QMessageBox::warning(this, tr("此电脑"),
                        tr("无法更新「设备和驱动器」中的 Falcon 入口，请检查当前用户的注册表和快捷方式权限。"));
                    return;
                }
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("file_manager_entry_enabled", enabled);
                settings.endGroup();
            });
    connect(settings_page_, &SettingsPage::stats_bar_toggled, this,
            [this](bool enabled) {
                sync_status_position();
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("stats_bar_enabled", enabled);
                settings.endGroup();
            });
    // B21③: 设置页「显示悬浮速度窗」开关即时生效 + 即时落盘（沿
    // clipboard 范式——勾选后直接关机也不丢，右键「关闭浮窗」也走此
    // 处理器统一收口：回写复选框 → toggled → 显隐 + 落盘）
    connect(settings_page_, &SettingsPage::float_widget_toggled, this,
            [this](bool enabled) {
                Q_UNUSED(enabled);
                // 三态策略下显隐由 sync_float_visibility 统一裁决
                // （策略 2 时 enabled=true 但无活动任务仍隐藏）
                sync_float_visibility();
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("float_widget_enabled", enabled);
                settings.endGroup();
            });
    // ui-next 三态策略切换：即时重估显隐（键由设置页自持久化）
    connect(settings_page_, &SettingsPage::float_policy_changed, this,
            [this](int) { sync_float_visibility(); });
    // 全局代理变更：立即重建应用层 QNetworkProxy
    connect(settings_page_, &SettingsPage::proxy_settings_changed, this,
            [this]() { apply_proxy_settings(); });
    connect(settings_page_, &SettingsPage::storage_nodes_requested, this,
            [this]() { side_bar_->activate_devices_page(); });
    connect(settings_page_, &SettingsPage::float_shape_changed, this,
            [this](bool compact) {
                if (speed_float_) speed_float_->setCompact(compact);
            });
    connect(speed_float_, &SpeedFloatWidget::compact_changed, this,
            [this](bool compact) {
                if (settings_page_) settings_page_->set_float_shape_compact(compact);
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("float_shape", compact ? QStringLiteral("compact")
                                                          : QStringLiteral("detail"));
                settings.endGroup();
            });
    connect(settings_page_, &SettingsPage::settings_changed, this, [this]() {
        save_settings();
        apply_settings_to_runtime();
        sync_status_position();
    });
    connect(settings_page_, &SettingsPage::diagnostics_withdraw_requested, this, []() {
        auto* app = QCoreApplication::instance();
        if (!app) return;
        auto* uploader = qobject_cast<DiagnosticsUploader*>(
            app->property("falcon_diagnostics_uploader").value<QObject*>());
        if (!uploader) return;
        const auto policy = DiagnosticsPolicy::from_settings();
        DiagnosticsUploadConfig config;
        config.enabled = policy.auto_send_summary_enabled;
        config.endpoint = policy.upload_endpoint;
        config.install_id = policy.install_id;
        uploader->configure(config);
        uploader->withdraw_all();
    });
    // 设置页三级切换：模式（浅色/深色/跟随系统）与家族（三家族）分别
    // 落盘热生效（沿浮窗/双击行为范式，不等「应用」按钮）
    connect(settings_page_, &SettingsPage::theme_mode_changed, this, &MainWindow::on_theme_mode_changed);
    connect(settings_page_, &SettingsPage::theme_family_changed, this, &MainWindow::on_theme_family_changed);
    // 设置页下拉框 → 下载页即时生效（经 set_display_style 回发
    // display_style_changed 完成落盘，程序化回写有 QSignalBlocker 不回环）
    connect(settings_page_, &SettingsPage::task_view_grid_changed, this,
            [this](bool grid_view) {
                if (download_page_) {
                    download_page_->set_display_style(
                        grid_view ? TaskDisplayStyle::Grid : TaskDisplayStyle::Table);
                }
            });
    // B18: 「已完成双击行为」即时落盘（沿 clipboard/浮窗范式）；下载页在
    // 双击事件时即时读取 QSettings，无需向下载页回写
    connect(settings_page_, &SettingsPage::completed_double_click_changed, this,
            [this](int action) {
                QSettings settings;
                settings.beginGroup("desktop");
                settings.setValue("completed_double_click_action", action);
                settings.endGroup();
            });
    if (theme_manager_) {
        settings_page_->set_theme_display(theme_manager_->current_theme() == ThemeType::Dark);
        settings_page_->set_theme_mode_display(static_cast<int>(theme_manager_->mode()));
        settings_page_->set_theme_family_display(static_cast<int>(theme_manager_->family()));
        connect(theme_manager_, &ThemeManager::theme_changed, settings_page_, [this](ThemeType theme) {
            if (settings_page_) {
                settings_page_->set_theme_display(theme == ThemeType::Dark);
            }
        });
        // 家族切换回写设置页下拉（模式下拉不随 theme_changed 移动——
        // 模式反映用户选择，跟随系统下解析出的亮暗不动下拉位置）
        connect(theme_manager_, &ThemeManager::theme_changed, this, [this](ThemeType) {
            if (toast_host_ && theme_manager_) toast_host_->apply_theme(theme_manager_->current_theme(), theme_manager_->family());
        });
        connect(theme_manager_, &ThemeManager::family_changed, this, [this](ThemeFamily) {
            if (toast_host_ && theme_manager_) toast_host_->apply_theme(theme_manager_->current_theme(), theme_manager_->family());
        });
        connect(theme_manager_, &ThemeManager::family_changed, settings_page_, [this](ThemeFamily family) {
            if (settings_page_) {
                settings_page_->set_theme_family_display(static_cast<int>(family));
            }
        });
    }

    // ============================================================
    // ui-next 新增页面（addWidget 顺序须与 PageIndex 枚举一致）
    // ============================================================
    auto* cross_device_page = new proto::CrossDevicePage(this);
    cross_device_page->setProperty("route", "cross-device");
    content_stack_->addWidget(cross_device_page);
    cross_device_page->set_external_remove_handler(true);
    connect(cross_device_page, &proto::CrossDevicePage::remove_device_requested, this,
            [this](const QString& id) {
                if (id.isEmpty()) return;
                // UIP-027: non-daemon keeps LocalStore removal; daemon calls pairRemoveDevice then re-pulls ledger.
                if (!settings_page_ || !settings_page_->is_daemon_mode_enabled()) {
                    LocalStore::instance().remove_paired_device(id);
                    refresh_proto_pages();
                    return;
                }
                falcon::daemon::rpc::JsonRpcClientConfig config;
                config.url = settings_page_->get_daemon_rpc_url().toStdString();
                config.secret = settings_page_->get_daemon_rpc_secret().toStdString();
                config.timeout_seconds = 10;
                auto* watcher = new QFutureWatcher<std::pair<bool, QString>>(this);
                connect(watcher, &QFutureWatcher<std::pair<bool, QString>>::finished, this,
                        [this, id, watcher]() {
                            const auto res = watcher->result();
                            watcher->deleteLater();
                            if (res.first) {
                                LocalStore::instance().remove_paired_device(id);
                                refresh_proto_pages();
                                refresh_paired_devices_from_daemon();
                            } else {
                                if (statusBar()) {
                                    statusBar()->showMessage(
                                        tr("Remove device failed: %1").arg(res.second), 8000);
                                }
                                refresh_paired_devices_from_daemon();
                            }
                        });
                watcher->setFuture(QtConcurrent::run([config, id]() -> std::pair<bool, QString> {
                    falcon::daemon::rpc::JsonRpcClient client(config);
                    falcon::daemon::rpc::JsonRpcError error;
                    const auto resp = client.call("falcon.pairRemoveDevice",
                                                  nlohmann::json::array({id.toStdString()}), &error);
                    if (!resp) {
                        return {false, error.message.empty() ? tr("unreachable daemon") : QString::fromStdString(error.message)};
                    }
                    if (resp->is_object() && resp->contains("removed") && !resp->at("removed").get<bool>()) {
                        return {false, tr("daemon reported device not removed")};
                    }
                    return {true, {}};
                }));
            });
    connect(cross_device_page, &proto::CrossDevicePage::show_code_requested,
            this, [this]() { open_show_code_dialog(); });
    connect(cross_device_page, &proto::CrossDevicePage::pair_code_requested,
            this, [this]() { open_pair_code_dialog(); });
    connect(cross_device_page, &proto::CrossDevicePage::login_requested,
            this, &MainWindow::open_login_dialog);
    connect(cross_device_page, &proto::CrossDevicePage::airdrop_requested,
            this, [this]() { content_stack_->setCurrentIndex(PAGE_AIRDROP); });

    auto* nas_nodes_page = new proto::NasNodesPage(this, storage_service_);
    nas_nodes_page->setProperty("route", "nas-nodes");
    content_stack_->addWidget(nas_nodes_page);
    connect(nas_nodes_page, &proto::NasNodesPage::add_node_requested,
            this, [this]() { open_add_node_dialog(); });
    // 打开节点远端目录（NAS-008）：切云盘页以节点配置直连并浏览
    connect(nas_nodes_page, &proto::NasNodesPage::browse_node_requested,
            this, [this](const CloudStorageConfig& config) {
                content_stack_->setCurrentIndex(PAGE_CLOUD);
                cloud_page_->open_storage_config(config);
            });
    // 向 Falcon Daemon 节点下发任务（NAS-009）：弹对话框收 URL/目录
    connect(nas_nodes_page, &proto::NasNodesPage::dispatch_task_requested,
            this, [this](const NasNode& node) {
                open_dispatch_task_dialog(node);
            });
    // 打开节点任务面板（NAS-014）：任务查看/暂停/继续/移除
    connect(nas_nodes_page, &proto::NasNodesPage::open_tasks_requested,
            this, [this](const NasNode& node) {
                open_nas_tasks_panel(node);
            });

    auto* airdrop_page = new proto::AirdropPage(this);
    airdrop_page->setProperty("route", "airdrop");
    content_stack_->addWidget(airdrop_page);
    connect(airdrop_page, &proto::AirdropPage::view_all_devices_requested,
            this, [this]() { open_workspace_page(QStringLiteral("nearby")); });
    connect(airdrop_page, &proto::AirdropPage::choose_local_file_requested, this, [this](const QString& preferred_device_id) {
        if (!daemon_is_loopback()) {
            QMessageBox::warning(this, tr("隔空传送"), tr("发送本机文件需要在本机运行 daemon。"));
            return;
        }
        const QString path = QFileDialog::getOpenFileName(this, tr("选择要传送的文件"));
        if (!path.isEmpty()) {
            start_device_transfer(path, preferred_device_id);
        }
    });
    connect(airdrop_page, &proto::AirdropPage::show_code_requested,
            this, [this]() { open_show_code_dialog(); });
    connect(airdrop_page, &proto::AirdropPage::pair_code_requested,
            this, [this]() { open_pair_code_dialog(); });
    connect(airdrop_page, &proto::AirdropPage::session_code_requested,
            this, [this]() { open_show_code_dialog(QStringLiteral("session")); });
    connect(airdrop_page, &proto::AirdropPage::share_records_requested,
            this, [this]() { content_stack_->setCurrentIndex(PAGE_SHARE_RECORDS); });
    // 链接传送（UI-SEND-005）：收到的链接可选新建下载——URL 预填进添加
    // 对话框，用户确认才下发（引擎不自动建任务）
    connect(airdrop_page, &proto::AirdropPage::create_download_requested,
            this, [this](const QString& url) {
                show_add_download_dialog(UrlDetector::parse_url(url), nullptr);
            });

    auto* nas_web_page = new proto::NasWebPage(this);
    connect(nas_web_page, &proto::NasWebPage::back_to_nodes_requested, this,
            [this] { content_stack_->setCurrentIndex(PAGE_NAS_NODES); });
    nas_web_page->setProperty("route", "nas-web");
    content_stack_->addWidget(nas_web_page);

    auto* account_page = new proto::AccountPage(this);
    account_page->setProperty("route", "account");
    content_stack_->addWidget(account_page);
    // ACC-SRV-004：账号页接账号服务端客户端——已登录态恢复时直接渲染云端
    // 设备节；登录/登出/资料更新经客户端信号刷新本页。
    ensure_account_client();
    account_page->set_account_client(account_client_);
    connect(account_page, &proto::AccountPage::home_requested, this, [this] { open_workspace_page("profile"); });
    connect(account_page, &proto::AccountPage::edit_profile_requested,
            this, [this]() { open_edit_profile_dialog(); });
    connect(account_page, &proto::AccountPage::change_email_requested, this,
            [this]() {
                proto::ChangeEmailDialog dialog(account_client_, this);
                dialog.exec();
            });
    connect(account_page, &proto::AccountPage::device_management_requested, this, [this] {
        // UIP-048: when signed out and no sessions area jump to cross-device devices area (not friends page)
        content_stack_->setCurrentIndex(PAGE_CROSS_DEVICE);
        side_bar_->select_page("cross-device");
    });
    connect(account_page, &proto::AccountPage::friends_requested,
            this, [this]() { content_stack_->setCurrentIndex(PAGE_FRIENDS); });
    connect(account_page, &proto::AccountPage::share_groups_requested,
            this, [this]() { content_stack_->setCurrentIndex(PAGE_SHARE_GROUPS); });
    connect(account_page, &proto::AccountPage::share_records_requested,
            this, [this]() { content_stack_->setCurrentIndex(PAGE_SHARE_RECORDS); });
    connect(account_page, &proto::AccountPage::login_requested,
            this, [this]() { open_login_dialog(); });

    auto* friends_page = new proto::FriendsPage(this);
    friends_page->setProperty("route", "friends");
    content_stack_->addWidget(friends_page);
    // ACC-SRV-005：好友/分享组页接账号服务端客户端——已登录态渲染云端
    // 关系与组、动作走服务端；未登录维持本地原型口径
    friends_page->set_account_client(account_client_);
    connect(friends_page, &proto::FriendsPage::pair_code_requested,
            this, [this]() { open_pair_code_dialog(); });

    auto* share_groups_page = new proto::ShareGroupsPage(this);
    connect(share_groups_page, &proto::ShareGroupsPage::profile_requested, this,
            [this](const QString& id) {
                open_workspace_page(QStringLiteral("profile"), id, 0);
            });
    share_groups_page->setProperty("route", "share-groups");
    content_stack_->addWidget(share_groups_page);
    share_groups_page->set_account_client(account_client_);

    auto* share_records_page = new proto::ShareRecordsPage(this);
    share_records_page->setProperty("route", "share-records");
    content_stack_->addWidget(share_records_page);

    download_stats_page_ = new DownloadStatsPage(this);
    content_stack_->addWidget(download_stats_page_);
    connect(download_stats_page_, &DownloadStatsPage::back_requested,
            this, [this]() { content_stack_->setCurrentIndex(PAGE_DOWNLOAD); });

    upload_page_ = new UploadPage(false, this);
    upload_history_page_ = new UploadPage(true, this);
    for (auto* page : {upload_page_, upload_history_page_}) {
        content_stack_->addWidget(page);
        connect(page, &UploadPage::limit_requested, this, [this] { edit_rate_limit(true); });
        connect(page, &UploadPage::stop_requested, download_page_, &DownloadPage::stop_seeding_requested);
        connect(page, &UploadPage::details_requested, download_page_, &DownloadPage::file_details_requested);
        connect(page, &UploadPage::show_history_requested, this,
                [this] { open_workspace_page(QStringLiteral("upload-history")); });
        connect(page, &UploadPage::show_uploads_requested, this,
                [this] { open_workspace_page(QStringLiteral("uploading")); });
        connect(page, &UploadPage::seed_requested, this, [this](falcon::TaskId) {
            notify_user(tr("选择文件做种"),
                        tr("生产引擎在下载完成后按做种策略自动启动做种；"
                           "当前没有按需启动做种的 RPC，可在文件详情查看任务。"));
        });
    }

    library_ = new LibraryPage(this);
    content_stack_->addWidget(library_);

    // ui-next 屏6：我的资源（内置资源管理器）——与「已完成」同批文件的资源视角
    my_library_page_ = new proto::MyLibraryPage(this);
    content_stack_->addWidget(my_library_page_);
    connect(settings_page_, &SettingsPage::media_settings_requested,
            my_library_page_, &proto::MyLibraryPage::show_media_settings);
    connect(my_library_page_, &proto::MyLibraryPage::play_requested,
            this, &MainWindow::play_media_file);
    connect(my_library_page_, &proto::MyLibraryPage::source_connect_requested,
            this, [this](const QString& route) { open_workspace_page(route); });
    connect(top_bar_, &TopBar::libraryClicked, this, [this] {
        open_workspace_page(QStringLiteral("my-library"));
    });
    connect(library_, &LibraryPage::navigate_requested, this,
            [this](const QString& route, const QString& author, int section) {
                open_workspace_page(route, author, section);
            });
    connect(library_, &LibraryPage::chat_requested, this,
            [this](const QString& author_id) {
                // UIP-053: messaging is an account feature; signed-out users get
                // the login dialog, otherwise the contact is selected directly.
                if (!settings_page_ || !settings_page_->is_account_feature_enabled()
                    || !account_client_ || !account_client_->is_signed_in()) {
                    open_login_dialog();
                    return;
                }
                QList<FriendUser> contacts = messages_->contacts();
                for (const auto& local : LocalStore::instance().friends()) {
                    bool found = false;
                    for (const auto& c : contacts) if (c.falcon_id == local.id) { found = true; break; }
                    if (!found) contacts.append(FriendUser{local.id, local.name, false});
                }
                messages_->set_contacts(contacts);
                open_workspace_page("messages");
                messages_->select_contact(author_id);
            });
    connect(library_, &LibraryPage::route_changed, this, [this](const QString& route) {
        if (content_stack_->currentWidget() == library_)
            side_bar_->select_page(route == "catalog" || route == "resource" ? QString("discovery") : route);
    });
    connect(library_, &LibraryPage::counts_changed, this, [this](int following, int favorites) {
        side_bar_->set_count("following", following);
        side_bar_->set_count("favorites", favorites);
    });
    connect(library_, &LibraryPage::download_requested, this, [this](const QString& url) {
        show_add_download_dialog(UrlDetector::parse_url(url), nullptr);
    });
    connect(library_, &LibraryPage::locate_requested, download_page_, &DownloadPage::open_task_folder);
    connect(discovery_page_, &DiscoveryPage::catalog_requested, this, [this] { open_workspace_page("catalog"); });
    connect(download_page_, &DownloadPage::publish_requested, this, [this](const QString& path) {
        if (active_daemon_config_ && !daemon_is_loopback()) {
            QMessageBox::warning(this, tr("发布资源"), tr("请先将远程文件取回本机。"));
            return;
        }
        open_workspace_page("share-management");
        library_->publish(path);
    });
    connect(account_client_, &AccountClient::profile_loaded, this, &MainWindow::sync_account_navigation);
    messages_ = new MessagesPage(this);
    content_stack_->addWidget(messages_);
    auto* plugins = new PluginMarket([this](const QString& id) {
        content_stack_->setCurrentWidget(cloud_page_);
        cloud_page_->open_preset(id);
    }, content_stack_);
    content_stack_->addWidget(plugins);
    connect(top_bar_, &TopBar::pluginsClicked, this, [this, plugins] {
        content_stack_->setCurrentWidget(plugins);
    });
    connect(messages_, &MessagesPage::login_requested, this, &MainWindow::open_login_dialog);
    connect(messages_, &MessagesPage::cross_device_requested, this,
            [this] { open_workspace_page(QStringLiteral("cross-device")); });
    connect(messages_, &MessagesPage::friends_requested, this, [this] {
        if (account_client_->is_signed_in()) account_client_->fetch_friends();
    });
    connect(account_client_, &AccountClient::avatar_saved, this, [this](const QString& path) {
        if (!account_client_->is_signed_in()) return;
        avatar_path_ = path;
        sync_account_navigation();
    });
    connect(messages_, &MessagesPage::unread_changed, side_bar_, &SideBar::set_unread_count);
    connect(messages_, &MessagesPage::unread_changed, top_bar_, &TopBar::set_unread_count);
    connect(messages_, &MessagesPage::transfer_requested,
            [this](const QString& id, const QString& name) {
                // UIP-052: match the open conversation's paired receiver by id/name
                content_stack_->setCurrentIndex(PAGE_AIRDROP);
                if (auto* airdrop = findChild<proto::AirdropPage*>()) {
                    // Friend row -> paired receiver: id wins, name is
                    // only a fallback (UI-SOC-002).
                    QVector<ReceiverCandidate> candidates;
                    for (const auto& d : LocalStore::instance().paired_devices()) {
                        candidates.push_back({d.id, d.name});
                    }
                    const QString matched_id =
                        match_paired_receiver(id, name, candidates);
                    airdrop->select_device(matched_id);
                    if (matched_id.isEmpty() && statusBar()) {
                        statusBar()->showMessage(
                            tr("未找到会话好友「%1」对应的已配对设备，请先完成配对。")
                                .arg(name.isEmpty() ? id : name), 8000);
                    }
                }
            });
    connect(account_client_, &AccountClient::signed_out, messages_, &MessagesPage::reset);
    connect(account_client_, &AccountClient::friends_loaded, this, [this](qint64, const QList<FriendUser>& users) {
        if (!account_client_->is_signed_in()) return;
        auto contacts = users;
        for (const auto& local : LocalStore::instance().friends()) {
            const auto found = std::find_if(contacts.cbegin(), contacts.cend(), [&local](const FriendUser& user) {
                return user.falcon_id == local.id;
            });
            if (found == contacts.cend()) contacts.append(FriendUser{local.id, local.name, false});
        }
        QSet<QString> offline_ids;
        for (const auto& u : users) if (!u.online) offline_ids.insert(u.falcon_id);
        messages_->set_offline_known_ids(offline_ids);
        messages_->set_contacts(contacts);
    });
    connect(friends_page, &proto::FriendsPage::transfer_to_friend_requested, this,
            [this](const QString& id, const QString& name) {
                // UIP-049: jump to Airdrop and match paired devices by id/name; if unmatched keep unselected and show status bar hint
                content_stack_->setCurrentIndex(PAGE_AIRDROP);
                if (auto* airdrop = findChild<proto::AirdropPage*>()) {
                    QString matched_id;
                    for (const auto& d : LocalStore::instance().paired_devices()) {
                        if ((!id.isEmpty() && d.id == id)
                            || (!name.isEmpty() && d.name == name)) {
                            matched_id = d.id;
                            break;
                        }
                    }
                    airdrop->select_device(matched_id);
                    if (matched_id.isEmpty() && statusBar()) {
                        statusBar()->showMessage(
                            tr("未找到好友「%1」对应的已配对设备，请先完成配对。")
                                .arg(name.isEmpty() ? id : name), 8000);
                    }
                }
            });
    connect(friends_page, &proto::FriendsPage::profile_requested, this,
            [this](const QString& id) {
                // Others' public profile is viewable without sign-in (UIP-054).
                open_workspace_page(QStringLiteral("profile"), id, 0);
            });
    connect(messages_, &MessagesPage::profile_requested, this,
            [this](const QString& id) {
                open_workspace_page(QStringLiteral("profile"), id, 0);
            });
    connect(friends_page, &proto::FriendsPage::chat_requested, this, [this](const QString& id) {
        // UIP-050: synchronously prefill local friends (merging cached cloud contacts) before selecting contact when cloud list has not returned
        QList<FriendUser> contacts = messages_->contacts();
        for (const auto& local : LocalStore::instance().friends()) {
            bool found = false;
            for (const auto& c : contacts) if (c.falcon_id == local.id) { found = true; break; }
            if (!found) contacts.append(FriendUser{local.id, local.name, false});
        }
        messages_->set_contacts(contacts);
        open_workspace_page("messages");
        messages_->select_contact(id);
    });
    auto* nearby = new NearbyPage(this);
    content_stack_->addWidget(nearby);
    connect(nearby, &NearbyPage::pair_requested, this,
            [this] { open_pair_code_dialog(); });
    if (auto* airdrop = findChild<proto::AirdropPage*>()) {
        connect(nearby, &NearbyPage::candidates_changed,
                airdrop, &proto::AirdropPage::set_nearby_candidates);
    }
    connect(airdrop_page, &proto::AirdropPage::pair_candidate_requested, this,
            [this](const QString&, const QString& endpoint) {
                open_pair_code_dialog(endpoint);
            });
    connect(nearby, &NearbyPage::add_node_requested, this, [this] { open_add_node_dialog(); });
    connect(nearby, &NearbyPage::transfer_requested, this, [this] { content_stack_->setCurrentIndex(PAGE_AIRDROP); });
    connect(nearby, &NearbyPage::pair_endpoint_requested, this,
            [this](const QString& address) { open_pair_code_dialog(address); });
    connect(nearby, &NearbyPage::transfer_to_requested, this,
            [this](const QString& device_id) {
                content_stack_->setCurrentIndex(PAGE_AIRDROP);
                if (auto* airdrop = findChild<proto::AirdropPage*>()) airdrop->select_device(device_id);
            });
    connect(nearby, &NearbyPage::storage_requested, this, [this] { content_stack_->setCurrentIndex(PAGE_NAS_NODES); });
    connect(nearby, &NearbyPage::storage_candidate_requested, this,
            [this](const NearbyDevice& candidate) { open_add_node_dialog(&candidate); });
    connect(nearby, &NearbyPage::localsend_send_requested, this,
            [this](const NearbyDevice& candidate) {
                const QString path = QFileDialog::getOpenFileName(
                    this, tr("通过 LocalSend 发送文件"));
                if (path.isEmpty()) return;
                auto* app = QCoreApplication::instance();
                auto* service = app ? qobject_cast<LocalSendTransferService*>(
                    app->property("falcon_localsend_transfer").value<QObject*>())
                                    : nullptr;
                if (!service) {
                    QMessageBox::warning(this, tr("LocalSend"),
                                         tr("传输服务尚未初始化。"));
                    return;
                }
                service->send_file(candidate, path,
                    [this](const LocalSendSendResult& result) {
                        if (result.ok) {
                            QMessageBox::information(this, tr("LocalSend"),
                                                     tr("文件已发送。"));
                        } else {
                            QMessageBox::warning(this, tr("LocalSend"), result.error);
                        }
                    });
            });
    auto* lan_resources = new LanResourcesPage(this);
    content_stack_->addWidget(lan_resources);
    auto* sniff = new SniffResourcesPage(this);
    content_stack_->addWidget(sniff);
    connect(sniff, &SniffResourcesPage::direct_download_requested,
            this, &MainWindow::on_direct_download_requested);
    connect(lan_resources, &LanResourcesPage::download_requested, this,
            [this](const QString& url) { show_add_download_dialog(UrlDetector::parse_url(url), nullptr); });
    connect(lan_resources, &LanResourcesPage::locate_requested, download_page_,
            &DownloadPage::open_task_folder);
    connect(nas_nodes_page, &proto::NasNodesPage::web_requested, this, [this] { content_stack_->setCurrentIndex(PAGE_NAS_WEB); });

    const auto stage_cloud_upload = [this](const QString& path) {
        if (path.trimmed().isEmpty()) {
            return;
        }
        if (active_daemon_config_ && !daemon_is_loopback()) {
            QMessageBox::warning(this, tr("添加到云盘"),
                tr("文件位于远程下载节点。请先取回本机，再从云盘页上传。"));
            return;
        }
        content_stack_->setCurrentIndex(PAGE_CLOUD);
        cloud_page_->begin_external_upload(path);
    };
    connect(download_page_, &DownloadPage::file_details_requested, this,
            [this, stage_cloud_upload](const falcon::daemon::rpc::TaskSnapshot& snapshot) {
                proto::TaskDetailDialog dialog(snapshot, extraction_service_, this);
                connect(&dialog, &proto::TaskDetailDialog::add_to_cloud_requested,
                        this, [&dialog, snapshot, stage_cloud_upload](const QString& file_path) {
                            // UIP-070: defense against uploading partial downloads (do not close dialog or jump to cloud page)
                            if (snapshot.status != falcon::TaskStatus::Completed) {
                                return;
                            }
                            dialog.accept();
                            stage_cloud_upload(file_path);
                        });
                dialog.exec();
            });
    connect(download_page_, &DownloadPage::add_to_cloud_requested, this, stage_cloud_upload);
    // ui-next 边下边播：任务行「播放」→ 按设置页「播放」组拉起播放器
    connect(download_page_, &DownloadPage::play_requested, this,
            [this](const QString& path) {
                if (QSettings().value(QStringLiteral("playback/stream_enabled"), true).toBool()) {
                    play_media_file(path);
                }
            });

    // F-DL-EXTRACT: 右键「解压到…」→ 同包不忙则起作业；「自动解压」子菜单
    // 选择 → 落 QSettings 每任务覆盖（always/never/清除）
    connect(download_page_, &DownloadPage::extract_archive_requested, this,
            [this](const QString& archive_path, const QString& dest_dir) {
                if (!extraction_service_) {
                    return;
                }
                if (extraction_service_->active_job_for(archive_path) > 0) {
                    if (system_tray_ && system_tray_->isVisible()) {
                        system_tray_->showMessage(
                            tr("Extracting"),
                            tr("%1\nAn extraction job is already running.")
                                .arg(QFileInfo(archive_path).fileName()),
                            QSystemTrayIcon::Information, 2000);
                    }
                    return;
                }
                extraction_service_->extract_to(archive_path, dest_dir);
            });
    connect(download_page_, &DownloadPage::auto_extract_override_requested,
            this, [](const QString& task_id, const QString& mode) {
                ExtractionService::set_task_auto_override(task_id, mode);
            });
}

} // namespace falcon::desktop
