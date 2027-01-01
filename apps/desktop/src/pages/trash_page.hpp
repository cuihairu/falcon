/**
 * @file trash_page.hpp
 * @brief Trash page: deleted task records and completed files (restore/purge/clear)
 * @author Falcon Team
 * @date 2026-09-28
 */

#pragma once

#include <falcon/task_files/trash_store.hpp>

#include <QLabel>
#include <QSpacerItem>
#include <QPushButton>
#include <QTableWidget>
#include <QWidget>

#include <cstdint>
#include <functional>
#include <vector>

namespace falcon::desktop {

/**
 * @brief Trash page
 *
 * Presentation-only widget: set_entries() replaces the entries and rebuilds the
 * table. Actions are forwarded via signals to MainWindow and DownloadService
 * (executed on the worker thread; refreshed when trash_changed returns).
 */
class TrashPage : public QWidget
{
    Q_OBJECT

public:
    explicit TrashPage(QWidget* parent = nullptr);

    /// Replace all trash entries and refresh the view.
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
    QSpacerItem* bottom_spacer_ = nullptr;

    std::vector<TrashEntry> entries_;
    std::function<bool(const QString&)> confirm_action_handler_;
};

} // namespace falcon::desktop
