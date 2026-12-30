/**
 * @file tray_exit_dialog.cpp
 * @brief UI-UX-009 no-system-tray exit confirmation implementation
 */

#include "tray_exit_dialog.hpp"

#include <QMessageBox>
#include <QPushButton>
#include <QString>

namespace falcon::desktop {

linux_tray_exit_policy::Choice confirm_exit_without_tray(QWidget* parent)
{
    const auto prompt = linux_tray_exit_policy::make_prompt();
    QMessageBox box(QMessageBox::Question,
                    QString::fromStdString(prompt.title),
                    QString::fromStdString(prompt.body),
                    QMessageBox::NoButton, parent);
    box.setObjectName(QStringLiteral("noTrayExitDialog"));
    auto* cancel = box.addButton(QString::fromStdString(prompt.cancel_label),
                                 QMessageBox::RejectRole);
    auto* minimize = box.addButton(QString::fromStdString(prompt.minimize_label),
                                   QMessageBox::ActionRole);
    auto* exit = box.addButton(QString::fromStdString(prompt.exit_label),
                               QMessageBox::AcceptRole);
    box.setDefaultButton(cancel);
    box.exec();
    if (box.clickedButton() == minimize) return linux_tray_exit_policy::Choice::Minimize;
    if (box.clickedButton() == exit) return linux_tray_exit_policy::Choice::Exit;
    (void)cancel;
    return linux_tray_exit_policy::Choice::Cancel;
}

} // namespace falcon::desktop
