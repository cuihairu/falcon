#include "widgets/ui_components.hpp"
/**
 * @file trash_page.cpp
 * @brief Trash page implementation
 * @author Falcon Team
 * @date 2026-09-28
 */

#include "trash_page.hpp"

#include "utils/icon_utils.hpp"
#include "utils/elevation.hpp"

#include <QDateTime>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QHeaderView>
#include <QSettings>
#include <QVBoxLayout>

namespace falcon::desktop {

TrashPage::TrashPage(QWidget* parent)
    : QWidget(parent)
{
    setup_ui();
}

void TrashPage::setup_ui()
{
    auto* main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(24, 22, 24, 24);
    main_layout->setSpacing(14);

    main_layout->addWidget(create_page_hero());

    // Trash entries table.
    table_ = new QTableWidget(this);
    table_->setObjectName("taskTable");
    table_->setColumnCount(5);
    table_->setHorizontalHeaderLabels({
        tr("标题"),  // Prototype ui-next column label (previously "文件名")
        tr("大小"),
        tr("删除时间"),
        tr("剩余"),
        tr("操作")
    });
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(false);
    table_->setShowGrid(false);
    table_->verticalHeader()->setDefaultSectionSize(48);
    new ui::TableCorners(table_);
    table_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    table_->horizontalHeader()->setStretchLastSection(false);
    table_->verticalHeader()->setVisible(false);
    table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table_->setColumnWidth(1, 90);
    table_->setColumnWidth(2, 145);
    table_->setColumnWidth(3, 90);
    table_->setColumnWidth(4, 170);
    // The prototype's .table-wrap hugs its rows instead of stretching to the
    // bottom of the page. Keep the table content-sized and push any extra
    // vertical space below the rounded border so no blank rows appear under
    // the last entry.
    table_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    main_layout->addWidget(table_, 0);
    bottom_spacer_ = new QSpacerItem(1, 1, QSizePolicy::Minimum,
                                     QSizePolicy::Expanding);
    main_layout->addItem(bottom_spacer_);

    // Empty state.
    empty_state_ = new QWidget(this);
    empty_state_->setObjectName("summaryCard");
    elevation::apply(empty_state_, elevation::Level::Popover);
    auto* empty_layout = new QVBoxLayout(empty_state_);
    empty_layout->setContentsMargins(20, 28, 20, 28);
    empty_layout->setSpacing(8);
    empty_layout->setAlignment(Qt::AlignCenter);
    // Use an accent-soft icon tile without an action button.
    empty_icon_ = new QLabel(empty_state_);
    empty_icon_->setObjectName("emptyStateGlyph");
    empty_icon_->setFixedSize(54, 54);
    empty_icon_->setAlignment(Qt::AlignCenter);
    refresh_empty_icon();
    empty_layout->addWidget(empty_icon_, 0, Qt::AlignHCenter);
    auto* empty_title = new QLabel(tr("回收站是空的"), empty_state_);
    empty_title->setObjectName("emptyStateTitle");
    empty_title->setAlignment(Qt::AlignCenter);
    empty_layout->addWidget(empty_title);
    auto* empty_body = new QLabel(
        tr("删除的任务会先放在这里，保留天数过后自动清理。"), empty_state_);
    empty_body->setObjectName("emptyStateBody");
    empty_body->setAlignment(Qt::AlignCenter);
    empty_body->setWordWrap(true);
    empty_layout->addWidget(empty_body);
    // The empty state is the primary content area when there are no entries.
    // Let it absorb the available height instead of splitting it evenly with
    // the compact page hero.
    main_layout->addWidget(empty_state_, 1);
    main_layout->addStretch(0);
    empty_state_->setVisible(false);
}

QWidget* TrashPage::create_page_hero()
{
    auto* hero = new QWidget(this);
    hero->setObjectName("trashPageHeader");
    // This page hero contains only a title, one line of help text, and an
    // action. Keeping it compact leaves the bulk of the page for the table or
    // empty-state content below.
    hero->setFixedHeight(36);

    auto* layout = new QHBoxLayout(hero);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    auto* text_layout = new QVBoxLayout();
    text_layout->setSpacing(0);

    auto* title = new QLabel(tr("回收站"), hero);
    title->setObjectName("pageTitle");
    text_layout->addWidget(title);

    hero_description_ = new QLabel(hero);
    hero_description_->setObjectName("heroDescription");
    hero_description_->setWordWrap(true);
    text_layout->addWidget(hero_description_);
    hero_description_->hide();
    update_hero_description();
    layout->addLayout(text_layout);

    count_label_ = new QLabel(hero);
    count_label_->setObjectName("cardInfoLabel");
    layout->addWidget(count_label_);
    layout->addStretch();

    clear_button_ = new QPushButton(tr("清空回收站"), hero);
    // Match the prototype's .btn.sm.danger (card surface, outline, danger text)
    // instead of a neutral tool button.
    clear_button_->setObjectName("trashClearButton");
    clear_button_->setCursor(Qt::PointingHandCursor);
    clear_button_->setEnabled(false);
    connect(clear_button_, &QPushButton::clicked, this, [this]() {
        // UIP-078: permanent delete / clear cannot be undone; confirm (default No) before emitting signals
        if (entries_.empty()) return;
        const QString prompt = tr("确定要清空回收站吗？共 %1 项。此操作无法还原。").arg(entries_.size());
        if (confirm_permanent(prompt)) emit clear_requested();
    });
    layout->addWidget(clear_button_);

    return hero;
}

void TrashPage::set_confirm_action_for_test(std::function<bool(const QString& prompt)> handler)
{
    confirm_action_handler_ = std::move(handler);
}

bool TrashPage::confirm_permanent(const QString& prompt)
{
    if (confirm_action_handler_) {
        return confirm_action_handler_(prompt);
    }
    return QMessageBox::warning(this, tr("确认永久删除"), prompt,
                                QMessageBox::Yes | QMessageBox::No,
                                QMessageBox::No) == QMessageBox::Yes;
}

void TrashPage::set_entries(const std::vector<TrashEntry>& entries)
{
    entries_ = entries;
    rebuild_table();
    update_hero_description();
}

void TrashPage::update_hero_description()
{
    // The prototype says deleted tasks are kept for 7 days; the retention period
    // is configurable (same setting as remaining_text), so derive the text from
    // the actual value instead of hardcoding 7.
    QSettings settings(QStringLiteral("FalconTeam"), QStringLiteral("Falcon"));
    const int days = settings.value(
                         QStringLiteral("desktop/trash_retention_days"), 7).toInt();
    if (days <= 0) {
        hero_description_->setText(tr("删除的任务持续保留，直至手动清空。"));
    } else {
        hero_description_->setText(
            tr("删除的任务保留 %1 天，到期后自动清理。").arg(days));
    }
}

void TrashPage::rebuild_table()
{
    table_->setRowCount(0);
    for (const auto& entry : entries_) {
        const int row = table_->rowCount();
        table_->insertRow(row);
        auto* filename_item = new QTableWidgetItem(
            QString::fromStdString(entry.file_name));
        // Prototype .tbl .fname uses font-weight 600, matching the download table.
        auto name_font = filename_item->font();
        name_font.setWeight(QFont::DemiBold);
        filename_item->setFont(name_font);
        filename_item->setToolTip(
            tr("状态：%1\n原始位置：%2")
                .arg(status_text(entry), QString::fromStdString(entry.output_path)));
        table_->setItem(row, 0, filename_item);
        table_->setItem(row, 1, new QTableWidgetItem(
            entry.total_bytes > 0 ? format_bytes(entry.total_bytes) : QStringLiteral("-")));
        table_->setItem(row, 2, new QTableWidgetItem(
            format_deleted_at(entry.deleted_at)));
        table_->setItem(row, 3, new QTableWidgetItem(remaining_text(entry.deleted_at)));

        auto* op_widget = new QWidget(table_);
        auto* op_layout = new QHBoxLayout(op_widget);
        op_layout->setContentsMargins(5, 2, 5, 2);
        op_layout->setSpacing(5);

        auto* restore_btn = new QPushButton(tr("还原"), op_widget);
        restore_btn->setObjectName("trashRestoreButton");
        restore_btn->setCursor(Qt::PointingHandCursor);
        restore_btn->setProperty("entryId", qulonglong{entry.id});
        op_layout->addWidget(restore_btn);

        auto* purge_btn = new QPushButton(tr("永久删除"), op_widget);
        purge_btn->setObjectName("trashPurgeButton");
        purge_btn->setCursor(Qt::PointingHandCursor);
        purge_btn->setProperty("entryId", qulonglong{entry.id});
        op_layout->addWidget(purge_btn);
        op_layout->addStretch();
        table_->setCellWidget(row, 4, op_widget);

        // Row indices can change after rebuilding, so resolve entries by ID.
        connect(restore_btn, &QPushButton::clicked, this, [this, restore_btn] {
            emit restore_requested(restore_btn->property("entryId").toULongLong());
        });
        connect(purge_btn, &QPushButton::clicked, this, [this, purge_btn] {
            const auto id = purge_btn->property("entryId").toULongLong();
            QString name;
            for (const auto& entry : entries_) {
                if (entry.id == id) { name = QString::fromStdString(entry.file_name); break; }
            }
            const QString prompt = name.isEmpty()
                ? tr("确定要永久删除该任务吗？此操作无法还原。")
                : tr("确定要永久删除「%1」吗？此操作无法还原。").arg(name);
            if (confirm_permanent(prompt)) emit purge_requested(id);
        });
    }

    const bool empty = entries_.empty();
    table_->setVisible(!empty);
    empty_state_->setVisible(empty);
    // The empty state owns the remaining height, while a populated table leaves
    // the remaining space below its border as page-level whitespace.
    bottom_spacer_->changeSize(1, 1, QSizePolicy::Minimum,
                               empty ? QSizePolicy::Minimum : QSizePolicy::Expanding);
    clear_button_->setEnabled(!empty);
    const int days = QSettings("FalconTeam", "Falcon").value("desktop/trash_retention_days", 7).toInt();
    // Diff 18 / UIP-078: hide count label on empty list
    count_label_->setVisible(!empty);
    count_label_->setText(tr("%1 项 · %2").arg(entries_.size()).arg(
        days > 0 ? tr("保留 %1 天").arg(days) : tr("手动清理")));
}

void TrashPage::refresh_empty_icon()
{
    // QLabel stores a rendered snapshot; refresh it after a theme change.
    if (empty_icon_ != nullptr) {
        empty_icon_->setPixmap(
            icons::themed(icons::Id::Trash, icons::ColorRole::Accent).pixmap(26, 26));
    }
}

bool TrashPage::event(QEvent* event)
{
    // Application stylesheet changes emit StyleChange; refresh the pixmap here.
    if (event->type() == QEvent::StyleChange) {
        refresh_empty_icon();
    }
    return QWidget::event(event);
}

QString TrashPage::format_bytes(std::uint64_t bytes)
{
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit = 0;
    double size = static_cast<double>(bytes);
    while (size >= 1024.0 && unit < 4) {
        size /= 1024.0;
        ++unit;
    }
    if (unit == 0) {
        return QString::number(bytes) + " B";
    }
    return QString("%1 %2").arg(size, 0, 'f', 1).arg(units[unit]);
}

QString TrashPage::format_deleted_at(std::int64_t epoch_seconds)
{
    if (epoch_seconds <= 0) {
        return QStringLiteral("-");
    }
    return QDateTime::fromSecsSinceEpoch(epoch_seconds)
        .toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

QString TrashPage::remaining_text(std::int64_t epoch_seconds)
{
    // Use the same retention setting as the settings page; the default is 7 days.
    // A value of 0 disables automatic cleanup and is displayed as "Never".
    // Keep the desktop settings group prefix consistent with MainWindow::save_settings.
    QSettings settings(QStringLiteral("FalconTeam"), QStringLiteral("Falcon"));
    const int days = settings.value(
                         QStringLiteral("desktop/trash_retention_days"), 7).toInt();
    if (days <= 0) {
        return QStringLiteral("不清理");
    }
    if (epoch_seconds <= 0) {
        return QStringLiteral("—");
    }
    const qint64 elapsed = QDateTime::currentSecsSinceEpoch() - epoch_seconds;
    const qint64 left = static_cast<qint64>(days) * 24 * 3600 - elapsed;
    if (left <= 0) {
        return QStringLiteral("即将清理");
    }
    const qint64 left_days = left / (24 * 3600) + (left % (24 * 3600) > 0 ? 1 : 0);
    return QString::number(left_days) + QStringLiteral(" 天");
}

QString TrashPage::status_text(const TrashEntry& entry)
{
    if (entry.status == "completed") {
        return entry.file_in_trash ? tr("已下载完成") : tr("已完成（文件不在了）");
    }
    if (entry.status == "failed") {
        return tr("下载失败");
    }
    return tr("已取消");
}

} // namespace falcon::desktop
