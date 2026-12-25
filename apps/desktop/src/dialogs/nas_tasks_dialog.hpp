/**
 * @file nas_tasks_dialog.hpp
 * @brief NAS task panel (todo NAS-014)
 *
 * Shows the tasks of a NAS node's falcon-daemon and offers view / pause /
 * resume / remove. Every action goes through the injected INasTaskClient —
 * in production a NasTaskClient whose requests carry a fresh signed device
 * claim, so a device the remote daemon has not granted simply gets its
 * calls rejected and the panel reports the refusal; the panel itself holds
 * no authorization shortcut.
 *
 * @author Falcon Team
 * @date 2026-12-26
 */

#pragma once

#include <QDialog>
#include <QString>

#include <functional>
#include <memory>
#include <vector>

#include "services/nas_task_client.hpp"

class QLabel;
class QListWidget;
class QListWidgetItem;
class QPushButton;

namespace falcon::desktop {

class NasTasksDialog : public QDialog
{
    Q_OBJECT

public:
    /// `client` must outlive the dialog. `runner` executes call bodies off
    /// the UI thread (production: QtConcurrent); tests inject a direct
    /// runner so actions complete synchronously.
    NasTasksDialog(QString node_name, INasTaskClient* client,
                   std::function<void(std::function<void()>)> runner,
                   QWidget* parent = nullptr);

    /// Replace the list contents (exposed for tests).
    void populate_tasks(const std::vector<NasTaskEntry>& tasks);
    /// Show an error or info line (exposed for tests).
    void show_status(const QString& text, bool is_error);

    QString selected_gid() const;
    int task_count() const;

private:
    void refresh();
    void act_on_selected(const QString& action,
                         NasTaskResult<bool> (INasTaskClient::*method)(
                             const QString&) const);
    void on_remove();

    QString node_name_;
    INasTaskClient* client_;  // not owned
    std::function<void(std::function<void()>)> runner_;
    bool busy_ = false;

    QLabel* fingerprint_label_ = nullptr;
    QLabel* status_label_ = nullptr;
    QListWidget* task_list_ = nullptr;
    QPushButton* refresh_button_ = nullptr;
    QPushButton* pause_button_ = nullptr;
    QPushButton* resume_button_ = nullptr;
    QPushButton* remove_button_ = nullptr;
};

} // namespace falcon::desktop
