/**
 * @file settings_page.cpp
 * @brief Settings page implementation
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "settings_page.hpp"
#include "widgets/ui_components.hpp"
#include <services/settings_navigation_policy.hpp>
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
#include <QSignalBlocker>
#include <QSet>
#include <QVector>

namespace falcon::desktop {
namespace {

/// 设置行的控件由 add_settings_row 以 SettingsPage 为 QWidget 父对象创建，
/// 但归属卡片布局；按布局树收集才能覆盖行标题与说明的内容搜索。
template <typename T>
void collect_layout_widgets(QLayout* layout, QList<T*>* out)
{
    if (!layout) return;
    for (int i = 0; i < layout->count(); ++i) {
        auto* item = layout->itemAt(i);
        if (!item) continue;
        if (auto* widget = qobject_cast<T*>(item->widget())) out->append(widget);
        if (auto* child = item->layout()) collect_layout_widgets<T>(child, out);
    }
}

} // namespace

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

QStringList SettingsPage::setting_groups() const
{
    QStringList out;
    for (const auto& group : settings_navigation_policy::groups())
        out << QString::fromStdString(group);
    return out;
}

QStringList SettingsPage::setting_entries() const
{
    QStringList out;
    for (const auto& entry : settings_navigation_policy::entries())
        out << QString::fromStdString(entry.title);
    return out;
}

bool SettingsPage::navigate_to_setting(const QString& query)
{
    settings_navigation_policy::Entry entry;
    if (settings_navigation_policy::resolve(query.trimmed().toStdString(), &entry)) {
        const auto title = QString::fromStdString(entry.title);
        for (auto* button : findChildren<QPushButton*>("settingsCategory")) {
            if (button->text() == title) {
                button->click();
                return true;
            }
        }
    }
    auto* search = findChild<QLineEdit*>("downloadFilter");
    if (!search) return false;
    search->setText(query.trimmed());
    return !settings_navigation_policy::filter(query.trimmed().toStdString()).empty() ||
           !search->text().isEmpty();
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
    rail->setFixedWidth(168);
    columns->addWidget(rail);
    auto* rail_layout = new QVBoxLayout(rail);
    rail_layout->setContentsMargins(0, 0, 0, 0);
    rail_layout->setSpacing(8);
    auto* search = ui::search_field(tr("搜索设置"), rail);
    rail_layout->addWidget(search);

    // F-04: the 16 category entries exceed the height of a narrow window.
    // Give the left rail its own scroll area so every entry stays reachable
    // without overlapping or clipping "About Falcon".
    auto* nav_scroll = new QScrollArea(rail);
    nav_scroll->setObjectName("settingsNavScroll");
    nav_scroll->setWidgetResizable(true);
    nav_scroll->setFrameShape(QFrame::NoFrame);
    nav_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    nav_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    auto* nav_content = new QWidget(nav_scroll);
    auto* nav = new QVBoxLayout(nav_content);
    nav->setContentsMargins(0, 0, 0, 0);
    nav->setSpacing(4);
    rail_layout->addWidget(nav_scroll, 1);
    auto* group = new QButtonGroup(rail);
    auto* scroll_area = new QScrollArea(this);
    scroll_area->setObjectName("gridScrollArea");
    scroll_area->setWidgetResizable(true);
    scroll_area->setFrameShape(QFrame::NoFrame);
    auto* scroll_content = new QWidget(scroll_area);
    auto* scroll_layout = new QVBoxLayout(scroll_content);
    scroll_layout->setSpacing(14);
    scroll_layout->setContentsMargins(0, 0, 0, 0);

    // UI-UX-004: 六组、16 个入口由 settings_navigation_policy 统一索引；
    // 「关于与更新」拆成「软件更新」和「关于 Falcon」两个独立入口。
    const auto& entries = settings_navigation_policy::entries();
    QVector<QList<QWidget*>> cards_by_entry(static_cast<int>(entries.size()));
    QList<QLabel*> group_labels;
    std::string last_group;
    for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
        const auto& entry = entries[i];
        const auto title = QString::fromStdString(entry.title);
        if (entry.group != last_group) {
            last_group = entry.group;
            auto* header = ui::label(QString::fromStdString(entry.group), nav_content, "groupTitle");
            header->setObjectName("settingsGroupLabel");
            header->setProperty("settingGroup", QString::fromStdString(entry.group));
            nav->addWidget(header);
            group_labels << header;
        }
        auto* button = ui::button(title, nav_content, "settingsCategory");
        button->setCheckable(true);
        button->setToolTip(QString::fromStdString(
            settings_navigation_policy::display_label(entry)));
        group->addButton(button, i);
        if (title == tr("资源站")) engines_category_ = button;
        if (title == tr("网络连接")) connection_category_ = button;
        if (title == tr("外观")) appearance_category_ = button;
        nav->addWidget(button);

        QList<QWidget*>& cards = cards_by_entry[i];
        if (title == tr("外观")) cards << create_appearance_section_widget();
        else if (title == tr("常规")) cards << create_general_section_widget();
        else if (title == tr("悬浮速度窗")) cards << create_float_widget_section_widget();
        else if (title == tr("下载")) cards << create_download_section_widget()
                                           << create_completion_action_section_widget();
        else if (title == tr("上传与做种")) cards << create_speed_limit_section_widget()
                                                 << create_seeding_section_widget();
        else if (title == tr("网络连接")) cards << create_connection_section_widget();
        else if (title == tr("存储")) cards << create_storage_paths_section_widget()
                                           << create_trash_section_widget();
        else if (title == tr("播放")) cards << create_playback_section_widget();
        else if (title == tr("资源站")) cards << create_search_engines_section_widget();
        else if (title == tr("浏览器与剪贴板")) cards << create_clipboard_section_widget();
        else if (title == tr("通知")) cards << create_notification_section_widget();
        else if (title == tr("AI 与 MCP")) cards << create_ai_mcp_section_widget();
        else if (title == tr("功能开关")) cards << create_feature_flags_section_widget();
        else if (title == tr("高级")) cards << create_advanced_section_widget()
                                           << create_diagnostics_section_widget();
        else if (title == tr("软件更新")) cards << create_software_update_section_widget();
        else if (title == tr("关于 Falcon")) cards << create_about_section_widget();
        for (auto* card : cards) {
            card->setProperty("settingEntry", title);
            scroll_layout->addWidget(card);
        }
    }
    nav->addStretch();
    scroll_layout->addStretch();
    auto* empty = ui::label(tr("未找到匹配的设置"), scroll_content, "workspaceMeta");
    scroll_layout->insertWidget(0, empty);
    const auto filter = [=] {
        const auto term = search->text().trimmed();
        QSet<QString> matched_titles;
        if (!term.isEmpty()) {
            for (const auto& entry : settings_navigation_policy::filter(term.toStdString()))
                matched_titles.insert(QString::fromStdString(entry.title));
        }
        bool any = false;
        for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
            const auto title = QString::fromStdString(entries[i].title);
            bool match = false;
            if (term.isEmpty()) {
                match = group->checkedId() == i;
            } else {
                match = matched_titles.contains(title);
                if (!match) {
                    QList<QLabel*> labels;
                    QList<QAbstractButton*> options;
                    for (auto* card : cards_by_entry[i]) {
                        collect_layout_widgets<QLabel>(card->layout(), &labels);
                        collect_layout_widgets<QAbstractButton>(card->layout(), &options);
                    }
                    for (auto* label : labels)
                        match |= label->text().contains(term, Qt::CaseInsensitive);
                    for (auto* option : options)
                        match |= option->text().contains(term, Qt::CaseInsensitive);
                }
            }
            for (auto* card : cards_by_entry[i]) {
                card->setVisible(match);
                any |= match;
            }
            group->button(i)->setVisible(term.isEmpty() || match);
        }
        for (auto* header : group_labels) {
            bool visible = term.isEmpty();
            if (!visible) {
                const auto group_name = header->property("settingGroup").toString().toStdString();
                for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
                    if (group->button(i)->isVisible() && entries[i].group == group_name) {
                        visible = true;
                        break;
                    }
                }
            }
            header->setVisible(visible);
        }
        empty->setVisible(!any);
        scroll_area->verticalScrollBar()->setValue(0);
        const int checked = group->checkedId();
        if (checked >= 0 && group->button(checked)->isVisible()) {
            nav_scroll->ensureWidgetVisible(group->button(checked));
        } else if (any) {
            for (int i = 0; i < static_cast<int>(entries.size()); ++i) {
                if (group->button(i)->isVisible()) {
                    nav_scroll->ensureWidgetVisible(group->button(i));
                    break;
                }
            }
        }
    };
    connect(group, &QButtonGroup::idClicked, this, [=](int id) {
        search->clear();
        filter();
        if (id >= 0) nav_scroll->ensureWidgetVisible(group->button(id));
        if (id >= 0 && id < cards_by_entry.size() && !cards_by_entry[id].isEmpty())
            scroll_area->ensureWidgetVisible(cards_by_entry[id].first());
    });
    connect(search, &QLineEdit::textChanged, this, filter);
    nav_scroll->setWidget(nav_content);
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
