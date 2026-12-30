/**
 * @file tray_exit_dialog_test.cpp
 * @brief UI-UX-009 no-system-tray exit confirmation dialog tests
 */
#include <utils/tray_exit_dialog.hpp>

#include <QApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <gtest/gtest.h>

namespace falcon::desktop {
namespace {

void schedule_click(const QString& label)
{
    QTimer::singleShot(0, [label]() {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        ASSERT_NE(box, nullptr);
        EXPECT_EQ(box->objectName(), QStringLiteral("noTrayExitDialog"));
        if (box->defaultButton()) {
            EXPECT_EQ(box->defaultButton()->text(), QStringLiteral("取消"))
                << "默认按钮必须是取消，避免误触退出";
        }
        QPushButton* target = nullptr;
        const auto buttons = box->findChildren<QPushButton*>();
        for (auto* button : buttons) {
            if (button->text() == label) {
                target = button;
                break;
            }
        }
        ASSERT_NE(target, nullptr) << "未找到按钮: " << label.toStdString();
        target->click();
    });
}

TEST(TrayExitDialogTest, CancelKeepsRunning)
{
    schedule_click(QStringLiteral("取消"));
    EXPECT_EQ(confirm_exit_without_tray(nullptr), linux_tray_exit_policy::Choice::Cancel);
}

TEST(TrayExitDialogTest, MinimizeKeepsTasksRunning)
{
    schedule_click(QStringLiteral("最小化"));
    EXPECT_EQ(confirm_exit_without_tray(nullptr), linux_tray_exit_policy::Choice::Minimize);
}

TEST(TrayExitDialogTest, ExitStopsFalcon)
{
    schedule_click(QStringLiteral("退出"));
    EXPECT_EQ(confirm_exit_without_tray(nullptr), linux_tray_exit_policy::Choice::Exit);
}

} // namespace
} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
