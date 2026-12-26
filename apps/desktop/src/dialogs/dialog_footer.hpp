#pragma once

#include <QDialog>
#include <QHBoxLayout>
#include <QPushButton>

namespace falcon::desktop::proto {
/** 弹层统一底部按钮行 */
inline QWidget* dialog_footer(QDialog* dlg, const QList<QPushButton*>& buttons)
{
    auto* row = new QWidget(dlg);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 8, 0, 0);
    layout->addStretch(1);
    for (auto* b : buttons) {
        layout->addWidget(b);
    }
    return row;
}

} // namespace falcon::desktop::proto
