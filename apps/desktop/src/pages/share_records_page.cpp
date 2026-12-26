#include "social_pages.hpp"
#include "../services/local_store.hpp"
#include "../widgets/proto_widgets.hpp"
#include "../widgets/ui_components.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace falcon::desktop::proto {

// ============================================================
// 分享记录
// ============================================================
ShareRecordsPage::ShareRecordsPage(QWidget* parent)
    : ProtoPage(parent)
{
    refresh();
}

void ShareRecordsPage::refresh()
{
    set_header(tr("分享记录"), {});
    clear_content();
    build_content();
}

void ShareRecordsPage::build_content()
{
    LocalStore& store = LocalStore::instance();
    auto* content = content_layout();
    QVector<ShareRecord> records;
    for (const ShareRecord& record : store.share_records()) {
        const bool group_share = record.method.contains(QStringLiteral("group"),
                                                         Qt::CaseInsensitive) ||
                                 record.method.contains(QStringLiteral("分组"));
        if (filter_index_ == 1 && group_share) continue;
        if (filter_index_ == 2 && !group_share) continue;
        records.append(record);
    }

    // 原型节头一行三段：h3 全部记录 + tiny 副行 + 右端 .segmented 分段选择
    // （并列分段非下拉）。原型副行「最近 30 天」是保留窗口口径，生产记录
    // 本机持续保留无窗口（18 逻辑），副行取真实条数；原型分段标签是方向轴
    // （我分享的/分享给我的），生产 ShareRecord 无方向字段（差异 38），
    // 保留生产方式轴标签。
    auto* records_card = section_card(QString(), this);
    auto* records_layout = qobject_cast<QVBoxLayout*>(records_card->layout());
    auto* head = new QWidget(records_card);
    head->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* head_layout = new QHBoxLayout(head);
    head_layout->setContentsMargins(0, 0, 0, 0);
    head_layout->setSpacing(10);
    auto* head_text = new QVBoxLayout();
    head_text->setSpacing(2);
    auto* title_label = new QLabel(tr("全部记录"), head);
    // 差异 33:原型该节头同样是 .section-card h3(14px/700 正文色)
    title_label->setObjectName("sectionTitle");
    head_text->addWidget(title_label);
    auto* caption = new QLabel(tr("共 %1 条").arg(records.size()), head);
    caption->setObjectName("summaryCaption");
    head_text->addWidget(caption);
    head_layout->addLayout(head_text, 1);
    auto* filter = new QComboBox(head);
    filter->addItem(tr("全部记录"));
    filter->addItem(tr("单次传送"));
    filter->addItem(tr("分组分享"));
    filter->setCurrentIndex(filter_index_);
    filter->hide();  // 隐藏 model（同 discovery sort_combo_ 惯例），分段器代为呈现
    connect(filter, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &ShareRecordsPage::on_filter_changed);
    head_layout->addWidget(segmented_control(
        filter, {tr("全部"), tr("单次传送"), tr("分组分享")}, head));
    records_layout->addWidget(head);
    QVector<DataTableRow> rows;
    for (const ShareRecord& record : records) {
        DataTableBadgeRole status_role = DataTableBadgeRole::Muted;
        if (record.status == QLatin1String(share_status::kSending)) {
            status_role = DataTableBadgeRole::Info;
        } else if (record.status == QLatin1String(share_status::kCompleted)) {
            status_role = DataTableBadgeRole::Success;
        } else if (record.status == QLatin1String(share_status::kFailed)) {
            status_role = DataTableBadgeRole::Danger;
        }
        rows.append({
            DataTableCell::title_with_detail(record.content, record.size),
            DataTableCell::text(record.target),
            DataTableCell::badge(record.method, DataTableBadgeRole::Accent),
            DataTableCell::text(format_timestamp(record.created_at)),
            DataTableCell::badge(share_status_label(record.status), status_role),
        });
    }
    if (rows.isEmpty()) {
        rows.append({DataTableCell::text(filter_index_ == 2
                                             ? tr("暂无分组分享记录")
                                             : tr("暂无分享记录")),
                     DataTableCell::text(QStringLiteral("—")),
                     DataTableCell::text(QStringLiteral("—")),
                     DataTableCell::text(QStringLiteral("—")),
                     DataTableCell::text(QStringLiteral("—"))});
    }
    auto* records_table = data_table(
        QStringList() << tr("内容") << tr("对象") << tr("方式") << tr("时间") << tr("状态"),
        rows, records_card);
    records_layout->addWidget(records_table, 1);
    auto* clear = new QPushButton(tr("清空记录"), records_card);
    clear->setObjectName("toolButton");
    connect(clear, &QPushButton::clicked, this, &ShareRecordsPage::on_clear_records);
    records_layout->addWidget(clear, 0, Qt::AlignRight);
    records_card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    content->addWidget(records_card, 1);

    content->addWidget(notice(
        tr("一次性码传送的记录只保留「发生过」与文件信息，不保留码本身；记录保存在本机。"),
        this));
}

void ShareRecordsPage::on_filter_changed(int index)
{
    filter_index_ = qBound(0, index, 2);
    refresh();
}

void ShareRecordsPage::on_clear_records()
{
    if (QMessageBox::question(this, tr("清空记录"), tr("确定清空全部分享记录？"))
        == QMessageBox::Yes) {
        LocalStore::instance().clear_share_records();
        refresh();
    }
}

} // namespace falcon::desktop::proto
