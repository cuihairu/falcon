/**
 * @file main_window.hpp
 * @brief 主窗口类
 * @author Falcon Team
 * @date 2025-12-27
 */

#pragma once

#include <QMainWindow>
#include <QHash>
#include <QVector>
#include <QString>
#include <QTimer>
#include <memory>
#include <QPointer>
#include <functional>
#include <optional>
#include <QStackedWidget>
#include <QSystemTrayIcon>

#include <falcon/types.hpp>

#include <rpc/rpc_snapshots.hpp>
#include <rpc/json_rpc_client.hpp>
#include <vector>

#include "widgets/tray_status.hpp"
#include "services/linux_tray_exit_policy.hpp"

#ifdef FALCON_DESKTOP_TESTING
// 真 MainWindow 级回归测试的测试入口（tests/feature_flags_test.cpp，
// F-FLAG-001）：friend 在 MainWindow 私有段声明，仅测试构建可见。
class QAction;
class MainWindowTestPeer;
#endif

class QCloseEvent;

namespace falcon::desktop {

// 前向声明
enum class DownloadViewMode : int;
struct NasNode;
struct PairedDevice;
struct ToastAction;
struct DevicePickRow;
struct NearbyDevice;

class SideBar;
class TopBar;
class StatusBar;
class DownloadPage;
class LibraryPage;
class MessagesPage;
class UploadPage;
class DownloadStatsPage;
class DiscoveryPage;
class TrashPage;
class CloudPage;
class StorageService;
class SettingsPage;
class ClipboardMonitor;
class HttpIpcServer;
class ThemeManager;
class SpeedFloatWidget;
class ToastHost;
class DownloadService;
struct DownloadRequestDefaults;
class ExtractionService;
class AccountClient;
class UpdateChecker;
struct UrlInfo;
struct IncomingDownloadRequest;

namespace proto {
class CrossDevicePage;
class NasNodesPage;
class AirdropPage;
class AccountPage;
class FriendsPage;
class ShareGroupsPage;
class ShareRecordsPage;
class NasWebPage;
class MyLibraryPage;
class PairCodeDialog;
}

/**
 * @brief 主窗口类
 *
 * 包含可收放的侧边导航栏和内容区域。
 * 下载能力经 DownloadService 提供（进程内引擎或 daemon RPC 后端），
 * 本类不再直接持有 DownloadEngine。
 */
class MainWindow : public QMainWindow
{
    Q_OBJECT
    // 真 MainWindow 级回归测试（tests/feature_flags_test.cpp，F-FLAG-001）
    // 驱动私有入口：托盘退出（保存+关闭）与设置落盘。测试链接进的是与
    // 主程序同一份对象库，不走 QMetaObject::invokeMethod（QObject::connect
    // 允许取私有槽地址）。

public:
    /// Pull daemon paired ledger (falcon.connectionStatus) and push to pages; LocalStore fallback off daemon (UIP-026)
    void refresh_paired_devices_from_daemon();
    /// Set completion toast batching window in ms (default 1500; test helper)
    void set_toast_batch_interval_for_test(int ms)
    {
        setProperty("toastBatchIntervalMs", qMax(20, ms));
    }
    /// Push a paired device snapshot to CrossDevice/Airdrop/Nearby/NasWeb pages (also test seam)
    void apply_paired_devices_snapshot(const QVector<PairedDevice>& devices);
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

protected:
    void showEvent(QShowEvent* event) override;

    /** 主窗尺寸变化时重定位应用内 toast（底部居中） */
    void resizeEvent(QResizeEvent* event) override;

    /** 窗口最大化状态变化时同步顶栏按钮图标(最大化/还原) */
    void changeEvent(QEvent* event) override;

    /**
     * @brief qApp 级事件过滤器:无边框窗口 8 向边缘缩放
     *
     * 必须挂在 qApp 上——中央控件(表格/滚动区)会吞掉自身鼠标事件,
     * MainWindow 的 mousePressEvent 收不到;而对单个子控件装过滤器
     * 只拦发给该对象的事件,拦不到孙子辈。谓词保持廉价
     * (isWidgetType → window()==this → 非最大化)。
     */
    bool eventFilter(QObject* obj, QEvent* event) override;

public slots:
    void open_url(const QString& url);
    /// 「此电脑」入口等外部唤起：按路由打开工作区页面（如 my-library）
    void open_page_route(const QString& route);

private:
    /// 「我的资源」/任务行「播放」：按设置页「播放」组拉起播放器
    void play_media_file(const QString& path);

private slots:
    /**
     * @brief Handle detected URL from clipboard
     */
    void on_url_detected(const UrlInfo& url_info);

    // 系统托盘槽函数
    void on_tray_activated(QSystemTrayIcon::ActivationReason reason);
    void on_tray_show_clicked();

    // 主题切换槽函数（设置页三级切换：0=浅色 / 1=深色 / 2=跟随系统）
    void on_theme_mode_changed(int mode);
    /// 主题家族（0=Warm / 1=Cold / 2=Graphite）
    void on_theme_family_changed(int family);

    void on_download_requested(const IncomingDownloadRequest& request);
    void on_new_task_requested();
    void on_configured_download_requested(const QString& url);
    void on_direct_download_requested(const QString& url, bool start_immediately);
    void on_remove_task_requested(falcon::TaskId id);
    /// 彻底删除（永久删除文件与记录，不进回收站）
    void on_purge_task_requested(falcon::TaskId id);
    /// 重命名已完成文件（todo UI-DL-006）
    void on_rename_task_requested(falcon::TaskId id, const QString& new_name);
    /// 移动已完成文件到目标目录（todo UI-DL-009）
    void on_move_task_requested(falcon::TaskId id, const QString& target_dir);
    /// 成品移动结果（失败弹窗，成功静默——快照刷新后路径自然更新）
    void on_task_move_finished(falcon::TaskId id, bool ok, const QString& reason);
    /// 成品重命名结果（失败弹窗；成功随快照刷新自然更新）
    void on_task_rename_finished(falcon::TaskId id, bool ok, const QString& reason);
    void on_remove_finished_tasks_requested();
    void on_redownload_requested(const QString& url, const QString& output_dir);
    void on_priority_changed(falcon::TaskId id, falcon::TaskPriority priority);
    void on_minimize_requested();
    void on_maximize_requested();
    void on_close_requested();

    // DownloadService 事件（已投递到 GUI 线程）
    void on_tasks_refreshed(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);
    void on_stats_refreshed(falcon::daemon::rpc::GlobalStats stats);
    void on_task_add_failed(const QString& url, const QString& reason);
    void on_task_completed(falcon::TaskId id, const QString& output_path);
    void on_task_failed(falcon::TaskId id, const QString& error_message);
    /// 下载完成时按「每任务覆盖 + 全局开关」决定是否自动解压
    /// （todo F-DL-EXTRACT；压缩包成品 + 库已接入 + 同包不忙才起作业）
    void maybe_auto_extract(falcon::TaskId id, const QString& output_path);

private:
#ifdef FALCON_DESKTOP_TESTING
    // friend 名在类作用域首个查找到即绑定：必须与类同作用域声明，再用
    // 全局前置声明 + using 暴露给测试；必须在此连同命名空间限定书写——
    // 不限定名会绑定到 falcon::desktop::MainWindowTestPeer，测试侧的
    // ::MainWindowTestPeer 拿不到访问权。
    friend class ::MainWindowTestPeer;
#endif
    void closeEvent(QCloseEvent* event) override;
    void setup_ui();
    void create_top_bar();
    void create_side_bar();
    void create_content_area();
    void create_pages();
    void setup_clipboard_monitor();
    void setup_ipc_server();
    void setup_system_tray();
    /// 托盘状态面（todo UI-TRAY-001）：由任务快照派生四态并刷新图标/提示
    void update_tray_activity(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);
    void setup_speed_float();
    void ensure_download_service();
    void update_global_search_results(const QString& query, int category);
    void activate_global_search_result(const QString& action, const QString& value);
    /// Clipboard write that stays clear of the clipboard monitor's polled read
    void copy_text_to_clipboard(const QString& text);
    DownloadRequestDefaults request_defaults() const;
    void show_batch_download_dialog(const QStringList& urls, const QString& directory = {});
    void show_add_download_dialog(UrlInfo url_info, const IncomingDownloadRequest* request_context);
    /// 重新下载对话框（差异 42）：预填原文件名 + 原保存目录，确认后沿用
    /// 同一 redownload 路径（原目录 + 同名不覆盖），取消不建任务
    void show_redownload_dialog(const QString& url, const QString& output_dir);
    /** 数据变化后刷新全部本地数据页（设备域 + 社交域） */
    void refresh_proto_pages();

    // ui-next 弹层入口（本地闭环：数据落 LocalStore）
    void open_show_code_dialog(const QString& purpose = QStringLiteral("airdrop"));
    void open_pair_code_dialog(const QString& endpoint = QString());
    void open_add_node_dialog(const NearbyDevice* candidate = nullptr);
    /// 向 Falcon Daemon 节点下发任务（todo NAS-009）：弹 DispatchTaskDialog
    /// 收 URL/保存目录，经 Falcon JSON-RPC 提交节点执行
    void open_dispatch_task_dialog(const NasNode& node);
    /// 打开节点任务面板（todo NAS-014）：NasTasksDialog + 签名声明客户端
    void open_nas_tasks_panel(const NasNode& node);
    /// 执行下发（open_dispatch_task_dialog 确认后调用）：节点 RPC addUri，
    /// 结果弹窗回显（gid / 错误）
    void run_node_dispatch(const NasNode& node, const QString& url,
                           const QString& directory);
    /// DDC-004a 真实配对（PairCodeDialog 连接确认后调用）：本端 daemon
    /// falcon.pairEnter 经对端 RPC 码窗完成 SPAKE2 链，双向入册真实设备
    void run_real_pairing(const QString& code, const QString& peer_endpoint,
                          QPointer<proto::PairCodeDialog> dialog);
    /// 「发送到其他设备」（todo UI-D2D-001）：daemon 模式拉配对台账 +
    /// 逐台在线探针（falcon.connectionStatus / connectionCheck）弹
    /// DevicePickerDialog，确认后 falcon.transferSubmit 下发
    void start_device_transfer(const QString& file_path, const QString& preferred_device_id = {});
    /// Return its id when matched in online candidates (send directly without picker); empty to fall back to picker when unmatched/offline
    static QString resolve_preferred_transfer_target(const QVector<DevicePickRow>& rows,
                                                     const QString& preferred_device_id);
    void setup_device_transfers();
    bool daemon_is_loopback() const;
    /// 设备间传输轮询（~1s QTimer，daemon 模式）：falcon.transferStatus
    /// 全量行喂 DownloadPage 的「设备间传输」合成行
    void poll_device_transfers();
    void open_login_dialog();
    void ensure_account_client();
    void sync_account_navigation();
    void sync_status_position();
    void edit_rate_limit(bool upload);
    void open_workspace_page(const QString& key);
    void open_workspace_page(const QString& key, const QString& author, int section);
    void open_edit_profile_dialog();
    bool add_download_task(const QString& url, bool start_immediately);
    /// 带 output_directory / auto_file_renaming 的变体（todo UI-DL-008
    /// 重新下载：沿用原保存目录 + 同名不覆盖）；dir 为空回默认下载目录
    bool add_download_task(const QString& url, bool start_immediately,
                           const QString& output_directory, bool auto_rename);
    void load_settings();
    void save_settings() const;
    /// 托盘「退出 Falcon」(测试入口见 MainWindowTestPeer)
    void on_tray_quit_clicked();
    void apply_settings_to_runtime();
    /// 悬浮速度窗三态策略生效：0=永久关闭 / 1=总显示 / 2=仅下载时显示
    /// （策略 2 按 latest_task_snapshots_ 中的活动任务数判定，任务刷新时重估）
    void sync_float_visibility();
    /// 全局代理生效（设置页「网络连接」组；QNetworkProxy 应用层代理，
    /// 局域网发现与 daemon RPC 不经过 Qt 网络栈、始终直连）
    void apply_proxy_settings();

    /** 启动静默检查更新（设置开启才检查；仅托盘通知，不打扰其余场景） */
    void check_for_updates_on_startup();

    /** 常规设置「启动时打开」：恢复上次页面（startup_page=1 时按
        general/last_page_index 回到退出前所在页） */
    void restore_startup_page();

    /** 命中窗口边缘 6px 缩放带时返回对应边(无边框窗口 resize 光标与拖拽判定) */
    Qt::Edges resize_edge_for(const QPoint& global_pos) const;

    /// 「新建任务」动作本体（差异 50）：快捷键 Ctrl+N 挂在窗口 QAction 上，
    /// 托盘「新建任务」菜单项按同一 QKeySequence 展示提示，二者不重复绑定
    QAction* new_task_action_ = nullptr;

    // 顶部工具栏
    TopBar* top_bar_;

    // 侧边导航栏
    SideBar* side_bar_;

    // 底部状态栏
    StatusBar* status_bar_;

    // 内容区域
    QStackedWidget* content_stack_;

    // 页面实例
    QSharedPointer<StorageService> storage_service_;  // 全应用共享（云盘页/NAS 节点页/添加节点）
    DownloadPage* download_page_;
    LibraryPage* library_ = nullptr;
    proto::MyLibraryPage* my_library_page_ = nullptr;
    MessagesPage* messages_ = nullptr;
    QString avatar_path_;
    UploadPage* upload_page_ = nullptr;
    UploadPage* upload_history_page_ = nullptr;
    DownloadStatsPage* download_stats_page_ = nullptr;
    DiscoveryPage* discovery_page_ = nullptr;
    TrashPage* trash_page_;
    CloudPage* cloud_page_ = nullptr;
    SettingsPage* settings_page_;

    // Clipboard monitoring
    ClipboardMonitor* clipboard_monitor_;

    // 浏览器扩展 IPC
    HttpIpcServer* ipc_server_;

    // 系统托盘
    QSystemTrayIcon* system_tray_;
    QMenu* tray_menu_;
    /// 当前托盘状态（todo UI-TRAY-001；仅在状态变化时换图标/提示）
    TrayActivity tray_activity_ = TrayActivity::Idle;

    // 主题管理
    ThemeManager* theme_manager_;

    // 悬浮速度窗（迷你胶囊和详情卡，置顶可拖动；位置自持久化、外观走设置页）
    SpeedFloatWidget* speed_float_;
    // 应用内 toast（ui-next 两层通知模型：前台仅应用内提醒；宿主主窗底部浮层）
    ToastHost* toast_host_ = nullptr;
    struct PendingCompletionToast { QString name; QString path; quint64 bytes = 0; };
    QTimer* toast_batch_timer_ = nullptr;
    QVector<PendingCompletionToast> pending_completion_toasts_;
    /// 两层通知裁决：前台 + 「仅应用内提醒」→ toast；否则系统通知。
    /// error=true 时另受「错误提醒」开关约束
    void notify_user(const QString& title, const QString& message, bool error = false);
    /// Notification sound (UIP-014: QApplication::beep() by default, hook injectable for tests)
    void play_notification_sound();
    /// Flush aggregated completion batch into a single toast card (UIP-083)
    void flush_completion_toasts();
    /// Show toast with optional actions on foreground layer, or fall back to notify_user
    void show_toast_with_actions(const QString& title, const QString& message, bool error,
                                 const QVector<ToastAction>& actions);
    /// Open task detail dialog for failed toast View action (records lastDetailOpenedTaskId)
    void open_task_detail_snapshot(const falcon::daemon::rpc::TaskSnapshot& snap);
    static std::function<void()> notification_sound_hook_;
    /// UI-UX-009：无系统托盘时的退出确认入口（测试可注入，避免模态框挂起）
    static std::function<linux_tray_exit_policy::Choice(QWidget*)> exit_confirmation_hook_;

    // 下载服务（worker 线程 + 后端抽象）
    bool batch_open_ = false;
    DownloadService* download_service_;

    // 解压作业服务（todo F-DL-EXTRACT；右键「解压到…」/ 完成时自动解压）
    ExtractionService* extraction_service_ = nullptr;

    // 账号服务端客户端（ACC-SRV-004；邮箱验证注册/登录、会话/资料/设备/换邮箱）
    AccountClient* account_client_ = nullptr;

    // 启动检查更新（设置页内的检查器归 SettingsPage 自持）
    UpdateChecker* update_checker_;
    QTimer* update_check_timer_ = nullptr;

    // 最近一轮任务快照的 URL 映射（错误通知里显示文件名用）
    QHash<qulonglong, QString> task_url_by_id_;

    // 最近一轮快照缓存（浏览器扩展 IPC /v1/tasks、/v1/stats 的数据源）
    std::vector<falcon::daemon::rpc::TaskSnapshot> latest_task_snapshots_;
    falcon::daemon::rpc::GlobalStats latest_stats_{};

    // 设备间传输轮询（todo UI-D2D-001；daemon 模式才创建，~1s）
    QTimer* device_transfer_timer_ = nullptr;
    bool device_transfer_poll_in_flight_ = false;
    std::optional<falcon::daemon::rpc::JsonRpcClientConfig> active_daemon_config_;

    // 边缘缩放光标当前是否由本类设置(true 才在离开边缘带时恢复箭头)
    bool resize_cursor_active_ = false;
    /// 上次页面索引回写闸门：启动恢复完成前不持久化，避免覆盖已存索引
    bool startup_restore_done_ = false;
    QWidget* modal_scrim_ = nullptr;

    // 页面索引（须与 create_pages 中 addWidget 顺序一致）
    enum PageIndex {
        PAGE_DOWNLOAD = 0,
        PAGE_CLOUD,
        PAGE_DISCOVERY,
        PAGE_TRASH,
        PAGE_SETTINGS,
        // ui-next 新增页面
        PAGE_CROSS_DEVICE,
        PAGE_NAS_NODES,
        PAGE_AIRDROP,
        PAGE_NAS_WEB,
        PAGE_ACCOUNT,
        PAGE_FRIENDS,
        PAGE_SHARE_GROUPS,
        PAGE_SHARE_RECORDS,
        PAGE_DOWNLOAD_STATS,
        PAGE_COUNT
    };
};

} // namespace falcon::desktop
