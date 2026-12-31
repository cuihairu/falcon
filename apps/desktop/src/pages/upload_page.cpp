#include "upload_page.hpp"

#include "utils/format_utils.hpp"
#include "utils/icon_utils.hpp"
#include "widgets/ui_components.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QVBoxLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHeaderView>
#include <QMenu>
#include <QProgressBar>
#include <QMap>
#include <QStyle>
#include <QMessageBox>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QToolButton>
#include <QUrl>
#include <algorithm>

namespace falcon::desktop {
namespace {
using Snapshot = UploadPage::Snapshot;

enum State { All, Sending, Waiting, Paused, Failed };

State state(const Snapshot& t)
{
    if (t.status == falcon::TaskStatus::Failed) return Failed;
    if (t.status == falcon::TaskStatus::Paused) return Paused;
    return t.upload_active ? Sending : Waiting;
}

QString protocol(const Snapshot& t)
{
    const auto scheme = QUrl(QString::fromStdString(t.url)).scheme();
    if (scheme == "p2sp") return QStringLiteral("P2SP");
    if (scheme == "magnet" || scheme == "bt" || t.seed_total_size ||
        t.seeding_active || !t.seed_stop_reason.empty()) return QStringLiteral("BT");
    return scheme.isEmpty() ? QStringLiteral("P2P") : scheme.toUpper();
}

QString filename(const Snapshot& t)
{
    const auto name = QFileInfo(QString::fromStdString(t.output_path)).fileName();
    if (!name.isEmpty()) return name;
    const auto remote = QUrl(QString::fromStdString(t.url)).fileName();
    return remote.isEmpty() ? QObject::tr("任务 %1").arg(t.id) : remote;
}

QString reason(const Snapshot& t)
{
    if (t.seed_stop_reason == "limit_reached") return QObject::tr("达到做种目标");
    if (t.seed_stop_reason == "manual") return QObject::tr("手动停止");
    return t.seed_stop_reason.empty() ? QObject::tr("已结束") : QString::fromStdString(t.seed_stop_reason);
}

QString limit_text(int kb)
{
    return kb > 0 ? fmt::speed(static_cast<quint64>(kb) * 1024) : QObject::tr("不限速");
}
} // namespace

bool UploadPage::is_upload(const Snapshot& t)
{
    return t.upload_active || t.seeding_active ||
        ((t.status == falcon::TaskStatus::Paused || t.status == falcon::TaskStatus::Failed) &&
         t.seed_uploaded_bytes > 0 && t.seed_stop_reason.empty());
}

bool UploadPage::is_history(const Snapshot& t)
{
    return !is_upload(t) && (!t.seed_stop_reason.empty() ||
        (t.status == falcon::TaskStatus::Completed && t.seed_uploaded_bytes > 0));
}

UploadPage::UploadPage(bool history, QWidget* parent)
    : QWidget(parent), history_(history)
{
    // Restore persisted stop times so finished rows keep their end time
    // across restarts (UIP-067).
    const auto saved_stops =
        QSettings().value(QStringLiteral("desktop/uploadStopTimes")).toMap();
    for (auto it = saved_stops.cbegin(); it != saved_stops.cend(); ++it) {
        observed_stops_.insert(static_cast<falcon::TaskId>(it.key().toULongLong()),
                               it.value().toString());
    }
    setProperty("route", history ? "upload-history" : "uploading");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 22, 24, 24);
    layout->setSpacing(14);
    auto* header = ui::page_header(history ? tr("上传历史") : tr("上传任务"), this);
    auto* analysis = ui::button(tr("上传分析"), this);
    connect(analysis, &QPushButton::clicked, this, &UploadPage::show_analysis);
    header->addWidget(analysis);
    if (!history) {
        limit_ = ui::button({}, this);
        connect(limit_, &QPushButton::clicked, this, &UploadPage::limit_requested);
        header->addWidget(limit_);
        set_limit(0);
    }
    layout->addLayout(header);
    labels_ = history ? QStringList{tr("全部"), "BT", "P2SP"}
                      : QStringList{tr("全部"), tr("正在上传"), tr("等待连接"), tr("已暂停"), tr("失败")};
    filter_bar_ = new QWidget(this);
    filter_bar_->setObjectName("uploadFilterBar");
    auto* bar_layout = new QVBoxLayout(filter_bar_);
    bar_layout->setContentsMargins(0, 0, 0, 0);
    bar_layout->setSpacing(8);
    layout->addWidget(filter_bar_);
    auto* filters = new QHBoxLayout;
    tabs_ = new QButtonGroup(this);
    filters->addWidget(ui::tabs(tabs_, labels_, this, history));
    connect(tabs_, &QButtonGroup::idClicked, this, &UploadPage::refresh);
    filters->addStretch();
    bar_layout->addLayout(filters);
    if (!history) {
        filters = new QHBoxLayout;
        filters->setSpacing(8);
        bar_layout->addLayout(filters);
        filters->addWidget(ui::label(tr("类型"), this));
        kind_ = new QComboBox(this);
        kind_->setObjectName("workspaceCombo");
        kind_->addItems({tr("全部类型"), tr("下载时上传"), tr("完成后做种")});
        connect(kind_, &QComboBox::currentIndexChanged, this, &UploadPage::refresh);
        filters->addWidget(kind_);
        filters->addWidget(ui::label(tr("协议"), this));
        protocol_ = new QComboBox(this);
        protocol_->setObjectName("workspaceCombo");
        protocol_->addItems({tr("全部协议"), "BT", "P2SP"});
        connect(protocol_, &QComboBox::currentIndexChanged, this, &UploadPage::refresh);
        filters->addWidget(protocol_);
        clear_ = ui::button(tr("清除筛选"), this, "quietAction");
        clear_->setObjectName("uploadClearFilters");
        connect(clear_, &QPushButton::clicked, this, [this] { reset_filters(); });
        filters->addWidget(clear_);
        filters->addStretch();
    } else {
        clear_ = ui::button(tr("清除筛选"), this, "quietAction");
        clear_->setObjectName("uploadClearFilters");
        connect(clear_, &QPushButton::clicked, this, [this] { reset_filters(); });
    }
    query_ = ui::search_field(tr("搜索资源名称"), this);
    query_->setFixedWidth(190);
    connect(query_, &QLineEdit::textChanged, this, &UploadPage::refresh);
    filters->addWidget(query_);

    table_ = new QTableWidget(0, history ? 6 : 8, this);
    table_->setObjectName("taskTable");
    new ui::TableCorners(table_);
    table_->setShowGrid(false);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setWordWrap(false);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(history ? 65 : 69);
    table_->horizontalHeader()->setDefaultAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    table_->horizontalHeader()->setHighlightSections(false);
    table_->horizontalHeader()->setMinimumSectionSize(64);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->setHorizontalHeaderLabels(history
        ? QStringList{tr("资源名称"), tr("方式"), tr("已上传"), tr("持续时间"), tr("结束时间"), tr("结束原因")}
        // non-history physical 8 columns: first 6 for normal mode, columns 6/7 for seeding ratio and seed duration (mutually exclusive visibility)
        : QStringList{tr("资源名称"), tr("上传速度"), tr("已上传"), tr("连接数"), tr("状态"), tr("操作"),
                      tr("分享率·目标"), tr("做种时长")});
    const QList<int> widths = history ? QList<int>{76, 96, 126, 136, 135}
                                      : QList<int>{126, 88, 72, 96, 156};
    for (int i = 0; i < widths.size(); ++i) table_->setColumnWidth(i + 1, widths[i]);
    if (!history) {
        table_->setColumnWidth(6, 140);
        table_->setColumnWidth(7, 100);
    }
    connect(table_, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (const auto* task = find_task(table_->item(row, 0)->data(Qt::UserRole).toULongLong())) {
            const auto copy = *task;
            emit details_requested(copy);
        }
    });
    layout->addWidget(table_, 1);
    // UI-UX-008: separate an empty queue from a filter with no matches; a blank
    // upload queue offers direct access to seed candidates and upload history
    empty_ = new QWidget(this);
    empty_->setObjectName("uploadEmptyState");
    auto* empty_layout = new QVBoxLayout(empty_);
    empty_layout->setAlignment(Qt::AlignCenter);
    empty_layout->setSpacing(10);
    empty_glyph_ = new QLabel(empty_);
    empty_glyph_->setObjectName("uploadEmptyGlyph");
    empty_glyph_->setFixedSize(54, 54);
    empty_glyph_->setAlignment(Qt::AlignCenter);
    empty_glyph_->setPixmap(
        icons::themed(icons::Id::Upload, icons::ColorRole::Accent).pixmap(26, 26));
    empty_layout->addWidget(empty_glyph_, 0, Qt::AlignHCenter);
    empty_title_ = ui::label({}, empty_, "workspaceStrong");
    empty_title_->setObjectName("uploadEmptyTitle");
    empty_title_->setAlignment(Qt::AlignCenter);
    empty_detail_ = ui::label({}, empty_, "workspaceMeta");
    empty_detail_->setObjectName("uploadEmptyDetail");
    empty_detail_->setAlignment(Qt::AlignCenter);
    empty_detail_->setWordWrap(true);
    auto* empty_actions = new QHBoxLayout;
    empty_actions->setAlignment(Qt::AlignCenter);
    empty_primary_ = ui::button({}, empty_, "primaryButton");
    empty_primary_->setObjectName("uploadEmptyPrimary");
    empty_primary_->setIcon(
        icons::themed(icons::Id::Upload, icons::ColorRole::AccentText));
    empty_primary_->setIconSize(QSize(14, 14));
    empty_secondary_ = ui::button({}, empty_, "quietAction");
    empty_secondary_->setObjectName("uploadEmptySecondary");
    empty_secondary_->setIcon(icons::themed(icons::Id::History, icons::ColorRole::Text));
    empty_secondary_->setIconSize(QSize(14, 14));
    empty_actions->addWidget(empty_primary_);
    empty_actions->addWidget(empty_secondary_);
    empty_layout->addWidget(empty_title_);
    empty_layout->addWidget(empty_detail_);
    empty_layout->addLayout(empty_actions);
    empty_->setMinimumHeight(188);
    empty_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    layout->addWidget(empty_, 1);
    connect(empty_primary_, &QPushButton::clicked,
            this, &UploadPage::on_empty_primary_clicked);
    connect(empty_secondary_, &QPushButton::clicked, this, [this] {
        if (history_) emit show_uploads_requested();
        else emit show_history_requested();
    });
    layout->addStretch(0);
    refresh();
}

void UploadPage::set_seed_candidates(const std::vector<Snapshot>& all_tasks)
{
    seed_candidates_ = all_tasks;
}

void UploadPage::set_seed_ratio_target(double target)
{
    setProperty("seed_ratio_target", qMax(0.01, target));
    refresh();
}

void UploadPage::apply_column_layout()
{
    if (history_ || !table_) return;
    // UIP-066: select seeding mode (kind index 2) for the 6 seeding columns, otherwise normal 6 columns;
    // fixed data mapping on physical columns; switch visible columns and order via setColumnHidden + moveSection
    const bool seed_mode = kind_ && kind_->currentIndex() == 2;
    const QList<int> desired = seed_mode ? QList<int>{0, 6, 7, 1, 3, 5}
                                        : QList<int>{0, 1, 2, 3, 4, 5};
    auto* header = table_->horizontalHeader();
    for (int col = 0; col < table_->columnCount(); ++col) {
        table_->setColumnHidden(col, !desired.contains(col));
    }
    int pos = 0;
    for (const int col : desired) {
        const int from = header->visualIndex(col);
        if (from != pos) header->moveSection(from, pos);
        ++pos;
    }
}

void UploadPage::set_limit(int kb_per_second)
{
    limit_kb_ = kb_per_second;
    if (limit_) limit_->setText(tr("全局限速 · %1").arg(limit_text(limit_kb_)));
    if (isVisible()) refresh();
}

void UploadPage::set_tasks(const std::vector<Snapshot>& tasks)
{
    auto previous = std::move(tasks_);
    tasks_.clear();
    for (const auto& task : tasks) {
        if (!is_upload(task) && !is_history(task)) continue;
        tasks_.push_back(task);
        if (!history_) continue;
        const auto it = std::find_if(previous.begin(), previous.end(), [&](const auto& old) {
            return task.id == old.id && task.url == old.url;
        });
        // Only a task that is uploading right now clears its recorded stop
        // time; entries restored from settings have no `previous` row yet.
        if (is_upload(task)) {
            if (observed_stops_.remove(task.id) > 0) persist_stop_times();
        } else if (it != previous.end() && is_upload(*it) && is_history(task)) {
            observed_stops_[task.id] = QDateTime::currentDateTime().toString("MM-dd HH:mm");
            persist_stop_times();
        }
    }
    if (isVisible()) refresh();
}

void UploadPage::persist_stop_times()
{
    // Keep only ids still present in the history set so the stored map cannot
    // grow without bound.
    QVariantMap out;
    for (const auto& task : tasks_) {
        if (!is_history(task)) continue;
        if (observed_stops_.contains(task.id))
            out.insert(QString::number(task.id), observed_stops_.value(task.id));
    }
    QSettings().setValue(QStringLiteral("desktop/uploadStopTimes"), out);
}

void UploadPage::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    refresh();
}

void UploadPage::reset_filters(bool seeds_only, bool active_only)
{
    tabs_->button(active_only && !history_ ? Sending : All)->setChecked(true);
    if (kind_) {
        const QSignalBlocker hold_kind(kind_), hold_protocol(protocol_);
        kind_->setCurrentIndex(seeds_only ? 2 : 0);
        protocol_->setCurrentIndex(0);
    }
    const QSignalBlocker hold_query(query_);
    query_->clear();
    refresh();
}

const UploadPage::Snapshot* UploadPage::find_task(falcon::TaskId id) const
{
    for (const auto& task : tasks_) if (task.id == id) return &task;
    return nullptr;
}

void UploadPage::refresh()
{
    apply_column_layout();
    const auto filter = tabs_->checkedId();
    const auto search = query_->text().trimmed();
    int counts[5]{};
    int row = 0;
    for (const auto& task : tasks_) {
        if (history_ != is_history(task) || !filename(task).contains(search, Qt::CaseInsensitive)) continue;
        if (history_) {
            if (filter != All && protocol(task) != labels_.at(filter)) continue;
        } else {
            if (kind_->currentIndex() && kind_->currentIndex() != (task.seeding_active ? 2 : 1)) continue;
            if (protocol_->currentIndex() && protocol_->currentText() != protocol(task)) continue;
            ++counts[All];
            ++counts[state(task)];
            if (filter != All && state(task) != filter) continue;
        }
        if (row >= table_->rowCount()) table_->insertRow(row);
        auto* key = table_->item(row, 0);
        const bool replace = !key || key->data(Qt::UserRole).toULongLong() != task.id ||
                             key->data(Qt::UserRole + 1).toString() != filename(task) ||
                             key->data(Qt::UserRole + 2).toBool() != task.seeding_active;
        fill_row(row++, task, replace);
    }
    if (!history_) {
        for (int i = 0; i < labels_.size(); ++i)
            tabs_->button(i)->setText(labels_[i] + " " + QString::number(counts[i]));
    }
    const bool filtered = !search.isEmpty() || filter != All ||
                          (kind_ && (kind_->currentIndex() || protocol_->currentIndex()));
    if (clear_) clear_->setVisible(filtered);
    table_->setRowCount(row);
    table_->setVisible(row > 0);
    empty_->setVisible(row == 0);
    if (row == 0) {
        // QLabel caches its pixmap, so re-fetch it when the page is shown after
        // a theme switch to keep the glyph in sync with the active accent token.
        empty_glyph_->setPixmap(
            icons::themed(icons::Id::Upload, icons::ColorRole::Accent).pixmap(26, 26));
    }
    const auto empty_state = upload_empty_policy::make_state(history_, filtered);
    // Show the filter bar whenever records exist or a filter is active.
    // Only a genuinely empty, unfiltered queue hides the filters.
    filter_bar_->setVisible(row > 0 || filtered || empty_state.show_filters);
    empty_title_->setText(QString::fromStdString(empty_state.title));
    empty_detail_->setText(QString::fromStdString(empty_state.detail));
    empty_primary_->setText(QString::fromStdString(empty_state.primary_action));
    empty_primary_->setVisible(empty_state.show_primary);
    empty_secondary_->setText(QString::fromStdString(empty_state.secondary_action));
    empty_secondary_->setVisible(empty_state.show_secondary);
}

void UploadPage::on_empty_primary_clicked()
{
    if (history_) {
        emit show_uploads_requested();
        return;
    }
    const auto& source = seed_candidates_.empty() ? tasks_ : seed_candidates_;
    std::vector<const Snapshot*> candidates;
    for (const auto& task : source) {
        if (upload_empty_policy::is_bt_seed_candidate(
                task.url, task.status == falcon::TaskStatus::Completed,
                task.seed_total_size > 0u)) {
            candidates.push_back(&task);
        }
    }
    QDialog dialog(this, Qt::Dialog | Qt::WindowCloseButtonHint);
    dialog.setWindowTitle(tr("选择文件做种"));
    auto* box = new QVBoxLayout(&dialog);
    box->addWidget(ui::label(
        tr("从已完成的 BT 任务中选择文件。生产引擎在下载完成后按做种策略自动启动做种，"
           "不伪造「等待连接」状态。"), &dialog));
    auto* list = new QListWidget(&dialog);
    list->setObjectName("seedCandidateList");
    for (const auto* task : candidates) {
        auto* item = new QListWidgetItem(filename(*task), list);
        item->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(task->id));
    }
    box->addWidget(list, 1);
    auto* hint = ui::label(
        candidates.empty() ? tr("当前没有可重新做种的已完成 BT 任务。") : QString(),
        &dialog, "workspaceMeta");
    hint->setObjectName("seedCandidateHint");
    hint->setWordWrap(true);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    box->addWidget(hint);
    box->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(list, &QListWidget::itemActivated, &dialog, [this, &dialog](QListWidgetItem* item) {
        emit seed_requested(static_cast<falcon::TaskId>(item->data(Qt::UserRole).toULongLong()));
        dialog.accept();
    });
    dialog.resize(460, 260);
    dialog.exec();
}

void UploadPage::fill_row(int row, const Snapshot& t, bool new_row)
{
    if (new_row) {
        auto* key = new QTableWidgetItem;
        key->setData(Qt::UserRole, QVariant::fromValue<qulonglong>(t.id));
        key->setData(Qt::UserRole + 1, filename(t));
        key->setData(Qt::UserRole + 2, t.seeding_active);
        table_->setItem(row, 0, key);
        auto* file = new QWidget(table_);
        auto* line = new QHBoxLayout(file);
        line->setContentsMargins(2, 0, 2, 0);
        line->setSpacing(10);
        line->addWidget(ui::file_mark(QFileInfo(filename(t)).suffix(), file, 36));
        auto* names = new QVBoxLayout;
        names->setSpacing(3);
        names->setAlignment(Qt::AlignVCenter);
        auto* name = new ui::ElidedLabel(filename(t), file);
        name->setObjectName("workspaceStrong");
        names->addWidget(name);
        if (!history_) {
            const auto description = protocol(t) + " · " +
                (t.seeding_active ? tr("完成后做种") : tr("下载时上传"));
            names->addWidget(ui::label(description, file, "workspaceMeta"));
        }
        line->addLayout(names, 1);
        table_->setCellWidget(row, 0, file);
        if (!history_) {
            auto* rate = new QWidget(table_);
            auto* rate_layout = new QVBoxLayout(rate);
            rate_layout->setContentsMargins(0, 0, 0, 0);
            rate_layout->setSpacing(1);
            rate_layout->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
            rate_layout->addWidget(ui::label({}, rate, "uploadRate"));
            auto* cap = ui::button({}, rate, "uploadLimit");
            connect(cap, &QPushButton::clicked, this, &UploadPage::limit_requested);
            rate_layout->addWidget(cap);
            table_->setCellWidget(row, 1, rate);

            auto* status = new QWidget(table_);
            auto* badge = new QHBoxLayout(status);
            badge->setContentsMargins(0, 0, 0, 0);
            badge->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
            badge->addWidget(ui::label({}, status, "cardStatusBadge"));
            table_->setCellWidget(row, 4, status);

            auto* controls = new QWidget(table_);
            auto* actions = new QHBoxLayout(controls);
            actions->setContentsMargins(0, 0, 0, 0);
            actions->setSpacing(2);
            actions->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
            auto* pause = ui::button(tr("暂停"), controls, "quietAction");
            pause->setObjectName("uploadInlinePause");
            pause->setToolTip(tr("停止做种"));
            connect(pause, &QPushButton::clicked, this, [this, id = t.id] { request_stop(id); });
            pause->setVisible(t.seeding_active);
            actions->addWidget(pause);
            auto* details = ui::button(tr("详情"), controls);
            connect(details, &QPushButton::clicked, this, [this, id = t.id] {
                if (const auto* current = find_task(id)) {
                    const auto copy = *current;
                    emit details_requested(copy);
                }
            });
            actions->addWidget(details);
            auto* more = new QToolButton(controls);
            more->setObjectName("cardActionButton");
            more->setIcon(icons::themed(icons::Id::MoreHorizontal, icons::ColorRole::TextSecondary));
            more->setFixedSize(26, 26);
            more->setToolTip(tr("更多操作"));
            connect(more, &QToolButton::clicked, this, [this, id = t.id, more] {
                show_actions(id, more->mapToGlobal(more->rect().bottomLeft()));
            });
            actions->addWidget(more);
            table_->setCellWidget(row, 5, controls);

            // Seeding mode 6th column: ratio value + mini target progress bar + uploaded bytes subtitle
            auto* ratio_host = new QWidget(table_);
            auto* ratio_layout = new QVBoxLayout(ratio_host);
            ratio_layout->setContentsMargins(0, 2, 0, 2);
            ratio_layout->setSpacing(2);
            ratio_layout->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
            auto* ratio_label = ui::label({}, ratio_host, "seedRatioLabel");
            ratio_label->setObjectName(QStringLiteral("seedRatioLabel"));
            ratio_layout->addWidget(ratio_label);
            auto* ratio_bar = new QProgressBar(ratio_host);
            ratio_bar->setObjectName(QStringLiteral("seedRatioBar"));
            ratio_bar->setRange(0, 100);
            ratio_bar->setTextVisible(false);
            ratio_bar->setFixedHeight(4);
            ratio_layout->addWidget(ratio_bar);
            auto* uploaded_label = ui::label({}, ratio_host, "workspaceMeta");
            uploaded_label->setObjectName(QStringLiteral("seedUploadedMeta"));
            ratio_layout->addWidget(uploaded_label);
            table_->setCellWidget(row, 6, ratio_host);
        }
    }
    const auto set_value = [&](int column, const QString& text, const QString& hint = QString()) {
        auto* item = table_->item(row, column);
        if (!item) {
            item = new QTableWidgetItem;
            table_->setItem(row, column, item);
        }
        item->setText(text);
        item->setToolTip(hint.isEmpty() ? text : hint);
    };
    set_value(2, fmt::bytes(t.seed_uploaded_bytes));
    if (history_) {
        set_value(1, protocol(t));
        set_value(3, t.seeded_seconds > 0 ? fmt::duration(static_cast<quint64>(t.seeded_seconds)) : tr("—"));
        QString end_text = observed_stops_.value(t.id);
        QString end_hint = end_text.isEmpty() ? QString() : tr("记录的结束时间");
        if (end_text.isEmpty() && t.seeded_seconds <= 0.0 && t.completed_at.has_value()) {
            // Plain transfers have no seeding end time; completion is the end.
            end_text = QDateTime::fromSecsSinceEpoch(
                           static_cast<qint64>(*t.completed_at)).toString("MM-dd HH:mm");
            end_hint = tr("下载完成时间");
        }
        if (end_text.isEmpty()) {
            end_text = tr("—");
            end_hint = tr("引擎未提供结束时间");
        }
        set_value(4, end_text, end_hint);
        set_value(5, reason(t));
        return;
    }
    auto* rate = table_->cellWidget(row, 1);
    rate->findChild<QLabel*>("uploadRate")->setText(t.upload_active ? fmt::speed(t.upload_speed) : tr("—"));
    auto* cap = rate->findChild<QPushButton*>("uploadLimit");
    cap->setText(limit_kb_ > 0 ? tr("全局 %1").arg(limit_text(limit_kb_)) : tr("不限速"));
    cap->setToolTip(tr("调整全局上传限速"));
    set_value(3, t.num_connections ? QString::number(*t.num_connections) : tr("—"));
    if (auto* ratio_host = table_->cellWidget(row, 6)) {
        const double ratio = t.seed_downloaded_bytes > 0
            ? static_cast<double>(t.seed_uploaded_bytes) / static_cast<double>(t.seed_downloaded_bytes)
            : 0.0;
        double target = property("seed_ratio_target").isValid()
            ? property("seed_ratio_target").toDouble() : 1.0;
        if (target <= 0.0) target = 1.0;
        if (auto* rl = ratio_host->findChild<QLabel*>(QStringLiteral("seedRatioLabel"))) {
            rl->setText(QString::number(ratio, 'f', 2));
            rl->setToolTip(tr("当前分享率 %1 · 目标 %2").arg(ratio, 0, 'f', 2).arg(target, 0, 'f', 2));
        }
        if (auto* bar = ratio_host->findChild<QProgressBar*>(QStringLiteral("seedRatioBar"))) {
            bar->setProperty("ratio", ratio);
            bar->setProperty("target", target);
            bar->setValue(qBound(0, qRound(ratio / target * 100.0), 100));
        }
        if (auto* ul = ratio_host->findChild<QLabel*>(QStringLiteral("seedUploadedMeta"))) {
            ul->setText(tr("已上传 %1").arg(fmt::bytes(t.seed_uploaded_bytes)));
        }
    }
    set_value(7, fmt::duration(static_cast<quint64>(qMax(0.0, t.seeded_seconds))));
    auto* badge = table_->cellWidget(row, 4)->findChild<QLabel*>("cardStatusBadge");
    const auto current = state(t);
    badge->setText(labels_.at(current));
    const QString role = current == Sending ? "done" : current == Failed ? "failed" :
                         current == Waiting ? "running" : "warn";
    if (badge->property("taskStatus").toString() != role) {
        badge->setProperty("taskStatus", role);
        badge->style()->unpolish(badge);
        badge->style()->polish(badge);
    }
}

void UploadPage::show_actions(falcon::TaskId id, const QPoint& pos)
{
    const auto* task = find_task(id);
    if (!task) return;
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(tr("全局上传限速…"), this, &UploadPage::limit_requested);
    if (task->seeding_active)
        menu->addAction(tr("停止做种…"), this, [this, id] { request_stop(id); });
    menu->popup(pos);
}

void UploadPage::request_stop(falcon::TaskId id)
{
    const auto* task = find_task(id);
    if (!task || !task->seeding_active) return;
    const auto name = filename(*task);
    if (QMessageBox::question(this, tr("停止做种"),
        tr("停止为“%1”做种？上传连接将断开，本地文件会保留。").arg(name),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    const auto* latest = find_task(id);
    if (latest && latest->seeding_active && filename(*latest) == name) emit stop_requested(id);
}

void UploadPage::show_analysis()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("上传分析"));
    dialog.setMinimumWidth(380);
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(22, 18, 22, 18);
    layout->setSpacing(12);
    layout->addWidget(ui::label(tr("上传分析"), &dialog, "pageTitle"));
    quint64 total = 0, speed = 0;
    int sending = 0;
    QMap<QString, quint64> by_protocol;
    for (const auto& task : tasks_) {
        speed += task.upload_speed;
        if (task.upload_active) ++sending;
        total += task.seed_uploaded_bytes;
        by_protocol[protocol(task)] += task.seed_uploaded_bytes;
    }
    layout->addWidget(ui::label(tr("当前上传 %1 · %2 个任务").arg(fmt::speed(speed)).arg(sending),
                                 &dialog, "workspaceStrong"));
    layout->addWidget(ui::label(tr("现有任务累计上传 %1").arg(fmt::bytes(total)), &dialog));
    for (auto it = by_protocol.cbegin(); it != by_protocol.cend(); ++it) {
        auto* row = new QHBoxLayout;
        row->addWidget(ui::label(it.key(), &dialog));
        auto* bar = new ui::ProgressBar(&dialog);
        bar->setValue(total ? qRound(100.0 * it.value() / total) : 0);
        row->addWidget(bar, 1);
        row->addWidget(ui::label(fmt::bytes(it.value()), &dialog));
        layout->addLayout(row);
    }
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(close);
    dialog.exec();
}

} // namespace falcon::desktop
