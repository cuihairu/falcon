#include "pages/download_stats_page.hpp"

#include <QApplication>
#include <QButtonGroup>
#include <QDateTime>
#include <QLabel>
#include <QPushButton>
#include <gtest/gtest.h>

namespace falcon::desktop {
namespace {

/// Summary value label by its statsValue property (objectName is summaryValue).
QLabel* stats_value(DownloadStatsPage& page, const QString& id)
{
    for (auto* label : page.findChildren<QLabel*>(QStringLiteral("summaryValue"))) {
        if (label->property("statsValue").toString() == id) return label;
    }
    return nullptr;
}

TEST(DownloadStatsPageTest, PeriodFiltersCompletedTaskBytesAndProtocolTotals)
{
    DownloadStatsPage page;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    falcon::daemon::rpc::TaskSnapshot recent_bt;
    recent_bt.status = falcon::TaskStatus::Completed;
    recent_bt.url = "magnet:?xt=urn:btih:sample";
    recent_bt.output_path = "C:/Downloads/movie.mp4";
    recent_bt.total_bytes = 2048;
    recent_bt.completed_at = static_cast<std::uint64_t>(now);

    falcon::daemon::rpc::TaskSnapshot older_http;
    older_http.status = falcon::TaskStatus::Completed;
    older_http.url = "https://example.test/report.pdf";
    older_http.output_path = "C:/Downloads/report.pdf";
    older_http.total_bytes = 3072;
    older_http.completed_at = static_cast<std::uint64_t>(now - 10 * 86400);

    falcon::daemon::rpc::TaskSnapshot unfinished;
    unfinished.status = falcon::TaskStatus::Downloading;
    unfinished.url = "https://example.test/live.zip";
    unfinished.total_bytes = 9000;
    unfinished.completed_at = static_cast<std::uint64_t>(now);

    page.set_tasks({recent_bt, older_http, unfinished});
    auto* total_label = stats_value(page, QStringLiteral("totalValue"));
    ASSERT_NE(total_label, nullptr);
    EXPECT_EQ(total_label->objectName(), QStringLiteral("summaryValue"))
        << "保留 #summaryValue 才能命中 20px/600 规则";
    EXPECT_EQ(stats_value(page, QStringLiteral("totalValue"))->text(),
              QStringLiteral("2.0 KB"));
    EXPECT_EQ(stats_value(page, QStringLiteral("btValue"))->text(),
              QStringLiteral("2.0 KB"));
    EXPECT_EQ(stats_value(page, QStringLiteral("directValue"))->text(),
              QStringLiteral("0 B"));

    auto* group = page.findChild<QButtonGroup*>();
    ASSERT_NE(group, nullptr);
    ASSERT_NE(group->button(30), nullptr);
    group->button(30)->click();
    EXPECT_EQ(stats_value(page, QStringLiteral("totalValue"))->text(),
              QStringLiteral("5.0 KB"));
    EXPECT_EQ(stats_value(page, QStringLiteral("directValue"))->text(),
              QStringLiteral("3.0 KB"));
}

// UIP-080: proportional daily bars, no bar/track for zero days, max fills the plot area.
TEST(DownloadStatsPageTest, DailyChartBarsAreProportionalWithoutTrack)
{
    DownloadStatsPage page;
    page.resize(900, 600);
    page.show();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    auto make = [&](qint64 seconds_ago, quint64 bytes) {
        falcon::daemon::rpc::TaskSnapshot task;
        task.status = falcon::TaskStatus::Completed;
        task.url = "https://example.test/a.bin";
        task.output_path = "C:/Downloads/a.bin";
        task.total_bytes = bytes;
        task.completed_at = static_cast<std::uint64_t>(now - seconds_ago);
        return task;
    };
    // Today has the maximum; yesterday has zero bytes.
    page.set_tasks({make(60, 4096)});
    QApplication::processEvents();

    const auto bars = page.findChildren<QWidget*>(QStringLiteral("dailyBar"));
    ASSERT_GE(bars.size(), 2);
    int max_height = 0;
    int zero_height = -1;
    for (auto* bar : bars) {
        const auto bytes = bar->property("bytes").toULongLong();
        if (bytes == 0) zero_height = bar->height();
        max_height = std::max(max_height, bar->height());
    }
    EXPECT_EQ(zero_height, 0) << "0 值日不应画柱";
    EXPECT_EQ(max_height, 124) << "最大值日柱高应接近绘图区上限";
    // Pixel check: data bars paint accent pixels, the zero day paints none.
    bool saw_painted = false;
    for (auto* bar : bars) {
        const QImage image = bar->grab().toImage();
        int painted = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                if (qAlpha(image.pixel(x, y)) != 0) ++painted;
            }
        }
        if (bar->property("bytes").toULongLong() == 0) {
            EXPECT_EQ(painted, 0) << "0 值日不应有任何柱像素";
        } else if (painted > 0) {
            saw_painted = true;
        }
    }
    EXPECT_TRUE(saw_painted) << "有数据日应画出柱";
}

// UIP-081: source share bars with percentage column; four fixed categories in three columns.
TEST(DownloadStatsPageTest, SourceSharePercentAndFixedCategories)
{
    DownloadStatsPage page;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    falcon::daemon::rpc::TaskSnapshot bt;
    bt.status = falcon::TaskStatus::Completed;
    bt.url = "magnet:?xt=urn:btih:sample";
    bt.output_path = "C:/Downloads/movie.mp4";
    bt.total_bytes = 2048;
    bt.completed_at = static_cast<std::uint64_t>(now);
    falcon::daemon::rpc::TaskSnapshot http;
    http.status = falcon::TaskStatus::Completed;
    http.url = "https://example.test/setup.exe";
    http.output_path = "C:/Downloads/setup.exe";
    http.total_bytes = 2048;
    http.completed_at = static_cast<std::uint64_t>(now);
    page.set_tasks({bt, http});
    QApplication::processEvents();

    int half_labels = 0;
    for (auto* label : page.findChildren<QLabel*>(QStringLiteral("statsPercent"))) {
        if (label->text() == QStringLiteral("50%")) ++half_labels;
    }
    EXPECT_GE(half_labels, 2) << "两条来源各占 50%";

    QStringList names;
    for (auto* label : page.findChildren<QLabel*>(QStringLiteral("statsRowName")))
        names << label->text();
    for (const auto& expected : {QStringLiteral("影视"), QStringLiteral("软件"),
                                 QStringLiteral("文档"), QStringLiteral("其他")}) {
        EXPECT_TRUE(names.contains(expected)) << expected.toStdString();
    }
}

TEST(DownloadStatsPageTest, SevenDayChartUsesChineseWeekdayLabels)
{
    DownloadStatsPage page;
    page.resize(900, 600);
    page.show();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    falcon::daemon::rpc::TaskSnapshot task;
    task.status = falcon::TaskStatus::Completed;
    task.url = "https://example.test/a.bin";
    task.output_path = "C:/Downloads/a.bin";
    task.total_bytes = 4096;
    task.completed_at = static_cast<std::uint64_t>(now);
    page.set_tasks({task});
    QApplication::processEvents();

    const QStringList weekdays = {QStringLiteral("周一"), QStringLiteral("周二"),
                                  QStringLiteral("周三"), QStringLiteral("周四"),
                                  QStringLiteral("周五"), QStringLiteral("周六"),
                                  QStringLiteral("周日")};
    QStringList labels;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->property("chartDayLabel").toBool()) labels << label->text();
    }
    ASSERT_EQ(labels.size(), 7);
    for (const auto& label : labels) {
        EXPECT_TRUE(weekdays.contains(label)) << label.toStdString();
        EXPECT_FALSE(label.contains(QLatin1Char(' '))) << label.toStdString();
    }
}

} // namespace
} // namespace falcon::desktop
