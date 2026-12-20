/**
 * @file settings_page_fields.cpp
 * @brief Settings page widget accessors
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "settings_page.hpp"
#include <QAbstractButton>

namespace falcon::desktop {

//==============================================================================
// Getters
//==============================================================================

void SettingsPage::set_clipboard_monitoring_enabled(bool enabled)
{
    clipboard_monitoring_checkbox_->setChecked(enabled);
}

void SettingsPage::set_clipboard_detection_delay(int delay_ms)
{
    clipboard_delay_spin_->setValue(delay_ms);
}

void SettingsPage::set_cross_device_feature_enabled(bool enabled)
{
    if (cross_device_feature_checkbox_) {
        // Programmatic restore (ctor default / load_settings / reset) must
        // stay silent: QCheckBox::setChecked emits toggled on value change,
        // which would re-enter the MainWindow feature handler and rewrite
        // the persisted value during startup. Same convention as SideBar's
        // programmatic highlight (QSignalBlocker + explicit setChecked).
        const QSignalBlocker block(*cross_device_feature_checkbox_);
        cross_device_feature_checkbox_->setChecked(enabled);
    }
}

void SettingsPage::set_account_feature_enabled(bool enabled)
{
    if (account_feature_checkbox_) {
        const QSignalBlocker block(*account_feature_checkbox_);
        account_feature_checkbox_->setChecked(enabled);
    }
}

void SettingsPage::set_file_manager_entry_enabled(bool enabled)
{
    if (file_manager_entry_checkbox_) {
        const QSignalBlocker block(*file_manager_entry_checkbox_);
        file_manager_entry_checkbox_->setChecked(enabled);
    }
}

void SettingsPage::set_stats_bar_enabled(bool enabled)
{
    if (status_position_buttons_)
        status_position_buttons_->button(enabled ? 0 : 1)->setChecked(true);
}

void SettingsPage::set_default_download_dir(const QString& path)
{
    download_dir_edit_->setText(path);
}

void SettingsPage::set_max_concurrent_downloads(int count)
{
    max_downloads_spin_->setValue(count);
}

void SettingsPage::set_default_connections(int count)
{
    default_connections_spin_->setValue(count);
}

void SettingsPage::set_notifications_enabled(bool enabled)
{
    notifications_checkbox_->setChecked(enabled);
}

void SettingsPage::set_sound_notifications_enabled(bool enabled)
{
    sound_notification_checkbox_->setChecked(enabled);
}

void SettingsPage::set_float_widget_enabled(bool enabled)
{
    float_enabled_checkbox_->setChecked(enabled);
}

void SettingsPage::set_float_show_active_tasks(bool show)
{
    float_show_active_checkbox_->setChecked(show);
}

void SettingsPage::set_float_show_total_progress(bool show)
{
    float_show_progress_checkbox_->setChecked(show);
}

void SettingsPage::set_float_size_preset(int preset)
{
    float_size_combo_->setCurrentIndex(qBound(0, preset, 2));
}

void SettingsPage::set_float_shape_compact(bool compact)
{
    if (!float_shape_combo_) return;
    const QSignalBlocker block(*float_shape_combo_);
    float_shape_combo_->setCurrentIndex(compact ? 0 : 1);
}

void SettingsPage::set_float_opacity_percent(int percent)
{
    float_opacity_spin_->setValue(qBound(30, percent, 100));
}

void SettingsPage::set_float_click_through(bool enable)
{
    float_click_through_checkbox_->setChecked(enable);
}

void SettingsPage::set_task_speed_limit(int kb_per_sec)
{
    task_speed_limit_spin_->setValue(kb_per_sec);
}

void SettingsPage::set_global_speed_limit(int kb_per_sec)
{
    global_speed_limit_spin_->setValue(kb_per_sec);
}

void SettingsPage::set_global_upload_speed_limit(int kb_per_sec)
{
    global_upload_speed_limit_spin_->setValue(kb_per_sec);
}

void SettingsPage::set_seed_ratio(double ratio)
{
    seed_ratio_spin_->setValue(ratio < 0.0 ? 1.0 : ratio);
}

void SettingsPage::set_seed_time_minutes(int minutes)
{
    seed_time_spin_->setValue(minutes < 0 ? 0 : minutes);
}

void SettingsPage::set_trash_retention_days(int days)
{
    trash_retention_spin_->setValue(days < 0 ? 7 : days);
}

void SettingsPage::set_open_file_when_completed(bool enabled)
{
    set_action_when_completed(enabled ? 1 : 0);
}

void SettingsPage::set_action_when_completed(int action)
{
    if (completion_action_combo_) {
        completion_action_combo_->setCurrentIndex(action);
    }
}

void SettingsPage::set_completed_double_click_action(int action)
{
    if (completed_double_click_combo_) {
        completed_double_click_combo_->setCurrentIndex(
            qBound(0, action, completed_double_click_combo_->count() - 1));
    }
}

void SettingsPage::set_theme_display(bool dark_mode)
{
    if (current_theme_label_) {
        current_theme_label_->setText(dark_mode ? tr("深色") : tr("浅色"));
    }
}

void SettingsPage::set_theme_mode_display(int mode)
{
    if (theme_mode_buttons_ && theme_mode_buttons_->button(mode))
        theme_mode_buttons_->button(mode)->setChecked(true);
    if (theme_mode_combo_ && mode >= 0 &&
        mode < theme_mode_combo_->count() &&
        theme_mode_combo_->currentIndex() != mode) {
        // 程序化回写不反向触发 theme_mode_changed（避免设置页→主窗→设置页回环）
        QSignalBlocker blocker(theme_mode_combo_);
        theme_mode_combo_->setCurrentIndex(mode);
    }
}

void SettingsPage::set_theme_family_display(int family)
{
    if (theme_family_buttons_ && theme_family_buttons_->button(family))
        theme_family_buttons_->button(family)->setChecked(true);
    if (current_theme_family_label_ && theme_family_combo_ &&
        family >= 0 && family < theme_family_combo_->count()) {
        current_theme_family_label_->setText(theme_family_combo_->itemText(family));
    }
    if (theme_family_combo_ && family >= 0 &&
        family < theme_family_combo_->count() &&
        theme_family_combo_->currentIndex() != family) {
        QSignalBlocker blocker(theme_family_combo_);
        theme_family_combo_->setCurrentIndex(family);
    }
}

void SettingsPage::set_daemon_mode_enabled(bool enabled)
{
    if (daemon_enabled_checkbox_) {
        daemon_enabled_checkbox_->setChecked(enabled);
    }
}

void SettingsPage::set_daemon_rpc_url(const QString& url)
{
    if (daemon_url_edit_) {
        daemon_url_edit_->setText(url);
    }
}

void SettingsPage::set_daemon_rpc_secret(const QString& secret)
{
    if (daemon_secret_edit_) {
        daemon_secret_edit_->setText(secret);
    }
}

void SettingsPage::set_check_updates_on_startup_enabled(bool enabled)
{
    if (check_updates_on_startup_checkbox_) {
        check_updates_on_startup_checkbox_->setChecked(enabled);
    }
}

void SettingsPage::set_update_channel(int channel)
{
    if (update_channel_combo_) {
        const int index = update_channel_combo_->findData(channel);
        update_channel_combo_->setCurrentIndex(index >= 0 ? index : 0);
    }
}

void SettingsPage::set_update_interval_days(int days)
{
    if (update_interval_combo_) {
        const int index = update_interval_combo_->findData(days);
        update_interval_combo_->setCurrentIndex(index >= 0 ? index : 0);
    }
}

bool SettingsPage::is_clipboard_monitoring_enabled() const
{
    return clipboard_monitoring_checkbox_->isChecked();
}

bool SettingsPage::is_cross_device_feature_enabled() const
{
    return cross_device_feature_checkbox_ &&
           cross_device_feature_checkbox_->isChecked();
}

bool SettingsPage::is_file_manager_entry_enabled() const
{
    return file_manager_entry_checkbox_ && file_manager_entry_checkbox_->isChecked();
}

bool SettingsPage::is_account_feature_enabled() const
{
    return account_feature_checkbox_ && account_feature_checkbox_->isChecked();
}

bool SettingsPage::is_stats_bar_enabled() const
{
    return status_position_buttons_ && status_position_buttons_->checkedId() == 0;
}

int SettingsPage::get_clipboard_detection_delay() const
{
    return clipboard_delay_spin_->value();
}

QString SettingsPage::get_default_download_dir() const
{
    return download_dir_edit_->text();
}

int SettingsPage::get_max_concurrent_downloads() const
{
    return max_downloads_spin_->value();
}

int SettingsPage::get_default_connections() const
{
    return default_connections_spin_->value();
}

int SettingsPage::get_connection_timeout() const
{
    return connection_timeout_spin_->value();
}

int SettingsPage::get_retry_count() const
{
    return retry_count_spin_->value();
}

void SettingsPage::set_connection_timeout(int seconds)
{
    connection_timeout_spin_->setValue(seconds);
}

void SettingsPage::set_retry_count(int count)
{
    retry_count_spin_->setValue(count);
}

bool SettingsPage::is_notifications_enabled() const
{
    return notifications_checkbox_->isChecked();
}

bool SettingsPage::is_sound_notifications_enabled() const
{
    return sound_notification_checkbox_->isChecked();
}

bool SettingsPage::is_float_widget_enabled() const
{
    return float_enabled_checkbox_->isChecked();
}

bool SettingsPage::is_float_show_active_tasks() const
{
    return float_show_active_checkbox_->isChecked();
}

bool SettingsPage::is_float_show_total_progress() const
{
    return float_show_progress_checkbox_->isChecked();
}

int SettingsPage::get_float_size_preset() const
{
    return float_size_combo_->currentIndex();
}

bool SettingsPage::is_float_shape_compact() const
{
    return !float_shape_combo_ || float_shape_combo_->currentIndex() == 0;
}

int SettingsPage::get_float_opacity_percent() const
{
    return float_opacity_spin_->value();
}

bool SettingsPage::is_float_click_through() const
{
    return float_click_through_checkbox_->isChecked();
}

int SettingsPage::get_task_speed_limit() const
{
    return task_speed_limit_spin_->value();
}

int SettingsPage::get_global_speed_limit() const
{
    return global_speed_limit_spin_->value();
}

int SettingsPage::get_global_upload_speed_limit() const
{
    return global_upload_speed_limit_spin_->value();
}

double SettingsPage::get_seed_ratio() const
{
    return seed_ratio_spin_->value();
}

int SettingsPage::get_seed_time_minutes() const
{
    return seed_time_spin_->value();
}

int SettingsPage::get_trash_retention_days() const
{
    return trash_retention_spin_->value();
}

bool SettingsPage::is_open_file_when_completed() const
{
    return completion_action_combo_ ? completion_action_combo_->currentIndex() == 1 : false;
}

int SettingsPage::get_action_when_completed() const
{
    return completion_action_combo_ ? completion_action_combo_->currentIndex() : 0;
}

int SettingsPage::get_completed_double_click_action() const
{
    return completed_double_click_combo_ ? completed_double_click_combo_->currentIndex() : 0;
}

void SettingsPage::set_auto_extract_enabled_display(bool enabled)
{
    if (auto_extract_checkbox_) {
        auto_extract_checkbox_->setChecked(enabled);
    }
}

bool SettingsPage::is_auto_extract_enabled() const
{
    return auto_extract_checkbox_ ? auto_extract_checkbox_->isChecked() : false;
}

bool SettingsPage::is_daemon_mode_enabled() const
{
    return daemon_enabled_checkbox_ ? daemon_enabled_checkbox_->isChecked() : false;
}

QString SettingsPage::get_daemon_rpc_url() const
{
    return daemon_url_edit_ ? daemon_url_edit_->text().trimmed()
                            : QString("http://127.0.0.1:6800/jsonrpc");
}

QString SettingsPage::get_daemon_rpc_secret() const
{
    return daemon_secret_edit_ ? daemon_secret_edit_->text() : QString();
}

bool SettingsPage::is_check_updates_on_startup_enabled() const
{
    return check_updates_on_startup_checkbox_
               ? check_updates_on_startup_checkbox_->isChecked()
               : false;
}

int SettingsPage::get_update_channel() const
{
    return update_channel_combo_ ? update_channel_combo_->currentData().toInt() : 0;
}

int SettingsPage::get_update_interval_days() const
{
    return update_interval_combo_ ? update_interval_combo_->currentData().toInt() : 1;
}

void SettingsPage::set_task_view_grid(bool grid_view)
{
    if (task_view_buttons_ && task_view_buttons_->button(grid_view ? 0 : 1))
        task_view_buttons_->button(grid_view ? 0 : 1)->setChecked(true);
    if (!task_view_combo_) {
        return;
    }
    const int want = task_view_combo_->findData(grid_view);
    if (want < 0 || task_view_combo_->currentIndex() == want) {
        return;
    }
    // 程序化回写不反向触发 task_view_grid_changed（避免设置页→下载页→设置页回环）
    QSignalBlocker blocker(task_view_combo_);
    task_view_combo_->setCurrentIndex(want);
}

bool SettingsPage::is_task_view_grid() const
{
    if (!task_view_combo_) {
        return true;  // 默认卡片视图
    }
    return task_view_combo_->currentData().toBool();
}

}
