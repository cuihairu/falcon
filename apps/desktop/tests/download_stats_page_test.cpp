#include "pages/download_stats_page.hpp"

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

} // namespace
} // namespace falcon::desktop
