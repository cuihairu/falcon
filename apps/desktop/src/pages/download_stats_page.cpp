#include "widgets/ui_components.hpp"
#include "download_stats_page.hpp"

#include "utils/format_utils.hpp"

#include <QButtonGroup>
#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QStringList>
#include <QPainter>
#include <QVBoxLayout>

#include <algorithm>
#include <map>

namespace falcon::desktop {
namespace {

/** Daily chart bar: proportional accent column, no track (UIP-080). */
class DailyBar final : public QWidget
{
public:
    explicit DailyBar(int height, QWidget* parent) : QWidget(parent)
    {
        setFixedHeight(height);
        setFixedWidth(24);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setPen(Qt::NoPen);
        QColor fill = palette().color(QPalette::Highlight);
        if (!fill.isValid()) fill = QColor(0, 120, 212);
        painter.setBrush(fill);
        painter.drawRoundedRect(rect(), 4.0, 4.0);
    }
};

QWidget* summary_card(const QString& title, const QString& value_id,
                      QLabel** value, const QString& caption,
                      QWidget* parent)
{
    auto* card = new QWidget(parent);
    card->setObjectName("downloadStatsCard");
    card->setAttribute(Qt::WA_StyledBackground, true);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(5);
    auto* heading = new QLabel(title, card);
    heading->setObjectName("summaryCaption");
    layout->addWidget(heading);
    *value = new QLabel(QStringLiteral("0 B"), card);
    // Keep the #summaryValue objectName so the 20px/600 rule applies; the
    // per-card id lives in the statsValue property (UIP-079).
    (*value)->setObjectName("summaryValue");
    (*value)->setProperty("statsValue", value_id);
    layout->addWidget(*value);
    auto* hint = new QLabel(caption, card);
    hint->setObjectName("cardInfoLabel");
    hint->setWordWrap(true);
    layout->addWidget(hint);
    return card;
}

QWidget* section_card(const QString& title, QVBoxLayout** content, QWidget* parent)
{
    auto* card = new QWidget(parent);
    card->setObjectName("downloadStatsCard");
    card->setAttribute(Qt::WA_StyledBackground, true);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 16);
    layout->setSpacing(10);
    auto* heading = new QLabel(title, card);
    heading->setObjectName("sectionTitle");
    layout->addWidget(heading);
    *content = new QVBoxLayout();
    (*content)->setSpacing(8);
    layout->addLayout(*content);
    return card;
}

QString category_for(const QString& suffix)
{
    const QString ext = suffix.toLower();
    if (QStringList{QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("avi"),
                    QStringLiteral("mov"), QStringLiteral("webm"), QStringLiteral("mp3"),
                    QStringLiteral("flac"), QStringLiteral("wav")}.contains(ext)) {
        return QStringLiteral("影视");
    }
    if (QStringList{QStringLiteral("pdf"), QStringLiteral("doc"), QStringLiteral("docx"),
                    QStringLiteral("xls"), QStringLiteral("xlsx"), QStringLiteral("ppt"),
                    QStringLiteral("pptx"), QStringLiteral("txt"), QStringLiteral("md")}.contains(ext)) {
        return QStringLiteral("文档");
    }
    if (QStringList{QStringLiteral("exe"), QStringLiteral("msi"), QStringLiteral("dmg"),
                    QStringLiteral("deb"), QStringLiteral("rpm"), QStringLiteral("appimage")}.contains(ext)) {
        return QStringLiteral("软件");
    }
    return QStringLiteral("其他");
}

bool is_bt_url(const std::string& value)
{
    const QString url = QString::fromStdString(value).trimmed().toLower();
    return url.startsWith(QStringLiteral("magnet:")) ||
           url.startsWith(QStringLiteral("torrent:")) ||
           url.endsWith(QStringLiteral(".torrent"));
}

bool is_http_or_ftp_url(const std::string& value)
{
    const QString url = QString::fromStdString(value).trimmed().toLower();
    return url.startsWith(QStringLiteral("http://")) ||
           url.startsWith(QStringLiteral("https://")) ||
           url.startsWith(QStringLiteral("ftp://"));
}

} // namespace

DownloadStatsPage::DownloadStatsPage(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("downloadStatsPage");
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(24, 22, 24, 24);
    root->setSpacing(12);

    auto* header = new QHBoxLayout();
    auto* back = new QPushButton(tr("‹ 返回下载"), this);
    back->setObjectName("downloadBatchButton");
    connect(back, &QPushButton::clicked, this, &DownloadStatsPage::back_requested);
    header->addWidget(back);
    auto* title = new QLabel(tr("下载统计"), this);
    title->setObjectName("pageTitle");
    header->addWidget(title);
    header->addStretch(1);
    period_buttons_ = new QButtonGroup(this);
    period_buttons_->setExclusive(true);
    auto* period_container = new QWidget(this);
    period_container->setObjectName("viewSegmented");
    auto* period_layout = new QHBoxLayout(period_container);
    period_layout->setContentsMargins(3, 3, 3, 3);
    period_layout->setSpacing(0);
    for (const auto& item : {qMakePair(7, tr("近 7 天")), qMakePair(30, tr("近 30 天"))}) {
        auto* button = new QPushButton(item.second, period_container);
        button->setCheckable(true);
        button->setObjectName("viewSegmentButton");
        period_buttons_->addButton(button, item.first);
        period_layout->addWidget(button);
    }
    header->addWidget(period_container);
    period_buttons_->button(7)->setChecked(true);
    connect(period_buttons_, &QButtonGroup::idClicked, this, [this](int days) {
        period_days_ = days;
        refresh();
    });
    root->addLayout(header);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* body = new QWidget(scroll);
    auto* body_layout = new QVBoxLayout(body);
    body_layout->setContentsMargins(0, 0, 0, 0);
    body_layout->setSpacing(12);

    auto* summary = new QHBoxLayout();
    summary->setSpacing(12);
    summary->addWidget(summary_card(tr("下载总量"), QStringLiteral("totalValue"), &total_value_,
                                   tr("所选周期内已完成的数据"), body), 1);
    summary->addWidget(summary_card(tr("BT 协议任务"), QStringLiteral("btValue"), &bt_value_,
                                   tr("按任务链接协议归类"), body), 1);
    summary->addWidget(summary_card(tr("HTTP / FTP"), QStringLiteral("directValue"), &direct_value_,
                                   tr("按任务链接协议归类"), body), 1);
    body_layout->addLayout(summary);

    QVBoxLayout* daily_content = nullptr;
    body_layout->addWidget(section_card(tr("每日下载流量"), &daily_content, body));
    auto* chart = new QWidget(body);
    daily_chart_layout_ = new QHBoxLayout(chart);
    daily_chart_layout_->setContentsMargins(0, 4, 0, 0);
    daily_chart_layout_->setSpacing(4);
    daily_content->addWidget(chart);
    auto* details = new QHBoxLayout();
    details->setSpacing(12);
    details->addWidget(section_card(tr("协议类型"), &protocol_layout_, body), 1);
    details->addWidget(section_card(tr("资源分类"), &category_layout_, body), 1);
    body_layout->addLayout(details);
    auto* note = new QLabel(
        tr("统计基于当前任务记录。BT 协议的 peer 与 webseed 字节无法由现有引擎快照区分；未识别协议计入总量并单列。"), body);
    note->setObjectName("cardInfoLabel");
    note->setWordWrap(true);
    body_layout->addWidget(note);

    scroll->setWidget(body);
    root->addWidget(scroll, 1);
    refresh();
}

void DownloadStatsPage::set_tasks(
    const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks)
{
    tasks_ = tasks;
    refresh();
}

void DownloadStatsPage::rebuild_list(
    QVBoxLayout* layout, const std::vector<QPair<QString, quint64>>& rows,
    const QString& empty_text, bool as_share, bool show_bar)
{
    if (!layout) return;
    ui::clear_layout(layout);
    if (rows.empty()) {
        auto* empty = new QLabel(empty_text, this);
        empty->setObjectName("cardInfoLabel");
        layout->addWidget(empty);
        return;
    }
    quint64 total = 0;
    for (const auto& row : rows) total += row.second;
    quint64 maximum = 1;
    for (const auto& row : rows) maximum = std::max(maximum, row.second);
    for (const auto& row : rows) {
        auto* line = new QHBoxLayout();
        auto* label = new QLabel(row.first, this);
        label->setObjectName("statsRowName");
        line->addWidget(label);
        if (show_bar) {
            // Source rows: the bar itself shows the share of the total.
            auto* bar = new ui::ProgressBar(this);
            bar->setTextVisible(false);
            bar->setRange(0, 100);
            bar->setValue(static_cast<int>(as_share && total
                ? static_cast<double>(row.second) / static_cast<double>(total) * 100.0
                : static_cast<double>(row.second) / static_cast<double>(maximum) * 100.0));
            line->addWidget(bar, 1);
        }
        auto* value = new QLabel(fmt::bytes(row.second), this);
        value->setObjectName("monoLabel");
        line->addWidget(value);
        auto* percent = new QLabel(
            QStringLiteral("%1%").arg(total ? qRound(static_cast<double>(row.second)
                                                    / static_cast<double>(total) * 100.0)
                                            : 0),
            this);
        percent->setObjectName("statsPercent");
        line->addWidget(percent);
        layout->addLayout(line);
    }
}

void DownloadStatsPage::rebuild_daily_chart(const std::map<QDate, quint64>& daily,
                                            const QDate& start,
                                            const QDate& today)
{
    if (!daily_chart_layout_) return;
    ui::clear_layout(daily_chart_layout_);
    quint64 maximum = 0;
    for (const auto& item : daily) maximum = std::max(maximum, item.second);
    if (maximum == 0) {
        auto* empty = new QLabel(tr("所选周期内暂无已完成下载"), this);
        empty->setObjectName("cardInfoLabel");
        daily_chart_layout_->addWidget(empty, 1, Qt::AlignCenter);
        return;
    }

    const int days = start.daysTo(today) + 1;
    for (int i = 0; i < days; ++i) {
        const QDate date = start.addDays(i);
        const quint64 bytes = daily.count(date) ? daily.at(date) : 0;
        auto* column = new QVBoxLayout();
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(6);
        // Proportional bar: the drawing area keeps a fixed height but carries
        // no track, and a zero-value day draws nothing (prototype chart).
        constexpr int kBarAreaHeight = 124;
        auto* slot = new QWidget(this);
        slot->setObjectName("dailyBarSlot");
        slot->setFixedHeight(kBarAreaHeight);
        slot->setFixedWidth(24);
        slot->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto* slot_layout = new QVBoxLayout(slot);
        slot_layout->setContentsMargins(0, 0, 0, 0);
        slot_layout->setSpacing(0);
        slot_layout->addStretch(1);
        const int bar_height = maximum == 0 ? 0
            : qRound(static_cast<double>(bytes) / static_cast<double>(maximum)
                     * static_cast<double>(kBarAreaHeight));
        auto* bar = new DailyBar(bar_height, slot);
        bar->setObjectName("dailyBar");
        bar->setMaximumWidth(36);
        bar->setProperty("bytes", qulonglong(bytes));
        bar->setProperty("barAreaHeight", kBarAreaHeight);
        bar->setToolTip(tr("%1 · %2").arg(date.toString(Qt::ISODate), fmt::bytes(bytes)));
        bar->setVisible(bytes > 0);
        slot_layout->addWidget(bar, 0, Qt::AlignHCenter);
        column->addWidget(slot, 1, Qt::AlignHCenter | Qt::AlignBottom);
        static const QStringList kChineseWeekdays = {
            tr("周一"), tr("周二"), tr("周三"), tr("周四"),
            tr("周五"), tr("周六"), tr("周日")
        };
        auto* label = new QLabel(period_days_ == 7
            ? kChineseWeekdays.at(date.dayOfWeek() - 1)
            : date.toString(QStringLiteral("d")), this);
        label->setObjectName("cardInfoLabel");
        label->setProperty("chartDayLabel", true);
        label->setAlignment(Qt::AlignCenter);
        label->setToolTip(date.toString(Qt::ISODate));
        column->addWidget(label);
        daily_chart_layout_->addLayout(column, 1);
    }
}

void DownloadStatsPage::refresh()
{
    const QDate today = QDate::currentDate();
    const QDate start = today.addDays(-(period_days_ - 1));
    std::map<QDate, quint64> daily;
    std::map<QString, quint64> categories;
    quint64 total = 0;
    quint64 bt = 0;
    quint64 direct = 0;
    quint64 other_protocol = 0;
    for (const auto& task : tasks_) {
        if (task.status != falcon::TaskStatus::Completed || !task.completed_at) continue;
        const QDate date = QDateTime::fromSecsSinceEpoch(
            static_cast<qint64>(*task.completed_at)).date();
        if (date < start || date > today) continue;
        const quint64 bytes = task.total_bytes;
        total += bytes;
        if (is_bt_url(task.url)) bt += bytes;
        else if (is_http_or_ftp_url(task.url)) direct += bytes;
        else other_protocol += bytes;
        const QString file = QFileInfo(QString::fromStdString(task.output_path)).fileName();
        categories[category_for(QFileInfo(file).suffix())] += bytes;
        daily[date] += bytes;
    }
    if (total_value_) total_value_->setText(fmt::bytes(total));
    if (bt_value_) bt_value_->setText(fmt::bytes(bt));
    if (direct_value_) direct_value_->setText(fmt::bytes(direct));

    rebuild_daily_chart(daily, start, today);
    rebuild_list(protocol_layout_, {
        qMakePair(tr("BT 协议"), bt),
        qMakePair(tr("HTTP / FTP"), direct),
        qMakePair(tr("其他协议"), other_protocol)},
        tr("所选周期内暂无已完成下载"), /*as_share=*/true, /*show_bar=*/true);
    // Categories are a fixed four-item list (video/software/document/other) in plain
    // three columns; empty ones still show 0 B / 0%.
    std::vector<QPair<QString, quint64>> category_rows{
        qMakePair(QStringLiteral("影视"), categories.count(QStringLiteral("影视"))
                                             ? categories.at(QStringLiteral("影视")) : 0),
        qMakePair(QStringLiteral("软件"), categories.count(QStringLiteral("软件"))
                                             ? categories.at(QStringLiteral("软件")) : 0),
        qMakePair(QStringLiteral("文档"), categories.count(QStringLiteral("文档"))
                                             ? categories.at(QStringLiteral("文档")) : 0),
        qMakePair(QStringLiteral("其他"), categories.count(QStringLiteral("其他"))
                                             ? categories.at(QStringLiteral("其他")) : 0)};
    rebuild_list(category_layout_, category_rows, tr("暂无可统计的已完成任务"),
                 /*as_share=*/true, /*show_bar=*/false);
}

} // namespace falcon::desktop
