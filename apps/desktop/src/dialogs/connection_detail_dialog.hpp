/**
 * @file connection_detail_dialog.hpp
 * @brief Connection breakdown dialog driven by real protocol connection rows.
 */

#pragma once

#include <QDialog>

#include <rpc/rpc_snapshots.hpp>

#include <functional>
#include <vector>

class QLabel;
class QTableWidget;
class QWidget;

namespace falcon::desktop {

/// Real connection counts and per-endpoint rows for one task snapshot.
struct ConnectionDetail {
    int mirror_count = 0;
    int peer_count = 0;
    int dht_count = 0;
    std::vector<falcon::ConnectionRow> rows;
};

/// Connection detail view opened from clickable mirror / peer / DHT chips.
class ConnectionDetailDialog final : public QDialog {
    Q_OBJECT
public:
    enum class Kind { Mirror, Peer, Dht };

    explicit ConnectionDetailDialog(Kind kind, const QString& task_name,
                                    const ConnectionDetail& detail,
                                    QWidget* parent = nullptr);

    Kind kind() const { return kind_; }
    QTableWidget* table() const { return table_; }
    QLabel* empty_label() const { return empty_label_; }

private:
    Kind kind_;
    QTableWidget* table_ = nullptr;
    QLabel* empty_label_ = nullptr;
};

/// Derive chip counts and endpoint rows from a task snapshot.
ConnectionDetail connection_detail_from_snapshot(
    const falcon::daemon::rpc::TaskSnapshot& snapshot, bool active);

/// Filter real endpoint rows for one detail dialog kind.
std::vector<falcon::ConnectionRow> filter_connection_rows(
    const std::vector<falcon::ConnectionRow>& rows,
    ConnectionDetailDialog::Kind kind);

/// Build clickable mirror / peer / DHT chips matching the prototype inline row.
QWidget* make_connection_chips(const ConnectionDetail& detail,
                               QWidget* parent,
                               const std::function<void(ConnectionDetailDialog::Kind)>& on_open);

/// Open the connection breakdown modally; closing returns to the caller view.
void open_connection_detail(ConnectionDetailDialog::Kind kind,
                            const QString& task_name,
                            const ConnectionDetail& detail, QWidget* parent);

} // namespace falcon::desktop
