#pragma once

#include <QWidget>
#include <QDate>

#include <rpc/rpc_snapshots.hpp>

#include <vector>
#include <map>

class QButtonGroup;
class QHBoxLayout;
class QLabel;
class QVBoxLayout;

namespace falcon::desktop {

class DownloadStatsPage final : public QWidget
{
    Q_OBJECT

public:
    explicit DownloadStatsPage(QWidget* parent = nullptr);

    void set_tasks(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);

signals:
    void back_requested();

private:
    void refresh();
    void rebuild_list(QVBoxLayout* layout,
                      const std::vector<QPair<QString, quint64>>& rows,
                      const QString& empty_text, bool as_share = false,
                      bool show_bar = true);
    void rebuild_daily_chart(const std::map<QDate, quint64>& daily,
                             const QDate& start, const QDate& today);

    std::vector<falcon::daemon::rpc::TaskSnapshot> tasks_;
    int period_days_ = 7;
    QButtonGroup* period_buttons_ = nullptr;
    QLabel* total_value_ = nullptr;
    QLabel* bt_value_ = nullptr;
    QLabel* direct_value_ = nullptr;
    QHBoxLayout* daily_chart_layout_ = nullptr;
    QVBoxLayout* protocol_layout_ = nullptr;
    QVBoxLayout* category_layout_ = nullptr;
};

} // namespace falcon::desktop
