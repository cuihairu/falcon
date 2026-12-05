/**
 * @file task_table_widget.cpp
 * @brief 支持行拖拽排序的任务表格实现
 * @author Falcon Team
 * @date 2026-09-30
 */

#include "task_table_widget.hpp"

#include "utils/status_style.hpp"

#include <QApplication>
#include <QBrush>
#include <QDropEvent>
#include <QEvent>
#include <QFontMetrics>
#include <QPainter>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QVariant>

#include <algorithm>

namespace falcon::desktop {

namespace {

// 状态列徽标绘制器（UI-ELEVATION-001）：表格项绕过 QSS，胶囊软底用
// painter 画（语义色读 semantic 快照，主题切换经 StyleChange 重涂）。
// 不用 setCellWidget——本表支持 InternalMove 行拖拽，cell widget 不随
// 行移动。软底色 = semantic::status_soft_color（与网格卡 {{*_soft}}
// QSS 徽标同源 token），idle 走中性 track 底。
class TableStatusBadgeDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        const QVariant status = index.data(semantic::kStatusDataRole);
        if (!status.isValid()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        const auto st = semantic::status_from_variant(status);
        const QColor fg = semantic::status_color(st);
        const QColor bg = semantic::status_soft_color(st);
        const QString text = index.data(Qt::DisplayRole).toString();

        QStyleOptionViewItem item(option);
        initStyleOption(&item, index);
        item.text.clear();
        const QStyle* style = option.widget ? option.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &item, painter, option.widget);

        painter->save();
        painter->setClipRect(option.rect);
        painter->setRenderHint(QPainter::Antialiasing);
        QFont font = option.font;
        font.setPixelSize(11);
        font.setWeight(QFont::DemiBold);
        const QFontMetrics fm(font);
        const int pill_height = fm.height() + 4;
        const int pill_width = std::min(option.rect.width() - 12, fm.horizontalAdvance(text) + 14);
        const QRect pill(option.rect.x() + 12, option.rect.center().y() - pill_height / 2,
                         pill_width, pill_height);
        painter->setPen(Qt::NoPen);
        painter->setBrush(bg);
        painter->drawRoundedRect(pill, 9, 9);
        painter->setPen(fg);
        painter->setFont(font);
        painter->drawText(pill, Qt::AlignCenter, fm.elidedText(text, Qt::ElideRight, pill_width - 8));
        painter->restore();
    }
};

} // namespace

TaskTableWidget::TaskTableWidget(QWidget* parent)
    : QTableWidget(parent)
{
    // 状态列徽标绘制器；列 4 = DownloadPage::kColStatus 的布局契约
    // （下载中/已完成两视图表头切换均保持状态列在 4）。
    setItemDelegateForColumn(4, new TableStatusBadgeDelegate(this));
    // 行拖拽排序配置（选中行整体拖动，显示落点指示线）
    setDragEnabled(true);
    setAcceptDrops(true);
    setDragDropMode(QAbstractItemView::InternalMove);
    setDragDropOverwriteMode(false);
    setDefaultDropAction(Qt::MoveAction);
    setDropIndicatorShown(true);
}

bool TaskTableWidget::event(QEvent* event)
{
    // App-wide stylesheet application (theme/family switch) reaches every
    // widget as StyleChange; table item foreground colors bypass QSS, so
    // re-apply them from the synced semantic tokens here.
    if (event->type() == QEvent::StyleChange) {
        refresh_status_colors();
    }
    return QTableWidget::event(event);
}

void TaskTableWidget::refresh_status_colors()
{
    for (int row = 0; row < rowCount(); ++row) {
        for (int column = 0; column < columnCount(); ++column) {
            auto* item = this->item(row, column);
            if (item == nullptr) {
                continue;
            }
            const QVariant status = item->data(semantic::kStatusDataRole);
            if (!status.isValid()) {
                continue;
            }
            item->setData(Qt::ForegroundRole,
                          QBrush(semantic::status_color(
                              semantic::status_from_variant(status))));
        }
    }
}

void TaskTableWidget::startDrag(Qt::DropActions actions)
{
    // QDrag::exec() 同步阻塞到拖放结束——以此括起整个会话，
    // 落定(dropEvent)/取消/拖出窗外全部收敛到这里的 false
    emit dragSessionChanged(true);
    QTableWidget::startDrag(actions);
    emit dragSessionChanged(false);
}

void TaskTableWidget::dropEvent(QDropEvent* event)
{
    if (event->source() != this) {
        QTableWidget::dropEvent(event);  // 外部来源（目前不存在）走基类
        return;
    }

    const int from_row = currentRow();
    int to_row = rowAt(event->position().y());
    if (to_row < 0) {
        // 落在末行下方的空白区 → 移到末尾
        to_row = rowCount() - 1;
    }
    to_row = qBound(0, to_row, rowCount() - 1);

    event->setDropAction(Qt::MoveAction);
    event->accept();
    // 不调基类：QTableWidget 的 InternalMove drop 是单元格粘贴语义，
    // 整行换位由 DownloadPage 依 reorderRequested 完成
    if (from_row >= 0 && from_row != to_row && rowCount() > 0) {
        emit reorderRequested(from_row, to_row);
    }
}

} // namespace falcon::desktop
