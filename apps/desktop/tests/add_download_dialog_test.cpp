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
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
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

}  // namespace
}  // namespace falcon::desktop