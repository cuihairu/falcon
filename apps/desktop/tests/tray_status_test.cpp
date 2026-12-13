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

#include <QColor>
#include <QImage>
#include <QPixmap>
#include <QString>
#include <QVector>
#include <gtest/gtest.h>

#include <rpc/aria2_snapshots.hpp>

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
              QColor::fromString(QStringLiteral("#3b82f6")));
    EXPECT_EQ(tray_badge_color(TrayActivity::Paused),
              QColor::fromString(QStringLiteral("#f59e0b")));
    EXPECT_EQ(tray_badge_color(TrayActivity::Completed),
              QColor::fromString(QStringLiteral("#22c55e")));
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
        {TrayActivity::Downloading, QColor::fromString(QStringLiteral("#3b82f6"))},
        {TrayActivity::Paused, QColor::fromString(QStringLiteral("#f59e0b"))},
        {TrayActivity::Completed, QColor::fromString(QStringLiteral("#22c55e"))},
    };
    for (const auto& item : cases) {
        const QIcon icon = tray_icon(item.activity, 64);
        ASSERT_FALSE(icon.isNull());
        const QImage image = icon.pixmap(64, 64).toImage().convertToFormat(
            QImage::Format_ARGB32);
        // 徽标直径 0.41*64 ≈ 26px，扣除白色环/字形后面积仍应有百像素级
        EXPECT_GT(pixels_near(image, item.color, 30), 80)
            << "activity=" << static_cast<int>(item.activity);
    }
}

TEST(TrayIconTest, IdleIconCarriesNoBadgeColor)
{
    const QImage image = tray_icon(TrayActivity::Idle, 64)
                             .pixmap(64, 64)
                             .toImage()
                             .convertToFormat(QImage::Format_ARGB32);
    EXPECT_LT(pixels_near(image, QColor::fromString(QStringLiteral("#3b82f6")), 30), 10);
    EXPECT_LT(pixels_near(image, QColor::fromString(QStringLiteral("#f59e0b")), 30), 10);
    EXPECT_LT(pixels_near(image, QColor::fromString(QStringLiteral("#22c55e")), 30), 10);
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

}  // namespace
}  // namespace falcon::desktop
