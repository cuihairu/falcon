/**
 * @file tray_status_test.cpp
 * @brief 托盘四态派生与徽标渲染回归（todo UI-TRAY-001）
 *
 * 钉住契约：
 * - 状态派生优先级：活动(排队/取信息/下载) > 暂停 > 完成 > 空闲
 * - 徽标配色（蓝/琥珀/绿，空闲无徽标）逐值钉住
 * - 四态图标 offscreen 可渲染、两两互异、徽标色确实出现在画布上
 * - tooltip 带状态标签与活动/暂停计数
 *
 * 与 download_page_test.cpp 同一 main（QApplication offscreen 回落）。
 */

#include "widgets/tray_status.hpp"
#include "widgets/tray_menu.hpp"

#include <QAction>
#include <QColor>
#include <QImage>
#include <QLabel>
#include <QMenu>
#include <QPixmap>
#include <QString>
#include <QVector>
#include <gtest/gtest.h>

#include <rpc/rpc_snapshots.hpp>

namespace falcon::desktop {
namespace {

using falcon::daemon::rpc::TaskSnapshot;

TaskSnapshot make_snap(falcon::TaskStatus status)
{
    TaskSnapshot snap;
    snap.id = 1;
    snap.status = status;
    return snap;
}

TEST(TrayActivityTest, EmptyListIsIdle)
{
    EXPECT_EQ(tray_activity({}), TrayActivity::Idle);
}

TEST(TrayActivityTest, ActiveTaskWinsOverPausedAndCompleted)
{
    const std::vector<TaskSnapshot> tasks{
        make_snap(falcon::TaskStatus::Paused),
        make_snap(falcon::TaskStatus::Completed),
        make_snap(falcon::TaskStatus::Downloading),
    };
    EXPECT_EQ(tray_activity(tasks), TrayActivity::Downloading);
}

TEST(TrayActivityTest, QueuedAndPreparingCountAsActive)
{
    EXPECT_EQ(tray_activity({make_snap(falcon::TaskStatus::Pending)}),
              TrayActivity::Downloading);
    EXPECT_EQ(tray_activity({make_snap(falcon::TaskStatus::Preparing)}),
              TrayActivity::Downloading);
}

TEST(TrayActivityTest, PausedWhenNothingActive)
{
    const std::vector<TaskSnapshot> tasks{
        make_snap(falcon::TaskStatus::Completed),
        make_snap(falcon::TaskStatus::Paused),
    };
    EXPECT_EQ(tray_activity(tasks), TrayActivity::Paused);
}

TEST(TrayActivityTest, CompletedWhenNoActiveAndNoPaused)
{
    const std::vector<TaskSnapshot> tasks{
        make_snap(falcon::TaskStatus::Failed),
        make_snap(falcon::TaskStatus::Completed),
    };
    EXPECT_EQ(tray_activity(tasks), TrayActivity::Completed);
}

TEST(TrayActivityTest, FailedAndCancelledOnlyIsIdle)
{
    const std::vector<TaskSnapshot> tasks{
        make_snap(falcon::TaskStatus::Failed),
        make_snap(falcon::TaskStatus::Cancelled),
    };
    EXPECT_EQ(tray_activity(tasks), TrayActivity::Idle);
}

TEST(TrayBadgeTest, BadgeColorsPinned)
{
    EXPECT_FALSE(tray_badge_color(TrayActivity::Idle).isValid());
    EXPECT_EQ(tray_badge_color(TrayActivity::Downloading),
              QColor::fromString(QStringLiteral("#1463d6")));
    EXPECT_EQ(tray_badge_color(TrayActivity::Paused),
              QColor::fromString(QStringLiteral("#f5ad29")));
    EXPECT_EQ(tray_badge_color(TrayActivity::Completed),
              QColor::fromString(QStringLiteral("#098448")));
}

/// 徽标色像素计数：渲染产物中确实出现该状态色（欧氏距离阈值容忍 AA 边缘）
int pixels_near(const QImage& image, const QColor& target, int threshold)
{
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            const QRgb rgb = image.pixel(x, y);
            const int dr = qRed(rgb) - target.red();
            const int dg = qGreen(rgb) - target.green();
            const int db = qBlue(rgb) - target.blue();
            if (dr * dr + dg * dg + db * db <= threshold * threshold) {
                ++count;
            }
        }
    }
    return count;
}

TEST(TrayIconTest, IconsRenderAndBadgeColorAppears)
{
    const struct {
        TrayActivity activity;
        QColor color;
    } cases[] = {
        {TrayActivity::Downloading, QColor::fromString(QStringLiteral("#1463d6"))},
        {TrayActivity::Paused, QColor::fromString(QStringLiteral("#f5ad29"))},
        {TrayActivity::Completed, QColor::fromString(QStringLiteral("#098448"))},
    };
    for (const auto& item : cases) {
        const QIcon icon = tray_icon(item.activity, 64);
        ASSERT_FALSE(icon.isNull());
        const QImage image = icon.pixmap(64, 64).toImage().convertToFormat(
            QImage::Format_ARGB32);
        // 内嵌徽标直径 18/32*64 = 36px，扣除白环/字形后仍应有数百像素
        EXPECT_GT(pixels_near(image, item.color, 30), 120)
            << "activity=" << static_cast<int>(item.activity);
    }
}

TEST(TrayIconTest, InsetBadgeNeverClipsAtTraySizes)
{
    const QColor blue = QColor::fromString(QStringLiteral("#1463d6"));
    for (int size : {16, 20, 24, 32}) {
        const QImage image = tray_icon(TrayActivity::Downloading, size)
                                 .pixmap(size, size)
                                 .toImage()
                                 .convertToFormat(QImage::Format_ARGB32);
        ASSERT_EQ(image.width(), size);
        ASSERT_EQ(image.height(), size);
        EXPECT_EQ(image.pixelColor(size - 1, size - 1).alpha(), 0)
            << "右下角不应被斜出徽标覆盖, size=" << size;
        int badge_pixels = 0;
        int clipped_badge_pixels = 0;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                if (pixels_near(image.copy(x, y, 1, 1), blue, 30) > 0) {
                    ++badge_pixels;
                    // 徽标底色不能贴到最右或最下边一列（白环位于 [31/32, 1.0]）
                    if (x == size - 1 || y == size - 1) ++clipped_badge_pixels;
                }
            }
        }
        EXPECT_GT(badge_pixels, 3) << "徽标必须可见, size=" << size;
        EXPECT_EQ(clipped_badge_pixels, 0) << "徽标不得被画布裁切, size=" << size;
    }
}

TEST(TrayIconTest, IdleIconCarriesNoBadgeColor)
{
    const QImage image = tray_icon(TrayActivity::Idle, 64)
                             .pixmap(64, 64)
                             .toImage()
                             .convertToFormat(QImage::Format_ARGB32);
    EXPECT_LT(pixels_near(image, QColor::fromString(QStringLiteral("#1463d6")), 30), 10);
    EXPECT_LT(pixels_near(image, QColor::fromString(QStringLiteral("#f5ad29")), 30), 10);
    EXPECT_LT(pixels_near(image, QColor::fromString(QStringLiteral("#098448")), 30), 10);
}

TEST(TrayIconTest, IdleIconUsesFalconAppLogo)
{
    const QImage image = tray_icon(TrayActivity::Idle, 64)
                             .pixmap(64, 64)
                             .toImage()
                             .convertToFormat(QImage::Format_ARGB32);
    ASSERT_FALSE(image.isNull());
    // The application mark has a dark background. The old F tile was
    // transparent outside its small canvas and used a salmon background.
    EXPECT_EQ(image.pixelColor(32, 4), QColor::fromString(QStringLiteral("#171018")));
}

TEST(TrayIconTest, FourStatesPairwiseDistinctAtTraySize)
{
    const QVector<TrayActivity> states{
        TrayActivity::Idle, TrayActivity::Downloading, TrayActivity::Paused,
        TrayActivity::Completed};
    QVector<QImage> images;
    for (const TrayActivity activity : states) {
        images.push_back(tray_icon(activity, 128)
                             .pixmap(16, 16)
                             .toImage()
                             .convertToFormat(QImage::Format_ARGB32));
        EXPECT_FALSE(images.back().isNull());
    }
    for (int i = 0; i < images.size(); ++i) {
        for (int j = i + 1; j < images.size(); ++j) {
            EXPECT_NE(images[i], images[j])
                << "states " << i << " and " << j << " rendered identically";
        }
    }
}

TEST(TrayTooltipTest, TooltipCarriesStateLabelAndCounts)
{
    EXPECT_TRUE(tray_tooltip_text({}).contains(QStringLiteral("空闲")));

    const std::vector<TaskSnapshot> downloading{
        make_snap(falcon::TaskStatus::Downloading),
        make_snap(falcon::TaskStatus::Preparing),
    };
    const QString downloading_tip = tray_tooltip_text(downloading, 1536u * 1024u);
    EXPECT_TRUE(downloading_tip.contains(QStringLiteral("下载中")));
    EXPECT_TRUE(downloading_tip.contains(QStringLiteral("2 个任务")));
    EXPECT_TRUE(downloading_tip.contains(QStringLiteral("1.5 MB/s")));

    const std::vector<TaskSnapshot> paused{
        make_snap(falcon::TaskStatus::Paused),
        make_snap(falcon::TaskStatus::Paused),
        make_snap(falcon::TaskStatus::Paused),
    };
    const QString paused_tip = tray_tooltip_text(paused);
    EXPECT_TRUE(paused_tip.contains(QStringLiteral("已暂停")));
    EXPECT_TRUE(paused_tip.contains(QStringLiteral("3 个暂停")));

    EXPECT_TRUE(tray_tooltip_text({make_snap(falcon::TaskStatus::Completed)})
                    .contains(QStringLiteral("有完成")));
}

TEST(TrayStatusSummaryTest, MenuSummaryMatchesPrototypeFourStates)
{
    EXPECT_EQ(tray_status_summary({}), QStringLiteral("空闲 · 暂无下载任务"));
    const std::vector<TaskSnapshot> downloading{
        make_snap(falcon::TaskStatus::Downloading),
        make_snap(falcon::TaskStatus::Pending),
    };
    const auto active_summary = tray_status_summary(downloading, 23878u * 1024u);
    EXPECT_TRUE(active_summary.startsWith(QStringLiteral("2 个任务下载中 · ")))
        << active_summary.toStdString();
    EXPECT_TRUE(active_summary.contains(QStringLiteral("MB/s")));
    EXPECT_EQ(tray_status_summary({make_snap(falcon::TaskStatus::Paused),
                                   make_snap(falcon::TaskStatus::Paused)}, 4096u),
              QStringLiteral("2 个任务已暂停"));
    EXPECT_EQ(tray_status_summary({make_snap(falcon::TaskStatus::Completed),
                                   make_snap(falcon::TaskStatus::Completed)}, 4096u),
              QStringLiteral("2 个任务已完成"));
}

TEST(TrayMenuPreviewTest, SummaryAndPauseResumeActionsSyncWithState)
{
    std::vector<TaskSnapshot> tasks{make_snap(falcon::TaskStatus::Downloading),
                                    make_snap(falcon::TaskStatus::Downloading)};
    std::uint64_t speed = 23878u * 1024u;
    TrayMenuHooks hooks;
    hooks.summary = [&]() { return tray_status_summary(tasks, speed); };
    hooks.task_action_counts = [&]() {
        int active = 0;
        int paused = 0;
        for (const auto& snap : tasks) {
            if (snap.status == falcon::TaskStatus::Downloading ||
                snap.status == falcon::TaskStatus::Preparing) ++active;
            else if (snap.status == falcon::TaskStatus::Paused) ++paused;
        }
        return qMakePair(active, paused);
    };
    QMenu menu;
    build_tray_menu(&menu, hooks, true, true);
    // build_tray_menu creates a child QMenu; the first trayMenu is a child of menu
    auto* tray_menu = menu.findChild<QMenu*>(QStringLiteral("trayMenu"));
    ASSERT_NE(tray_menu, nullptr);
    auto* summary = tray_menu->findChild<QLabel*>(QStringLiteral("trayMenuSummary"));
    ASSERT_NE(summary, nullptr);
    QAction* pause_all = nullptr;
    QAction* resume = nullptr;
    for (auto* action : tray_menu->actions()) {
        if (action->text().startsWith(QStringLiteral("全部暂停"))) pause_all = action;
        if (action->text().startsWith(QStringLiteral("继续已暂停任务"))) resume = action;
    }
    ASSERT_NE(pause_all, nullptr);
    ASSERT_NE(resume, nullptr);

    QMetaObject::invokeMethod(tray_menu, "aboutToShow", Qt::DirectConnection);
    EXPECT_TRUE(summary->text().startsWith(QStringLiteral("2 个任务下载中 · ")));
    EXPECT_TRUE(pause_all->isEnabled());
    EXPECT_FALSE(resume->isEnabled());

    tasks = {make_snap(falcon::TaskStatus::Paused),
             make_snap(falcon::TaskStatus::Paused)};
    QMetaObject::invokeMethod(tray_menu, "aboutToShow", Qt::DirectConnection);
    EXPECT_EQ(summary->text(), QStringLiteral("2 个任务已暂停"));
    EXPECT_FALSE(pause_all->isEnabled());
    EXPECT_TRUE(resume->isEnabled());
    EXPECT_TRUE(resume->text().contains(QStringLiteral("（2）")));
}

}  // namespace
}  // namespace falcon::desktop
