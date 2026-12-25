/**
 * @file status_bar.hpp
 * @brief 底部状态栏组件(传输速度、计数和快捷入口)
 * @author Falcon Team
 * @date 2026-04-15
 */

#pragma once

#include <QWidget>
#include <QLabel>
#include <QPushButton>
#include <QHBoxLayout>

namespace falcon::desktop {

/**
 * @brief 底部状态栏
 *
 * 只承载真实数据:全局下载速度与任务计数,
 * 由 MainWindow 经 DownloadService 的 stats 快照推送。
 */
class StatusBar : public QWidget
{
    Q_OBJECT

public:
    explicit StatusBar(QWidget* parent = nullptr);
    ~StatusBar() override;

    void set_download_speed(uint64_t bytes_per_second);
    void set_upload_speed(uint64_t bytes_per_second);
    void set_task_counts(int downloading, int completed);
    void set_upload_counts(int uploading, int seeding);
    void set_engine(bool remote);
    /// Show engine online/offline live dot with the given token color (UIP-004)
    void set_engine_online(bool online, const QColor& color);
    /// Build the status customization menu (checkable sections + reset) (UIP-005)
    QMenu* build_customize_menu(QWidget* parent);
    void set_groups_enabled(bool devices, bool account);

    // 语义状态徽标(下载中/已完成/暂停/失败,与 QSS chipStatus 属性
    // 选择器的四键一一对应);计数为 0 的徽标隐藏,空会话状态栏保持干净。
    void set_status_chips(int running, int done, int warn, int failed);

signals:
    void rateClicked(bool upload);
    void pageRequested(const QString& key);

private:
    void setup_ui();
    static QString format_speed(uint64_t bytes_per_second);

    QHBoxLayout* main_layout_;

    // 统计信息标签
    QPushButton* speed_label_ = nullptr;
    QPushButton* upload_speed_ = nullptr;
    QPushButton* task_count_label_ = nullptr;
    QPushButton* upload_count_ = nullptr;
    QPushButton* seeding_count_ = nullptr;
    QPushButton* engine_ = nullptr;
    QLabel* engine_dot_ = nullptr;
    QPushButton* devices_ = nullptr;
    QPushButton* shares_ = nullptr;
    void sync_visibility();
    bool devices_enabled_ = true;
    bool shares_enabled_ = true;

    // 语义状态徽标(顺序 = set_status_chips 参数序 = fluent_*.qss 键序)
    QLabel* status_chips_[4];
};

} // namespace falcon::desktop
