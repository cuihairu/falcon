/**
 * @file connection_detail_dialog.cpp
 * @brief Real connection breakdown dialog implementation.
 */

#include "connection_detail_dialog.hpp"

#include "widgets/proto_widgets.hpp"
#include "widgets/ui_components.hpp"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace falcon::desktop {
namespace {

QString format_conn_bytes(std::uint64_t bytes)
{
    if (bytes >= 1024ULL * 1024 * 1024) {
        return QStringLiteral("%1 GB").arg(bytes / (1024.0 * 1024 * 1024), 0, 'f', 1);
    }
    if (bytes >= 1024ULL * 1024) {
        return QStringLiteral("%1 MB").arg(bytes / (1024.0 * 1024), 0, 'f', 1);
    }
    if (bytes >= 1024) {
        return QStringLiteral("%1 KB").arg(bytes / 1024.0, 0, 'f', 1);
    }
    return QStringLiteral("%1 B").arg(bytes);
}

QString format_conn_speed(std::uint64_t bytes_per_second)
{
    return bytes_per_second > 0
               ? format_conn_bytes(bytes_per_second) + QObject::tr("/s")
               : QStringLiteral("—");
}

QString source_label(const std::string& source)
{
    if (source == "mirror") return QObject::tr("镜像源");
    if (source == "tracker") return QObject::tr("Tracker");
    if (source == "dht") return QObject::tr("DHT");
    if (source == "pex") return QObject::tr("PEX");
    if (source == "lsd") return QObject::tr("LSD");
    if (source == "incoming") return QObject::tr("被动接入");
    if (source == "resume") return QObject::tr("断点恢复");
    return QObject::tr("直连");
}

QString status_label(const std::string& status)
{
    if (status == "downloading") return QObject::tr("下载中");
    if (status == "uploading") return QObject::tr("上传中");
    if (status == "seed") return QObject::tr("做种");
    if (status == "connecting") return QObject::tr("连接中");
    return QObject::tr("活跃");
}

QStringList columns_for(ConnectionDetailDialog::Kind kind)
{
    switch (kind) {
        case ConnectionDetailDialog::Kind::Mirror:
            return {QObject::tr("镜像 / 来源"), QObject::tr("协议"),
                    QObject::tr("已下载"), QObject::tr("速率"), QObject::tr("状态")};
        case ConnectionDetailDialog::Kind::Peer:
            return {QObject::tr("Peer 地址"), QObject::tr("客户端"), QObject::tr("来源"),
                    QObject::tr("已下载"), QObject::tr("已上传"),
                    QObject::tr("下载速率"), QObject::tr("上传速率"), QObject::tr("状态")};
        case ConnectionDetailDialog::Kind::Dht:
            return {QObject::tr("节点 / 追踪器"), QObject::tr("类型"), QObject::tr("来源"),
                    QObject::tr("已下载"), QObject::tr("上传速率"), QObject::tr("状态")};
    }
    return {};
}

QStringList row_for(ConnectionDetailDialog::Kind kind, const falcon::ConnectionRow& row)
{
    const QString endpoint = QString::fromStdString(row.endpoint);
    const QString client = QString::fromStdString(row.client);
    const QString source = source_label(row.source);
    const QString status = status_label(row.status);
    switch (kind) {
        case ConnectionDetailDialog::Kind::Mirror:
            return {endpoint, client.isEmpty() ? source : client,
                    format_conn_bytes(row.downloaded), format_conn_speed(row.down_speed),
                    status};
        case ConnectionDetailDialog::Kind::Peer:
            return {endpoint, client.isEmpty() ? QStringLiteral("—") : client, source,
                    format_conn_bytes(row.downloaded), format_conn_bytes(row.uploaded),
                    format_conn_speed(row.down_speed), format_conn_speed(row.up_speed), status};
        case ConnectionDetailDialog::Kind::Dht:
            return {endpoint, client.isEmpty() ? source : client, source,
                    format_conn_bytes(row.downloaded), format_conn_speed(row.up_speed), status};
    }
    return {};
}

} // namespace

std::vector<falcon::ConnectionRow> filter_connection_rows(
    const std::vector<falcon::ConnectionRow>& rows,
    ConnectionDetailDialog::Kind kind)
{
    std::vector<falcon::ConnectionRow> out;
    for (const auto& row : rows) {
        const bool is_mirror = row.source == "mirror" || row.source == "tracker";
        const bool is_peer = !is_mirror;
        const bool is_dht = row.source == "dht" || row.source == "tracker";
        const bool match = kind == ConnectionDetailDialog::Kind::Mirror ? is_mirror
                           : kind == ConnectionDetailDialog::Kind::Peer ? is_peer
                                                                        : is_dht;
        if (match) out.push_back(row);
    }
    return out;
}

ConnectionDetail connection_detail_from_snapshot(
    const falcon::daemon::rpc::TaskSnapshot& snapshot, bool active)
{
    ConnectionDetail detail;
    detail.rows = snapshot.connection_rows;
    const auto mirror_rows = filter_connection_rows(detail.rows, ConnectionDetailDialog::Kind::Mirror);
    const auto peer_rows = filter_connection_rows(detail.rows, ConnectionDetailDialog::Kind::Peer);
    const auto dht_rows = filter_connection_rows(detail.rows, ConnectionDetailDialog::Kind::Dht);
    detail.mirror_count = std::max<int>(
        static_cast<int>(mirror_rows.size()),
        active ? static_cast<int>(snapshot.num_tracker.value_or(0)) : 0);
    detail.peer_count = std::max<int>(
        static_cast<int>(peer_rows.size()),
        active ? static_cast<int>(snapshot.num_connections.value_or(
                     snapshot.num_seeders.value_or(0))) : 0);
    detail.dht_count = std::max<int>(
        static_cast<int>(dht_rows.size()),
        active ? static_cast<int>(snapshot.num_dht.value_or(0)) : 0);
    return detail;
}

ConnectionDetailDialog::ConnectionDetailDialog(Kind kind, const QString& task_name,
                                               const ConnectionDetail& detail,
                                               QWidget* parent)
    : QDialog(parent), kind_(kind)
{
    setWindowTitle(kind == Kind::Mirror ? tr("镜像与来源明细")
                   : kind == Kind::Peer ? tr("Peer 连接明细")
                                        : tr("DHT 与发现节点"));
    setObjectName(QStringLiteral("connectionDetailDialog"));
    resize(720, 340);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    auto* head = new QHBoxLayout;
    auto* back = new QPushButton(tr("← 返回"), this);
    back->setObjectName(QStringLiteral("connectionDetailBack"));
    back->setCursor(Qt::PointingHandCursor);
    connect(back, &QPushButton::clicked, this, &QDialog::reject);
    head->addWidget(back);
    head->addWidget(ui::label(windowTitle(), this, "sectionTitle"));
    head->addStretch(1);
    root->addLayout(head);

    auto* subtitle = ui::label(
        task_name + tr(" · 实时连接明细（来自协议层）"),
        this, "summaryCaption");
    subtitle->setWordWrap(true);
    root->addWidget(subtitle);

    const auto rows = filter_connection_rows(detail.rows, kind);
    const QStringList columns = columns_for(kind);
    table_ = new QTableWidget(static_cast<int>(rows.size()), columns.size(), this);
    table_->setObjectName(QStringLiteral("connectionDetailTable"));
    table_->setHorizontalHeaderLabels(columns);
    table_->setWordWrap(true);
    table_->horizontalHeader()->setStretchLastSection(false);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int col = 1; col < columns.size(); ++col) {
        table_->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
    }
    table_->verticalHeader()->setVisible(false);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    for (int row = 0; row < static_cast<int>(rows.size()); ++row) {
        const QStringList cells = row_for(kind, rows[row]);
        for (int col = 0; col < columns.size(); ++col) {
            auto* item = new QTableWidgetItem(proto::wrap_long_value(cells.value(col)));
            item->setTextAlignment(Qt::Alignment(Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap));
            table_->setItem(row, col, item);
        }
    }
    table_->resizeRowsToContents();
    root->addWidget(table_, 1);

    empty_label_ = ui::label(
        tr("当前无逐条连接明细；协议层仅发布了计数。"),
        this, "summaryCaption");
    empty_label_->setObjectName(QStringLiteral("connectionDetailEmpty"));
    empty_label_->setVisible(rows.empty());
    table_->setVisible(!rows.empty());
    root->addWidget(empty_label_);

    root->addWidget(ui::label(
        kind == Kind::Dht
            ? tr("DHT 与 Tracker 条目来自 libtorrent 的 peer 来源旗标与追踪器列表。")
            : tr("镜像与 Peer 明细来自协议层实时连接采样；无活跃连接时不展示示例数据。"),
        this, "summaryCaption"));
}

QWidget* make_connection_chips(const ConnectionDetail& detail,
                               QWidget* parent,
                               const std::function<void(ConnectionDetailDialog::Kind)>& on_open)
{
    auto* host = new QWidget(parent);
    host->setObjectName(QStringLiteral("connectionChips"));
    auto* row = new QHBoxLayout(host);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);
    row->setSizeConstraint(QLayout::SetMinimumSize);
    const struct ChipSpec {
        ConnectionDetailDialog::Kind kind;
        QString key;
        QString label;
        int count;
    } chips[] = {
        {ConnectionDetailDialog::Kind::Mirror, QStringLiteral("Mirror"),
         QObject::tr("镜像"), detail.mirror_count},
        {ConnectionDetailDialog::Kind::Peer, QStringLiteral("Peer"),
         QObject::tr("Peer"), detail.peer_count},
        {ConnectionDetailDialog::Kind::Dht, QStringLiteral("Dht"),
         QObject::tr("DHT"), detail.dht_count},
    };
    for (const auto& spec : chips) {
        auto* button = new QPushButton(QStringLiteral("%1 %2").arg(spec.label).arg(spec.count), host);
        button->setObjectName(QStringLiteral("connChip") + spec.key);
        button->setCursor(Qt::PointingHandCursor);
        button->setFixedHeight(20);
        button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        button->setEnabled(spec.count > 0 && on_open);
        button->setToolTip(spec.count > 0 ? QObject::tr("查看%1明细").arg(spec.label)
                                          : QObject::tr("当前无%1连接").arg(spec.label));
        QObject::connect(button, &QPushButton::clicked, host,
                         [on_open, kind = spec.kind] { if (on_open) on_open(kind); });
        row->addWidget(button);
    }
    row->addStretch(1);
    return host;
}

void open_connection_detail(ConnectionDetailDialog::Kind kind,
                            const QString& task_name,
                            const ConnectionDetail& detail, QWidget* parent)
{
    ConnectionDetailDialog dialog(kind, task_name, detail, parent);
    dialog.exec();
}

} // namespace falcon::desktop
