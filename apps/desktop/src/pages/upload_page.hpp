#pragma once

#include <rpc/rpc_snapshots.hpp>
#include <services/upload_empty_policy.hpp>
#include <QWidget>
#include <QHash>
#include <vector>

class QButtonGroup;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace falcon::desktop {

class UploadPage final : public QWidget {
    Q_OBJECT
public:
    using Snapshot = falcon::daemon::rpc::TaskSnapshot;
    explicit UploadPage(bool history, QWidget* parent = nullptr);
    void set_tasks(const std::vector<Snapshot>& tasks);
    /// UI-UX-008: full task snapshot used to find completed BT seed candidates
    /// for the empty-state "Choose file to seed" action
    void set_seed_candidates(const std::vector<Snapshot>& all_tasks);
    void set_limit(int kb_per_second);
    /// Target share ratio for seeding ratio progress (UIP-066; default 1.0)
    void set_seed_ratio_target(double target);
    void reset_filters(bool seeds_only = false, bool active_only = false);
    static bool is_upload(const Snapshot& task);
    static bool is_history(const Snapshot& task);

signals:
    void limit_requested();
    void stop_requested(falcon::TaskId id);
    void details_requested(const Snapshot& task);
    /// UI-UX-008: a completed BT file was chosen for seeding from the empty state;
    /// the host reports the engine capability boundary honestly
    void seed_requested(falcon::TaskId id);
    void show_history_requested();
    void show_uploads_requested();

protected:
    void showEvent(QShowEvent* event) override;

private:
    void refresh();
    void apply_column_layout();
    void show_analysis();
    void fill_row(int row, const Snapshot& task, bool new_row);
    void show_actions(falcon::TaskId id, const QPoint& pos);
    void request_stop(falcon::TaskId id);
    /// Persist stop times for the current history set (UIP-067)
    void persist_stop_times();
    const Snapshot* find_task(falcon::TaskId id) const;
    void on_empty_primary_clicked();

    bool history_;
    int limit_kb_ = 0;
    std::vector<Snapshot> tasks_;
    std::vector<Snapshot> seed_candidates_;
    // completed_at is the download completion time, not the end of seeding.
    QHash<falcon::TaskId, QString> observed_stops_;
    QButtonGroup* tabs_;
    QComboBox* kind_ = nullptr;
    QComboBox* protocol_ = nullptr;
    QLineEdit* query_;
    QWidget* filter_bar_ = nullptr;
    QWidget* empty_ = nullptr;
    QLabel* empty_glyph_ = nullptr;
    QLabel* empty_title_ = nullptr;
    QLabel* empty_detail_ = nullptr;
    QPushButton* empty_primary_ = nullptr;
    QPushButton* empty_secondary_ = nullptr;
    QTableWidget* table_;
    QPushButton* limit_ = nullptr;
    QPushButton* clear_ = nullptr;
    QStringList labels_;
};

} // namespace falcon::desktop
