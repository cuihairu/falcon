/**
 * @file settings_page.cpp
 * @brief Settings page implementation
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "settings_page.hpp"
#include "widgets/ui_components.hpp"
#include <QScrollBar>

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QFrame>
#include <QLabel>
#include <QFileDialog>
#include <QMessageBox>
#include <QDir>
#include <QSettings>

namespace falcon::desktop {

//==============================================================================
// Constructor / Destructor
//==============================================================================

SettingsPage::SettingsPage(QWidget* parent)
    : QWidget(parent)
    , clipboard_monitoring_checkbox_(nullptr)
    , clipboard_delay_spin_(nullptr)
    , download_dir_edit_(nullptr)
    , max_downloads_spin_(nullptr)
    , default_connections_spin_(nullptr)
    , connection_timeout_spin_(nullptr)
    , retry_count_spin_(nullptr)
    , daemon_enabled_checkbox_(nullptr)
    , daemon_url_edit_(nullptr)
    , daemon_secret_edit_(nullptr)
    , task_speed_limit_spin_(nullptr)
    , global_speed_limit_spin_(nullptr)
    , global_upload_speed_limit_spin_(nullptr)
    , completion_action_combo_(nullptr)
    , completed_double_click_combo_(nullptr)
    , notifications_checkbox_(nullptr)
    , sound_notification_checkbox_(nullptr)
    , float_enabled_checkbox_(nullptr)
    , float_show_active_checkbox_(nullptr)
    , float_show_progress_checkbox_(nullptr)
    , float_size_combo_(nullptr)
    , float_opacity_spin_(nullptr)
    , float_click_through_checkbox_(nullptr)
    , current_theme_label_(nullptr)
    , current_theme_family_label_(nullptr)
    , theme_mode_combo_(nullptr)
    , theme_family_combo_(nullptr)
    , task_view_combo_(nullptr)
    , check_updates_button_(nullptr)
    , update_result_label_(nullptr)
    , check_updates_on_startup_checkbox_(nullptr)
    , update_channel_combo_(nullptr)
    , update_interval_combo_(nullptr)
    , update_checker_(nullptr)
    , apply_button_(nullptr)
    , reset_button_(nullptr)
{
    setup_ui();
    refresh_diagnostics_reports();
}

//==============================================================================
// Private Slots
//==============================================================================

void SettingsPage::browse_download_dir()
{
    QString dir = QFileDialog::getExistingDirectory(
        this,
        tr("选择默认下载目录"),
        download_dir_edit_->text(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks
    );

    if (!dir.isEmpty()) {
        download_dir_edit_->setText(dir);
    }
}

void SettingsPage::reset_to_defaults()
{
    // Clipboard settings（默认开启，与 load_settings 出厂默认一致——
    // 主流下载器语义）
    clipboard_monitoring_checkbox_->setChecked(true);
    clipboard_delay_spin_->setValue(1000);
    // Feature flags default on: a first run shows the full sidebar, and the
    // user opts out of a group instead of opting back in to it.
    set_cross_device_feature_enabled(true);
    set_account_feature_enabled(true);
    set_file_manager_entry_enabled(false);
    if (file_manager_entry_checkbox_) emit file_manager_entry_toggled(false);
    set_stats_bar_enabled(true);


    // Download settings
    download_dir_edit_->setText(QDir::homePath() + "/Downloads");
    max_downloads_spin_->setValue(3);

    // Speed limit settings (0 = unlimited)
    task_speed_limit_spin_->setValue(0);
    global_speed_limit_spin_->setValue(0);

    // Seeding defaults（aria2 同语义：ratio 1.0 / 不限时）
    seed_ratio_spin_->setValue(1.0);
    seed_time_spin_->setValue(0);

    // Trash defaults（保留 7 天自动清理）
    trash_retention_spin_->setValue(7);

    // Completion action default (3 = notify only)
    completion_action_combo_->setCurrentIndex(
        qMax(0, completion_action_combo_->findData(3)));

    // B18: 已完成双击行为（默认打开文件）
    completed_double_click_combo_->setCurrentIndex(0);

    // Connection settings
    default_connections_spin_->setValue(4);
    connection_timeout_spin_->setValue(30);
    retry_count_spin_->setValue(3);

    // Daemon RPC settings（默认进程内引擎）
    daemon_enabled_checkbox_->setChecked(false);
    // AI 与 MCP：默认不启用（与 daemon 缺省一致；落盘在下次「应用」时）
    if (mcp_enabled_checkbox_) mcp_enabled_checkbox_->setChecked(false);
    daemon_url_edit_->setText("http://127.0.0.1:6800/jsonrpc");
    daemon_secret_edit_->setText("");

    // Notification settings
    notifications_checkbox_->setChecked(true);
    sound_notification_checkbox_->setChecked(false);

    // Floating speed widget defaults（悬浮速度窗：开/全显示/中/90%/不穿透）
    float_enabled_checkbox_->setChecked(true);
    float_show_active_checkbox_->setChecked(true);
    float_show_progress_checkbox_->setChecked(true);
    float_size_combo_->setCurrentIndex(0); // B21①: 默认紧凑档 = 小
    float_opacity_spin_->setValue(90);
    float_click_through_checkbox_->setChecked(false);

    // About & update settings
    check_updates_on_startup_checkbox_->setChecked(true);
    set_update_channel(0);
    set_update_interval_days(1);

    // Privacy & diagnostics: local collection on, external sending off.
    set_diagnostics_crash_collection_enabled(true);
    set_diagnostics_stall_monitoring_enabled(true);
    set_diagnostics_auto_send_enabled(false);
    set_diagnostics_retention_days(30);
    set_diagnostics_capacity_mb(100);

    // 任务列表视图（默认卡片）——set_task_view_grid 程序化回写不发信号，
    // 恢复默认需显式回发让下载页即时回到卡片视图
    if (task_view_combo_ && task_view_combo_->currentIndex() != 0) {
        set_task_view_grid(true);
        emit task_view_grid_changed(true);
    }

    // UIP-017: close reset gaps - silent setters do not drive external/segmented state, explicitly restore defaults and emit signals
    set_startup_page(0);
    set_close_to_tray_enabled(true);
    if (float_policy_combo_) {
        // do not block currentIndexChanged: self-persist float_policy=1, segmented highlight and float_widget_toggled
        float_policy_combo_->setCurrentIndex(1);  // default always-show
    }

    {
        QSettings settings;
        settings.setValue(QStringLiteral("general/startup_page"), 0);
        settings.setValue(QStringLiteral("general/close_to_tray"), true);
        settings.setValue(QStringLiteral("desktop/file_manager_entry_enabled"), false);
        settings.setValue(QStringLiteral("float_policy"), 1);
        // playback defaults: system default player (index 0), empty custom path, stream while downloading on, buffer threshold 5s
        settings.setValue(QStringLiteral("playback/player"), 0);
        settings.setValue(QStringLiteral("playback/custom_path"), QString());
        settings.setValue(QStringLiteral("playback/stream_enabled"), true);
        settings.setValue(QStringLiteral("playback/buffer_seconds"), 5);
    }
    if (playback_player_combo_) playback_player_combo_->setCurrentIndex(0);
    if (playback_custom_path_edit_) playback_custom_path_edit_->clear();
    if (playback_stream_checkbox_) playback_stream_checkbox_->setChecked(true);
    if (playback_buffer_spin_) playback_buffer_spin_->setValue(5);

    emit cross_device_feature_toggled(true);
    emit account_feature_toggled(true);
    emit stats_bar_toggled(true);

    // end by calling apply_settings to persist (settings_changed -> MainWindow save_settings/apply etc.)
    apply_settings();
}

void SettingsPage::apply_settings()
{
    // AI 与 MCP：启用态落 daemon.json（启动期配置，重启 daemon 后生效）。
    // 写失败不阻断其余设置保存，但如实告知。
    QString mcp_error;
    if (!apply_ai_mcp_settings(&mcp_error)) {
        QMessageBox::warning(this, tr("AI 与 MCP"),
                             tr("MCP 配置保存失败：%1").arg(mcp_error));
    }
    emit settings_changed();
    emit clipboard_monitoring_toggled(clipboard_monitoring_checkbox_->isChecked());
}

//==============================================================================
// Private Methods
//==============================================================================

void SettingsPage::show_search_engines()
{
    if (engines_category_) engines_category_->click();
}

void SettingsPage::show_connection_settings()
{
    if (connection_category_) connection_category_->click();
}

void SettingsPage::show_appearance_settings()
{
    if (appearance_category_) appearance_category_->click();
}

void SettingsPage::focus_status_position_buttons()
{
    if (!status_position_buttons_) return;
    if (auto* checked = status_position_buttons_->checkedButton()) {
        checked->setFocus(Qt::OtherFocusReason);
    }
}

void SettingsPage::setup_ui()
{
    auto* main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(24, 22, 24, 24);
    main_layout->setSpacing(20);

    main_layout->addWidget(create_page_hero());

    auto* columns = new QHBoxLayout;
    columns->setSpacing(24);
    main_layout->addLayout(columns, 1);
    auto* rail = new QWidget(this);
    rail->setFixedWidth(148);
    columns->addWidget(rail);
    auto* nav = new QVBoxLayout(rail);
    nav->setContentsMargins(0, 0, 0, 0);
    nav->setSpacing(4);
    auto* search = ui::search_field(tr("搜索设置"), rail);
    nav->addWidget(search);
    nav->addSpacing(8);
    auto* group = new QButtonGroup(rail);
    auto* scroll_area = new QScrollArea(this);
    scroll_area->setObjectName("gridScrollArea");
    scroll_area->setWidgetResizable(true);
    scroll_area->setFrameShape(QFrame::NoFrame);
    auto* scroll_content = new QWidget(scroll_area);
    auto* scroll_layout = new QVBoxLayout(scroll_content);
    scroll_layout->setSpacing(14);
    scroll_layout->setContentsMargins(0, 0, 0, 0);
    // ui-next 14 组顺序：外观 / 常规 / 悬浮速度窗 / 下载 / 播放 / 上传与做种 /
    // 网络连接 / 浏览器与剪贴板 / 资源站 / 存储 / 通知 / AI 与 MCP / 高级 / 关于与更新
    const QList<QPair<QString, QList<QWidget*>>> sections = {
        {tr("外观"), {create_appearance_section_widget()}},
        {tr("常规"), {create_general_section_widget()}},
        {tr("功能开关"), {create_feature_flags_section_widget()}},
        {tr("悬浮速度窗"), {create_float_widget_section_widget()}},
        {tr("下载"), {create_download_section_widget(), create_completion_action_section_widget()}},
        {tr("播放"), {create_playback_section_widget()}},
        {tr("上传与做种"), {create_speed_limit_section_widget(), create_seeding_section_widget()}},
        {tr("网络连接"), {create_connection_section_widget()}},
        {tr("浏览器与剪贴板"), {create_clipboard_section_widget()}},
        {tr("资源站"), {create_search_engines_section_widget()}},
        {tr("存储"), {create_storage_paths_section_widget(), create_trash_section_widget()}},
        {tr("通知"), {create_notification_section_widget()}},
        {tr("AI 与 MCP"), {create_ai_mcp_section_widget()}},
        {tr("高级"), {create_advanced_section_widget(), create_diagnostics_section_widget()}},
        {tr("关于与更新"), {create_about_section_widget()}}
    };
    for (int i = 0; i < sections.size(); ++i) {
        auto* button = ui::button(sections[i].first, rail, "settingsCategory");
        button->setCheckable(true);
        group->addButton(button, i);
        if (sections[i].first == tr("资源站")) engines_category_ = button;
        if (sections[i].first == tr("网络连接")) connection_category_ = button;
        if (sections[i].first == tr("外观")) appearance_category_ = button;
        nav->addWidget(button);
        for (auto* card : sections[i].second) scroll_layout->addWidget(card);
    }
    nav->addStretch();
    scroll_layout->addStretch();
    auto* empty = ui::label(tr("未找到匹配的设置"), scroll_content, "workspaceMeta");
    scroll_layout->insertWidget(0, empty);
    const auto filter = [=] {
        const auto term = search->text().trimmed();
        bool any = false;
        for (int i = 0; i < sections.size(); ++i) {
            bool match = false;
            for (auto* card : sections[i].second) {
                bool show = group->checkedId() == i;
                if (!term.isEmpty()) {
                    show = sections[i].first.contains(term, Qt::CaseInsensitive);
                    for (auto* label : card->findChildren<QLabel*>())
                        show |= label->text().contains(term, Qt::CaseInsensitive);
                    for (auto* option : card->findChildren<QAbstractButton*>())
                        show |= option->text().contains(term, Qt::CaseInsensitive);
                }
                card->setVisible(show);
                match |= show;
            }
            group->button(i)->setVisible(term.isEmpty() || match);
            any |= match;
        }
        empty->setVisible(!any);
        scroll_area->verticalScrollBar()->setValue(0);
    };
    connect(group, &QButtonGroup::idClicked, this, [=] { search->clear(); filter(); });
    connect(search, &QLineEdit::textChanged, this, filter);
    group->button(0)->setChecked(true);
    filter();
    scroll_area->setWidget(scroll_content);
    columns->addWidget(scroll_area, 1);
}

QWidget* SettingsPage::create_page_hero()
{
    auto* hero = new QWidget(this);
    hero->setObjectName("settingsPageHeader");

    auto* layout = new QHBoxLayout(hero);
    layout->setContentsMargins(0, 0, 0, 0);

    auto* title = new QLabel(tr("偏好设置"), hero);
    title->setObjectName("pageTitle");
    layout->addWidget(title);
    layout->addStretch(1);
    layout->addLayout(create_action_buttons_layout());
    return hero;
}

QLayout* SettingsPage::create_action_buttons_layout()
{
    auto* layout = new QHBoxLayout();
    layout->setSpacing(12);
    layout->setContentsMargins(0, 0, 0, 0);

    layout->addStretch();

    reset_button_ = new QPushButton(tr("重置"), this);
    reset_button_->setCursor(Qt::PointingHandCursor);
    reset_button_->setMinimumWidth(64);
    reset_button_->setObjectName("quietAction");
    connect(reset_button_, &QPushButton::clicked, this, &SettingsPage::reset_to_defaults);
    layout->addWidget(reset_button_);

    apply_button_ = new QPushButton(tr("应用"), this);
    apply_button_->setCursor(Qt::PointingHandCursor);
    apply_button_->setMinimumWidth(64);
    apply_button_->setObjectName("primaryButton");
    connect(apply_button_, &QPushButton::clicked, this, &SettingsPage::apply_settings);
    layout->addWidget(apply_button_);

    return layout;
}

}
