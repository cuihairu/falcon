/**
 * @file settings_page.hpp
 * @brief Settings page for application configuration
 * @author Falcon Team
 * @date 2025-12-28
 */

#pragma once

#include <QWidget>

#include <functional>
#include <string>
#include <vector>
#include "services/resource_site_policy.hpp"
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QLineEdit>
#include <QComboBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QLabel>
#include <QScrollArea>
#include <QButtonGroup>
#include <QTableWidget>

namespace falcon::desktop {
namespace ui { class McpConfigPreview; }

class UpdateChecker;

/**
 * @brief Settings page
 *
 * Provides configuration options for the application including:
 * - Clipboard monitoring
 * - Download settings
 * - Connection settings
 * - Notification settings
 */
class SettingsPage : public QWidget
{
    Q_OBJECT

public:
    explicit SettingsPage(QWidget* parent = nullptr);
    ~SettingsPage() override = default;

    void show_search_engines();
    /// UI-UX-002: inject candidate site templates (purpose + destination);
    /// production ships none by default so no third-party site is bundled.
    void set_candidate_sites(
        const std::vector<resource_site_policy::CandidateSite>& candidates);
    /// Jump to the Connection category (UIP-004)
    void show_connection_settings();
    /// Jump to the Appearance category and focus the status position segmented control (UIP-005)
    void show_appearance_settings();
    void focus_status_position_buttons();
    /// UI-UX-004: six groups / 16 entries with search and direct navigation
    QStringList setting_groups() const;
    QStringList setting_entries() const;
    bool navigate_to_setting(const QString& query);
    QString about_version_text() const;
    bool copy_about_version_info();
    void set_clipboard_monitoring_enabled(bool enabled);
    void set_clipboard_detection_delay(int delay_ms);
    void set_cross_device_feature_enabled(bool enabled);
    void set_account_feature_enabled(bool enabled);
    void set_file_manager_entry_enabled(bool enabled);
    void set_startup_page(int page);
    void set_close_to_tray_enabled(bool enabled);
    void set_stats_bar_enabled(bool enabled);
    void set_default_download_dir(const QString& path);
    void set_max_concurrent_downloads(int count);
    void set_default_connections(int count);
    void set_connection_timeout(int seconds);
    void set_retry_count(int count);
    void set_notifications_enabled(bool enabled);
    void set_sound_notifications_enabled(bool enabled);
    void set_task_speed_limit(int kb_per_sec);
    void set_global_speed_limit(int kb_per_sec);
    void set_global_upload_speed_limit(int kb_per_sec);
    void set_seed_ratio(double ratio);
    void set_seed_time_minutes(int minutes);
    void set_trash_retention_days(int days);
    void set_open_file_when_completed(bool enabled);
    void set_action_when_completed(int action);
    /// B18: 已完成任务双击行为（0=打开文件默认 / 1=打开所在文件夹）
    void set_completed_double_click_action(int action);
    int get_completed_double_click_action() const;
    /// 自动解压全局开关回显（todo F-DL-EXTRACT；持久化与读取都在
    /// ExtractionService 静态面，页面只做显示与写入口）
    void set_auto_extract_enabled_display(bool enabled);
    bool is_auto_extract_enabled() const;
    void set_theme_display(bool dark_mode);
    /// 主题模式下拉（0=浅色 / 1=深色 / 2=跟随系统）
    void set_theme_mode_display(int mode);
    /// 主题家族下拉（0=Warm / 1=Cold / 2=Graphite）
    void set_theme_family_display(int family);
    /// 任务列表视图（true=卡片视图，默认；与顶栏/页内切换共用同一份记忆）
    void set_task_view_grid(bool grid_view);
    void set_float_widget_enabled(bool enabled);
    void set_float_show_active_tasks(bool show);
    void set_float_show_total_progress(bool show);
    void set_float_size_preset(int preset);
    void set_float_shape_compact(bool compact);
    void set_float_opacity_percent(int percent);
    void set_float_click_through(bool enable);
    void set_daemon_mode_enabled(bool enabled);
    void set_daemon_rpc_url(const QString& url);
    void set_daemon_rpc_secret(const QString& secret);
    void set_check_updates_on_startup_enabled(bool enabled);
    void set_update_channel(int channel);
    void set_update_interval_days(int days);

    /// DIAG-004 本地诊断策略
    void set_diagnostics_crash_collection_enabled(bool enabled);
    void set_diagnostics_stall_monitoring_enabled(bool enabled);
    void set_diagnostics_auto_send_enabled(bool enabled);
    void set_diagnostics_upload_endpoint(const QString& endpoint);
    void set_diagnostics_retention_days(int days);
    void set_diagnostics_capacity_mb(int mb);
    bool is_diagnostics_crash_collection_enabled() const;
    bool is_diagnostics_stall_monitoring_enabled() const;
    bool is_diagnostics_auto_send_enabled() const;
    QString get_diagnostics_upload_endpoint() const;
    int get_diagnostics_retention_days() const;
    int get_diagnostics_capacity_mb() const;
    /// 重建本地诊断报告列表
    void refresh_diagnostics_reports();

    /// AI 与 MCP（mcp.enabled 补丁写 daemon.json，重启 falcon-daemon 生效；
    /// 状态/配置预览的公共读面，供测试与外部联动）
    bool is_mcp_enabled() const;
    void set_mcp_enabled(bool enabled);
    QString get_mcp_endpoint() const;
    QString get_mcp_status_text() const;
    /// 写 daemon.json 的 mcp.enabled（apply_settings 同路径），失败返回 false
    bool apply_mcp_settings(QString* error);

    /**
     * @brief Get clipboard monitoring enabled state
     * @return true if enabled
     */
    bool is_clipboard_monitoring_enabled() const;
    bool is_cross_device_feature_enabled() const;
    bool is_account_feature_enabled() const;
    bool is_file_manager_entry_enabled() const;
    int startup_page() const;
    bool is_close_to_tray_enabled() const;
    bool is_stats_bar_enabled() const;

    /**
     * @brief Get clipboard detection delay
     * @return Delay in milliseconds
     */
    int get_clipboard_detection_delay() const;

    /**
     * @brief Get default download directory
     * @return Directory path
     */
    QString get_default_download_dir() const;

    /**
     * @brief Get maximum concurrent downloads
     * @return Maximum number
     */
    int get_max_concurrent_downloads() const;

    /**
     * @brief Get default connection count per download
     * @return Connection count
     */
    int get_default_connections() const;

    int get_connection_timeout() const;

    int get_retry_count() const;

    /**
     * @brief Get whether to show notifications
     * @return true if notifications enabled
     */
    bool is_notifications_enabled() const;

    bool is_sound_notifications_enabled() const;

    /**
     * @brief Get task speed limit
     * @return Speed limit in KB/s (0 = unlimited)
     */
    int get_task_speed_limit() const;

    /**
     * @brief Get global speed limit
     * @return Speed limit in KB/s (0 = unlimited)
     */
    int get_global_speed_limit() const;
    int get_global_upload_speed_limit() const;

    /// 做种全局默认：份额比（新 BT 任务的 seed-ratio 缺省值）
    double get_seed_ratio() const;
    /// 做种全局默认：时长上限（分钟；0 = 不限时）
    int get_seed_time_minutes() const;

    /// 回收站自动清理保留天数（0 = 不自动清理）
    int get_trash_retention_days() const;

    /**
     * @brief Get whether to open file when download completes
     * @return true if should open file
     */
    bool is_open_file_when_completed() const;

    /**
     * @brief Get action to perform when download completes
     * @return Action index (0=none, 1=open file, 2=open folder, 3=notify only)
     */
    int get_action_when_completed() const;

    /// daemon RPC 模式开关（切换在下次启动应用时生效）
    bool is_daemon_mode_enabled() const;
    QString get_daemon_rpc_url() const;
    QString get_daemon_rpc_secret() const;

    /// 启动时静默检查更新（仅弹托盘通知，不打扰其余场景）
    bool is_check_updates_on_startup_enabled() const;
    int get_update_channel() const;
    int get_update_interval_days() const;

    /// 悬浮速度窗（开关/显示内容/大小档 0小1中2大/透明度 %/鼠标穿透）
    bool is_float_widget_enabled() const;
    bool is_float_show_active_tasks() const;
    bool is_float_show_total_progress() const;
    int get_float_size_preset() const;
    bool is_float_shape_compact() const;
    int get_float_opacity_percent() const;
    bool is_float_click_through() const;

    /// ui-next 悬浮速度窗组：显示策略三态（0=永久关闭 1=总显示 2=仅下载时显示，默认 1）
    int float_policy() const;
    void set_float_policy(int policy);
    bool is_float_hover_detail_enabled() const;
    void set_float_hover_detail_enabled(bool enabled);
    bool is_float_edge_dock_enabled() const;
    void set_float_edge_dock_enabled(bool enabled);

    /// 通知组补充（ui-next 两层模型）
    bool is_notify_error_enabled() const;
    bool is_notify_foreground_inapp_enabled() const;

    /// 全局代理（网络连接组）：0=不使用 1=系统代理 2=手动配置
    int proxy_mode() const;
    int proxy_type() const;  // 0=HTTP 1=SOCKS5
    QString proxy_host() const;
    int proxy_port() const;
    QString proxy_user() const;
    QString proxy_password() const;

    /// 当前任务列表视图是否为卡片（默认 true）
    bool is_task_view_grid() const;

signals:
    /**
     * @brief Signal emitted when settings are changed
     */
    void settings_changed();
    void diagnostics_withdraw_requested();

    /**
     * @brief Signal emitted when clipboard monitoring setting is toggled
     * @param enabled true if monitoring should be enabled
     */
    void clipboard_monitoring_toggled(bool enabled);

    /**
     * @brief Signal emitted when the cross-device feature is toggled
     * @param enabled true if cross-device / nodes pages should be shown
     */
    void cross_device_feature_toggled(bool enabled);

    /**
     * @brief Signal emitted when the account feature is toggled
     * @param enabled true if account / share pages should be shown
     */
    void account_feature_toggled(bool enabled);
    void file_manager_entry_toggled(bool enabled);
    void stats_bar_toggled(bool enabled);
    /// 悬浮速度窗显示策略变化（0=永久关闭 1=总显示 2=仅下载时显示）
    void float_policy_changed(int policy);
    /// 全局代理设置变化（MainWindow 立即重建应用级 QNetworkProxy）
    void proxy_settings_changed();

    /**
     * @brief Signal emitted when float widget visibility setting is toggled
     * @param enabled true if the float window should be shown
     */
    void float_widget_toggled(bool enabled);
    void float_shape_changed(bool compact);
    /// Storage node management entry on the storage screen
    void storage_nodes_requested();
    void media_settings_requested();

    /**
     * @brief Signal emitted when the theme mode is selected
     * @param mode 0=浅色 / 1=深色 / 2=跟随系统
     */
    void theme_mode_changed(int mode);

    /**
     * @brief Signal emitted when the theme family is selected
     * @param family 0=Warm / 1=Cold / 2=Graphite
     */
    void theme_family_changed(int family);

    /**
     * @brief Signal emitted when the task list view style is changed here
     * @param grid_view true = 卡片视图
     */
    void task_view_grid_changed(bool grid_view);

    /**
     * @brief B18: 已完成任务双击行为变更（即时落盘由 MainWindow 处理）
     * @param action 0=打开文件（默认） / 1=打开所在文件夹
     */
    void completed_double_click_changed(int action);

private slots:
    /**
     * @brief Browse for default download directory
     */
    void browse_download_dir();

    /**
     * @brief Reset all settings to defaults
     */
    void reset_to_defaults();

    /**
     * @brief Apply settings
     */
    void apply_settings();

private:
    void setup_ui();
    QWidget* create_page_hero();
    QWidget* create_clipboard_section_widget();
    QWidget* create_general_section_widget();
    QWidget* create_feature_flags_section_widget();
    QWidget* create_download_section_widget();
    QWidget* create_speed_limit_section_widget();
    QWidget* create_seeding_section_widget();
    QWidget* create_trash_section_widget();
    QWidget* create_storage_paths_section_widget();
    QWidget* create_search_engines_section_widget();
    /// 重读 engines.json 重建引擎行（增删改后的单点刷新；勾选态以磁盘为准）
    void rebuild_search_engine_rows();
    void set_resource_site_feedback(const QString& text,
                                    bool allow_retry = false,
                                    std::function<void()> retry = {});
    void refresh_resource_site_summary(bool loaded,
                                       const std::vector<CatalogEngine>& engines);
    QWidget* create_search_engine_rules_host();
    void rebuild_candidate_site_rows();
    void on_edit_search_engine(const QString& name);
    void on_delete_search_engine(const QString& name);
    void on_add_search_engine();
    QWidget* create_completion_action_section_widget();
    QWidget* create_connection_section_widget();
    /// AI 与 MCP（todo 见 docs/developer/mcp-server.md）：Falcon 作为 MCP
    /// server 暴露给外部 AI 客户端，本区只做接入与配置，不做内嵌 AI 聊天。
    QWidget* create_ai_mcp_section_widget();
    QWidget* create_notification_section_widget();
    QWidget* create_float_widget_section_widget();
    QWidget* create_appearance_section_widget();
    QWidget* create_software_update_section_widget();
    QWidget* create_about_section_widget();
    void sync_update_interval_enabled();
    QWidget* create_diagnostics_section_widget();
    /// ui-next 独立组：播放 / 高级
    QWidget* create_playback_section_widget();
    QWidget* create_advanced_section_widget();
    QLayout* create_action_buttons_layout();

    void export_selected_diagnostics();
    void delete_selected_diagnostics();
    void clear_diagnostics_reports();

    // 资源搜索引擎行容器（engines.json 的只读投影 + 增删改入口）
    QWidget* search_engine_rows_host_ = nullptr;
    QLabel* resource_site_summary_ = nullptr;
    QLabel* resource_site_summary_detail_ = nullptr;
    QLabel* resource_site_feedback_ = nullptr;
    QPushButton* resource_site_retry_ = nullptr;
    QWidget* resource_site_advanced_ = nullptr;
    QWidget* candidate_site_rows_host_ = nullptr;
    std::vector<resource_site_policy::CandidateSite> candidate_sites_;
    std::function<void()> resource_site_retry_action_;
    std::string search_config_path_;

    // Clipboard settings
    QCheckBox* clipboard_monitoring_checkbox_;

    // Feature flags (cross-device and account pages in the sidebar)
    QCheckBox* cross_device_feature_checkbox_ = nullptr;
    QCheckBox* account_feature_checkbox_ = nullptr;
    QCheckBox* file_manager_entry_checkbox_ = nullptr;
    QComboBox* startup_page_combo_ = nullptr;
    QCheckBox* close_to_tray_checkbox_ = nullptr;
    QButtonGroup* status_position_buttons_ = nullptr;
    QSpinBox* clipboard_delay_spin_;

    // Download settings
    QLineEdit* download_dir_edit_;
    QSpinBox* max_downloads_spin_;

    // Connection settings
    QSpinBox* default_connections_spin_;
    QSpinBox* connection_timeout_spin_;
    QSpinBox* retry_count_spin_;

    // Daemon RPC settings
    QCheckBox* daemon_enabled_checkbox_;
    QLineEdit* daemon_url_edit_;
    QLineEdit* daemon_secret_edit_;

    // AI 与 MCP（状态来自 daemon.json 的 mcp.enabled + 现有 daemon 连接参数；
    // 「调用记录」在原型中仅演示数据，生产无审计接口，不做）
    QCheckBox* mcp_enabled_checkbox_ = nullptr;
    QLabel* mcp_status_label_ = nullptr;
    QLineEdit* mcp_endpoint_edit_ = nullptr;
    QLineEdit* mcp_secret_echo_ = nullptr;
    QComboBox* mcp_client_combo_ = nullptr;
    ui::McpConfigPreview* mcp_config_preview_ = nullptr;
    QLabel* mcp_template_label_ = nullptr;
    QPushButton* mcp_goto_network_button_ = nullptr;
    QPushButton* mcp_test_button_ = nullptr;
    QLabel* mcp_test_result_ = nullptr;
    /// 由 daemon RPC URL 推导 MCP 端点（去 /jsonrpc 尾，接 /mcp）
    QString mcp_endpoint() const;
    /// 按当前选中的客户端刷新接入配置预览
    void update_mcp_config_preview();
    /// 刷新状态行与密钥回显（daemon 复选框/输入变更时联动）
    void refresh_ai_mcp_status();
    void on_mcp_test_connection();
    /// 把 MCP 启用态补丁写入 daemon.json（apply_settings 调用；失败返回 false）
    bool apply_ai_mcp_settings(QString* error);

    // Speed limit settings
    QSpinBox* task_speed_limit_spin_;
    QSpinBox* global_speed_limit_spin_;
    QSpinBox* global_upload_speed_limit_spin_;

    // Seeding defaults（BitTorrent 做种策略）
    QDoubleSpinBox* seed_ratio_spin_;
    QSpinBox* seed_time_spin_;

    // Trash retention（回收站自动清理）
    QSpinBox* trash_retention_spin_;

    // Completion action settings
    QComboBox* completion_action_combo_;
    QComboBox* completed_double_click_combo_;
    /// 自动解压全局开关（todo F-DL-EXTRACT；每任务覆盖在下载页右键
    /// 「自动解压」子菜单，键空间在 ExtractionService）
    QCheckBox* auto_extract_checkbox_ = nullptr;

    // Notification settings
    QCheckBox* notifications_checkbox_;
    QCheckBox* sound_notification_checkbox_;

    // Floating speed widget（悬浮速度窗）
    QCheckBox* float_enabled_checkbox_;
    QCheckBox* float_show_active_checkbox_;
    QCheckBox* float_show_progress_checkbox_;
    QComboBox* float_size_combo_;
    QComboBox* float_shape_combo_ = nullptr;
    QSpinBox* float_opacity_spin_;
    QCheckBox* float_click_through_checkbox_;
    // ui-next 悬浮速度窗组：三态策略 / 悬停任务明细 / 贴边自动收起
    // （显示策略与形态用分段选择器，隐藏 combo 作数据模型与既有存取面）
    QComboBox* float_policy_combo_ = nullptr;
    QButtonGroup* float_policy_buttons_ = nullptr;
    QButtonGroup* float_shape_buttons_ = nullptr;
    QCheckBox* float_hover_detail_checkbox_ = nullptr;
    QCheckBox* float_edge_dock_checkbox_ = nullptr;
    // 通知组补充
    QCheckBox* notify_error_checkbox_ = nullptr;
    QCheckBox* notify_foreground_inapp_checkbox_ = nullptr;
    // 全局代理（网络连接组）
    QComboBox* proxy_mode_combo_ = nullptr;
    QComboBox* proxy_type_combo_ = nullptr;
    QLineEdit* proxy_host_edit_ = nullptr;
    QSpinBox* proxy_port_spin_ = nullptr;
    QLineEdit* proxy_user_edit_ = nullptr;
    QLineEdit* proxy_password_edit_ = nullptr;
    // 播放组（ui-next：播放器/边下边播/缓冲阈值）
    QComboBox* playback_player_combo_ = nullptr;
    QLineEdit* playback_custom_path_edit_ = nullptr;
    QCheckBox* playback_stream_checkbox_ = nullptr;
    QSpinBox* playback_buffer_spin_ = nullptr;
    // 高级组
    QComboBox* log_level_combo_ = nullptr;

    // Appearance settings
    QLabel* current_theme_label_;
    QLabel* current_theme_family_label_ = nullptr;
    QComboBox* theme_mode_combo_;
    QComboBox* theme_family_combo_;
    QComboBox* task_view_combo_;
    QButtonGroup* theme_family_buttons_ = nullptr;
    QButtonGroup* theme_mode_buttons_ = nullptr;
    QButtonGroup* task_view_buttons_ = nullptr;

    // Privacy & diagnostics (DIAG-004)
    QCheckBox* diagnostics_crash_checkbox_ = nullptr;
    QCheckBox* diagnostics_stall_checkbox_ = nullptr;
    QCheckBox* diagnostics_auto_send_checkbox_ = nullptr;
    QLineEdit* diagnostics_endpoint_edit_ = nullptr;
    QSpinBox* diagnostics_retention_spin_ = nullptr;
    QSpinBox* diagnostics_capacity_spin_ = nullptr;
    QTableWidget* diagnostics_table_ = nullptr;

    // Software update & About Falcon (UI-UX-004: split into two entries)
    QPushButton* check_updates_button_;
    QLabel* update_result_label_;
    QCheckBox* check_updates_on_startup_checkbox_;
    QComboBox* update_channel_combo_;
    QComboBox* update_interval_combo_;
    UpdateChecker* update_checker_;
    QLabel* about_version_text_ = nullptr;
    QLabel* about_copy_feedback_ = nullptr;

    // Action buttons
    QPushButton* apply_button_;
    QPushButton* engines_category_ = nullptr;
    QPushButton* connection_category_ = nullptr;
    QPushButton* appearance_category_ = nullptr;
    QPushButton* reset_button_;
};

} // namespace falcon::desktop
