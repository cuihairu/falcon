/**
 * @file add_download_dialog.hpp
 * @brief Add download dialog
 * @author Falcon Team
 * @date 2025-12-28
 */

#pragma once

#include <QDialog>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QPlainTextEdit>

#include <cstddef>

class QToolButton;

#include "utils/url_detector.hpp"
#include "services/download_dialog_policy.hpp"

namespace falcon::desktop {

/**
 * @brief Dialog for adding new download tasks
 *
 * Displays detected URL information and allows user to configure
 * download options before starting the download.
 */
class AddDownloadDialog : public QDialog
{
    Q_OBJECT

public:
    explicit AddDownloadDialog(const UrlInfo& url_info, QWidget* parent = nullptr);
    ~AddDownloadDialog() override = default;

    static constexpr int BatchRequested = QDialog::Accepted + 1;
    void enable_batch();
    void set_default_save_path(const QString& path);
    void set_default_connections(int count);
    /// 做种默认值预填（BT 任务的 seed-ratio/seed-time；min 分钟钳 0）
    void set_seed_defaults(double ratio, std::size_t minutes);
    void set_request_referrer(const QString& referrer);
    void set_request_user_agent(const QString& user_agent);
    void set_request_cookies(const QString& cookies);

    QString get_referrer() const;
    QString get_cookies() const;

    /**
     * @brief Get final download URL
     * @return Download URL
     */
    QString get_url() const;

    /**
     * @brief Get save path
     * @return Save directory path
     */
    QString get_save_path() const;

    /**
     * @brief Get file name
     * @return File name
     */
    QString get_file_name() const;

    /**
     * @brief Get number of concurrent connections
     * @return Connection count
     */
    int get_connections() const;

    /**
     * @brief Get selected user agent
     * @return User agent string
     */
    QString get_user_agent() const;

    /// 做种份额比（BT 任务完成后的做种停止阈值；aria2 seed-ratio 同语义）
    double get_seed_ratio() const;
    /// 做种时长上限（分钟；0 = 不限时，纯按 ratio 停止）
    std::size_t get_seed_time_minutes() const;

private slots:
    /**
     * @brief Browse for save directory
     */
    void browse_directory();

    /**
     * @brief Start download
     */
    void start_download();

    /**
     * @brief Cancel dialog
     */
    void cancel_dialog();

private:
    void setup_ui();
    QWidget* create_page_hero();
    QWidget* create_url_section_widget();
    QWidget* create_file_section_widget();
    QWidget* create_options_section_widget();
    QLayout* create_button_layout();
    void on_url_edited(const QString& text);
    download_dialog_policy::AdvancedOptions current_advanced_options() const;
    void refresh_advanced_toggle();

    // URL Info
    UrlInfo url_info_;
    // 新任务模式下(URL 未知,用户手动输入)跟踪文件名是否已被用户
    // 手改——未手改时随 URL 变化自动推断,手改后不再覆盖
    bool file_name_edited_ = false;

    // 内容完整展示所需高度（含页脚按钮）；构造期按屏幕可用高度取小，
    // 屏幕装不下时由内容区滚动兜底，页脚按钮始终可见
    int preferred_height_ = 0;

    // UI Components
    QLabel* url_label_;
    QLineEdit* url_edit_;
    QLabel* protocol_label_;
    QLineEdit* file_name_edit_;
    QLineEdit* save_path_edit_;
    QPushButton* browse_button_;
    QSpinBox* connections_spin_;
    QDoubleSpinBox* seed_ratio_spin_;
    QSpinBox* seed_time_spin_;
    QLineEdit* user_agent_edit_;
    QLineEdit* referrer_edit_;
    QPlainTextEdit* cookies_edit_;
    QPushButton* batch_button_ = nullptr;
    QPushButton* start_button_;
    QPushButton* cancel_button_;
    QToolButton* advanced_toggle_ = nullptr;
    download_dialog_policy::AdvancedOptions advanced_baseline_;
};

} // namespace falcon::desktop
