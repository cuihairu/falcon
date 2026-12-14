/**
 * @file settings_page.cpp
 * @brief Settings page implementation
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "settings_page.hpp"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QFrame>
#include <QLabel>
#include <QFileDialog>
#include <QDir>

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

    // Completion action settings (0 = do nothing)
    completion_action_combo_->setCurrentIndex(0);

    // B18: 已完成双击行为（默认打开文件）
    completed_double_click_combo_->setCurrentIndex(0);

    // Connection settings
    default_connections_spin_->setValue(4);
    connection_timeout_spin_->setValue(30);
    retry_count_spin_->setValue(3);

    // Daemon RPC settings（默认进程内引擎）
    daemon_enabled_checkbox_->setChecked(false);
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

    // 任务列表视图（默认卡片）——set_task_view_grid 程序化回写不发信号，
    // 恢复默认需显式回发让下载页即时回到卡片视图
    if (task_view_combo_ && task_view_combo_->currentIndex() != 0) {
        set_task_view_grid(true);
        emit task_view_grid_changed(true);
    }
}

void SettingsPage::apply_settings()
{
    emit settings_changed();
    emit clipboard_monitoring_toggled(clipboard_monitoring_checkbox_->isChecked());
}

//==============================================================================
// Private Methods
//==============================================================================

void SettingsPage::setup_ui()
{
    auto* main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(18, 18, 18, 18);
    main_layout->setSpacing(14);

    main_layout->addWidget(create_page_hero());

    auto* scroll_area = new QScrollArea(this);
    scroll_area->setWidgetResizable(true);
    scroll_area->setFrameShape(QFrame::NoFrame);

    auto* scroll_content = new QWidget(scroll_area);
    auto* scroll_layout = new QVBoxLayout(scroll_content);
    scroll_layout->setSpacing(16);
    scroll_layout->setContentsMargins(0, 0, 0, 0);

    // Create setting sections
    scroll_layout->addWidget(create_appearance_section_widget());
    // Feature flags gate the sidebar groups, so they sit next to
    // appearance: both shape what the app looks like rather than how it
    // downloads.
    scroll_layout->addWidget(create_feature_flags_section_widget());
    scroll_layout->addWidget(create_clipboard_section_widget());
    scroll_layout->addWidget(create_download_section_widget());
    scroll_layout->addWidget(create_speed_limit_section_widget());
    scroll_layout->addWidget(create_seeding_section_widget());
    scroll_layout->addWidget(create_trash_section_widget());
    scroll_layout->addWidget(create_search_engines_section_widget());
    scroll_layout->addWidget(create_completion_action_section_widget());
    scroll_layout->addWidget(create_connection_section_widget());
    scroll_layout->addWidget(create_notification_section_widget());
    scroll_layout->addWidget(create_float_widget_section_widget());
    scroll_layout->addWidget(create_about_section_widget());

    scroll_layout->addStretch();

    // Action buttons
    scroll_layout->addLayout(create_action_buttons_layout());

    scroll_area->setWidget(scroll_content);
    main_layout->addWidget(scroll_area, 1);
}

QWidget* SettingsPage::create_page_hero()
{
    auto* hero = new QWidget(this);
    hero->setObjectName("downloadHero");

    auto* layout = new QVBoxLayout(hero);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(4);

    auto* title = new QLabel(tr("下载器设置"), hero);
    title->setObjectName("heroTitle");
    layout->addWidget(title);

    auto* desc = new QLabel(tr("统一管理主题、连接、限速、通知与下载目录。"), hero);
    desc->setObjectName("heroDescription");
    desc->setWordWrap(true);
    layout->addWidget(desc);

    return hero;
}

QLayout* SettingsPage::create_action_buttons_layout()
{
    auto* layout = new QHBoxLayout();
    layout->setSpacing(12);
    layout->setContentsMargins(0, 20, 0, 0);

    layout->addStretch();

    reset_button_ = new QPushButton(tr("重置"), this);
    reset_button_->setCursor(Qt::PointingHandCursor);
    reset_button_->setMinimumWidth(100);
    reset_button_->setObjectName("toolButton");
    connect(reset_button_, &QPushButton::clicked, this, &SettingsPage::reset_to_defaults);
    layout->addWidget(reset_button_);

    apply_button_ = new QPushButton(tr("应用"), this);
    apply_button_->setCursor(Qt::PointingHandCursor);
    apply_button_->setMinimumWidth(100);
    apply_button_->setObjectName("primaryButton");
    connect(apply_button_, &QPushButton::clicked, this, &SettingsPage::apply_settings);
    layout->addWidget(apply_button_);

    return layout;
}

}
