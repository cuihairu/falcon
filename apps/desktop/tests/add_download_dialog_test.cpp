/**
 * @file add_download_dialog_test.cpp
 * @brief AddDownloadDialog geometry regression (UI-RD-002)
 *
 * 添加下载任务弹层在 720 高度级视口曾按内容自然尺寸（600x776）打开，
 * 底部“取消/开始下载”落到屏幕外且无滚动路径。本用例钉住：
 * - 弹层高度不超过屏幕可用高度（留 32px 边距）
 * - 页脚按钮完整落在弹层可见区内
 * - 内容超过可视高度时滚动区可滚动
 *
 * 自定义 main 与 page 测试同口径（QApplication + offscreen）。
 */

#include "dialogs/add_download_dialog.hpp"

#include <QApplication>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSpinBox>
#include <QToolButton>
#include <QTemporaryDir>
#include <gtest/gtest.h>

#include <algorithm>

namespace falcon::desktop {
namespace {

TEST(AddDownloadDialogTest, FitsAvailableScreenAndKeepsFooterReachable)
{
    UrlInfo info;  // 新任务入口：URL 未知，允许用户输入
    AddDownloadDialog dialog(info);
    dialog.show();
    QCoreApplication::processEvents();

    const QScreen* screen = dialog.screen();
    ASSERT_NE(screen, nullptr);
    const int max_height =
        std::max(0, screen->availableGeometry().height() - 32);
    EXPECT_LE(dialog.height(), max_height);

    auto* start = dialog.findChild<QPushButton*>("primaryButton");
    // 取消钮原型 .btn 描边中性形态(无专用 QSS 规则,落默认 QPushButton);
    // objectName 仅作测试锚点
    auto* cancel = dialog.findChild<QPushButton*>("cancelButton");
    ASSERT_NE(start, nullptr);
    ASSERT_NE(cancel, nullptr);
    EXPECT_TRUE(start->isVisible());
    EXPECT_TRUE(cancel->isVisible());

    // 按钮底边不得越过弹层底边（此前 600x776 在 720 视口被整段裁掉）
    const QPoint start_bottom =
        start->mapTo(&dialog, QPoint(0, start->height()));
    const QPoint cancel_bottom =
        cancel->mapTo(&dialog, QPoint(0, cancel->height()));
    EXPECT_LE(start_bottom.y(), dialog.height());
    EXPECT_LE(cancel_bottom.y(), dialog.height());

    auto* scroll = dialog.findChild<QScrollArea*>();
    ASSERT_NE(scroll, nullptr);
    ASSERT_NE(scroll->widget(), nullptr);
    if (scroll->widget()->sizeHint().height() > scroll->viewport()->height()) {
        EXPECT_GT(scroll->verticalScrollBar()->maximum(), 0);
    }
}

// 差异 44：原型高级组 User Agent 是纯输入框（value="Falcon/1.0"），
// 生产改回 QLineEdit，不再挂预设下拉；预填值直通 get_user_agent()
TEST(AddDownloadDialogTest, UserAgentIsPlainLineEditPrefilled)
{
    UrlInfo info;
    AddDownloadDialog dialog(info);

    EXPECT_TRUE(dialog.findChildren<QComboBox*>().isEmpty())
        << "高级组不得再出现可编辑组合框";
    QLineEdit* ua = nullptr;
    for (auto* edit : dialog.findChildren<QLineEdit*>()) {
        if (edit->text() == QStringLiteral("Falcon/1.0")) {
            ua = edit;
        }
    }
    ASSERT_NE(ua, nullptr) << "User Agent 输入框预填 Falcon/1.0";
    EXPECT_EQ(dialog.get_user_agent(), QStringLiteral("Falcon/1.0"));

    ua->setText(QStringLiteral("  custom-agent/2.0  "));
    EXPECT_EQ(dialog.get_user_agent(), QStringLiteral("custom-agent/2.0"));

    dialog.set_request_user_agent(QStringLiteral(" "));
    EXPECT_EQ(dialog.get_user_agent(), QStringLiteral("custom-agent/2.0"))
        << "空串不得清掉已有值";
}

TEST(AddDownloadDialogTest, AdvancedOptionsStartCollapsedAndCanBeExpanded)
{
    UrlInfo info;
    AddDownloadDialog dialog(info);

    QWidget* options = dialog.findChild<QWidget*>(QStringLiteral("advancedOptions"));
    ASSERT_NE(options, nullptr);
    auto* toggle = options->findChild<QToolButton*>();
    ASSERT_NE(toggle, nullptr);
    EXPECT_EQ(toggle->text(), QStringLiteral("高级选项"));
    EXPECT_FALSE(toggle->isChecked());

    auto* fields = options->findChild<QWidget*>(QStringLiteral("advancedOptionsFields"));
    ASSERT_NE(fields, nullptr);
    EXPECT_TRUE(fields->isHidden());

    toggle->setChecked(true);
    EXPECT_FALSE(fields->isHidden());
}

TEST(AddDownloadDialogTest, CollapsedAdvancedToggleShowsChangedCount)
{
    UrlInfo info;
    AddDownloadDialog dialog(info);
    auto* options = dialog.findChild<QWidget*>(QStringLiteral("advancedOptions"));
    ASSERT_NE(options, nullptr);
    auto* toggle = options->findChild<QToolButton*>();
    ASSERT_NE(toggle, nullptr);
    EXPECT_EQ(toggle->text(), QStringLiteral("高级选项"));

    auto* fields = options->findChild<QWidget*>(QStringLiteral("advancedOptionsFields"));
    ASSERT_NE(fields, nullptr);
    auto* connections = fields->findChild<QSpinBox*>();
    ASSERT_NE(connections, nullptr);
    connections->setValue(8);
    EXPECT_EQ(toggle->text(), QStringLiteral("高级选项 · 已改 1 项"));

    auto* referrer = fields->findChild<QLineEdit*>();
    ASSERT_NE(referrer, nullptr);
    for (auto* edit : fields->findChildren<QLineEdit*>()) {
        if (edit->placeholderText().startsWith(QStringLiteral("https://"))) {
            referrer = edit;
            break;
        }
    }
    referrer->setText(QStringLiteral("https://example.com/"));
    EXPECT_EQ(toggle->text(), QStringLiteral("高级选项 · 已改 2 项"));

    // 收起后仍保留改动计数
    toggle->setChecked(false);
    EXPECT_TRUE(fields->isHidden());
    EXPECT_EQ(toggle->text(), QStringLiteral("高级选项 · 已改 2 项"));
}

}  // namespace
}  // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QTemporaryDir config;
    if (!config.isValid()) return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config.path());
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-add-dialog-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
