/**
 * @file trash_page.hpp
 * @brief 回收站页面：已删除任务的记录与成品文件（恢复/彻底删除/清空）
 * @author Falcon Team
 * @date 2026-09-28
 */

#pragma once

#include <falcon/task_files/trash_store.hpp>

#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

namespace falcon::desktop {

/**
 * @brief 回收站页面
 *
 * 纯展示组件：set_entries() 全量替换条目并重建表格；操作经信号交由
 * MainWindow 转发 DownloadService（worker 线程执行，trash_changed
 * 回来后再刷新）。
 */
class TrashPage : public QWidget
{
    Q_OBJECT

public:
    explicit TrashPage(QWidget* parent = nullptr);

    /// 全量替换回收站条目并刷新显示
    void set_entries(const std::vector<TrashEntry>& entries);
    /// Inject second-confirm stub (for UIP-078 tests; default QMessageBox::warning with default No)
    void set_confirm_action_for_test(std::function<bool(const QString& prompt)> handler);

signals:
    void restore_requested(std::uint64_t id);
    void purge_requested(std::uint64_t id);
    void clear_requested();

private:
    void setup_ui();
    QWidget* create_page_hero();
    void update_hero_description();
    bool confirm_permanent(const QString& prompt);
    void rebuild_table();
    void refresh_empty_icon();
    static QString format_bytes(std::uint64_t bytes);
    static QString format_deleted_at(std::int64_t epoch_seconds);
    static QString remaining_text(std::int64_t epoch_seconds);
    static QString status_text(const TrashEntry& entry);

protected:
    bool event(QEvent* event) override;

private:
    QTableWidget* table_ = nullptr;
    QLabel* count_label_ = nullptr;
    QLabel* hero_description_ = nullptr;
    QWidget* empty_state_ = nullptr;
    QLabel* empty_icon_ = nullptr;
    QPushButton* clear_button_ = nullptr;

    std::vector<TrashEntry> entries_;
    std::function<bool(const QString&)> confirm_action_handler_;
};

} // namespace falcon::desktop
