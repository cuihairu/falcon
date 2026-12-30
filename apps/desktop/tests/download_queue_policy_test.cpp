/**
 * @file download_queue_policy_test.cpp
 * @brief UI-UX-001 download queue selection, recovery and density tests
 */

#include "pages/download_page.hpp"
#include "services/download_queue_policy.hpp"

#include <rpc/rpc_snapshots.hpp>

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QHeaderView>
#include <QPushButton>
#include <QTableWidget>
#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace falcon::desktop {
namespace {

using namespace queue_policy;

std::vector<Row> mixed_rows() {
    return {
        Row{1u, RowStatus::Downloading, "movie.2026.tar.gz", {}, false, true},
        Row{2u, RowStatus::Failed, "broken.zip", "network timeout", true, true},
        Row{3u, RowStatus::Paused, "paused.iso", {}, false, true},
        Row{4u, RowStatus::Failed, "never-started.bin", "dns error", false, true},
    };
}

TEST(DownloadQueuePolicyTest, ActionableCountsRespectSelectionAndCapability) {
    const auto rows = mixed_rows();
    EXPECT_EQ(actionable_ids(rows, {}, Action::Pause), (std::vector<std::uint64_t>{1u}));
    EXPECT_EQ(actionable_ids(rows, {}, Action::Resume), (std::vector<std::uint64_t>{3u}));
    EXPECT_EQ(actionable_ids(rows, {}, Action::Retry),
              (std::vector<std::uint64_t>{2u, 4u}));
    EXPECT_TRUE(actionable_ids(rows, {}, Action::Remove).empty());

    const std::set<std::uint64_t> selected{1u, 2u};
    EXPECT_EQ(actionable_ids(rows, selected, Action::Pause),
              (std::vector<std::uint64_t>{1u}));
    EXPECT_EQ(actionable_ids(rows, selected, Action::Retry),
              (std::vector<std::uint64_t>{2u}));
    EXPECT_TRUE(actionable_ids(rows, selected, Action::Resume).empty());

    const auto counts = action_counts(rows, selected);
    EXPECT_EQ(counts.at(Action::Pause), 1u);
    EXPECT_EQ(counts.at(Action::Resume), 0u);
    EXPECT_EQ(counts.at(Action::Retry), 1u);
    EXPECT_EQ(counts.at(Action::Remove), 2u);
    EXPECT_STREQ(action_name(Action::Retry), "retry");
}

TEST(DownloadQueuePolicyTest, FilterChangesPruneOutOfScopeSelection) {
    const std::set<std::uint64_t> selected{1u, 2u, 99u};
    const auto pruned = prune_selection(selected, mixed_rows());
    EXPECT_EQ(pruned, (std::set<std::uint64_t>{1u, 2u}));
    EXPECT_TRUE(prune_selection({99u}, mixed_rows()).empty());
}

TEST(DownloadQueuePolicyTest, ResumeHintRequiresCheckpointEvidence) {
    EXPECT_EQ(failure_summary("network timeout", true), "network timeout · 可从断点继续");
    EXPECT_EQ(failure_summary("network timeout", false), "network timeout · 可重新下载");
    EXPECT_TRUE(failure_summary("", true).empty());
}

TEST(DownloadQueuePolicyTest, CompactLabelPreservesMultiPartSuffix) {
    const std::string long_name = "a-very-long-archive-name-that-exceeds-the-narrow-column-2026.tar.gz";
    const auto compact = compact_label(long_name, Density::Compact, 28u);
    EXPECT_LT(compact.size(), long_name.size());
    EXPECT_NE(compact.find(".tar.gz"), std::string::npos);
    EXPECT_NE(compact.find("a-very"), std::string::npos);
    EXPECT_EQ(compact_label(long_name, Density::Comfortable, 28u), long_name);
    EXPECT_EQ(compact_label("short.zip", Density::Compact, 28u), "short.zip");
    EXPECT_TRUE(prefer_compact_layout(760, Density::Comfortable));
    EXPECT_FALSE(prefer_compact_layout(1120, Density::Comfortable));
    EXPECT_TRUE(prefer_compact_layout(1120, Density::Compact));
}

falcon::daemon::rpc::TaskSnapshot make_snapshot(falcon::TaskId id,
                                                falcon::TaskStatus status,
                                                const std::string& filename,
                                                const std::string& error = {},
                                                std::uint64_t downloaded = 0u)
{
    falcon::daemon::rpc::TaskSnapshot snap;
    snap.id = id;
    snap.status = status;
    snap.url = "https://example.invalid/" + filename;
    snap.output_path = "/tmp/" + filename;
    snap.total_bytes = 10000u;
    snap.downloaded_bytes = downloaded;
    snap.error_message = error;
    return snap;
}

QPushButton* batch_button(DownloadPage& page, int action) {
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->property("action").isValid() &&
            button->property("action").toInt() == action) {
            return button;
        }
    }
    return nullptr;
}

TEST(DownloadQueuePolicyTest, DownloadPageCountsAndDensityAndFailureHint) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    DownloadPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();
    page.set_display_style(TaskDisplayStyle::Table);
    page.set_view_mode(DownloadViewMode::Downloading);
    page.update_tasks({
        make_snapshot(1u, falcon::TaskStatus::Downloading, "active.zip"),
        make_snapshot(2u, falcon::TaskStatus::Failed, "failed.tar.gz",
                      "network timeout", 4096u),
    });

    auto* pause = batch_button(page, 0);
    auto* resume = batch_button(page, 1);
    auto* retry = batch_button(page, 2);
    ASSERT_NE(pause, nullptr);
    ASSERT_NE(resume, nullptr);
    ASSERT_NE(retry, nullptr);
    EXPECT_FALSE(pause->isHidden());
    EXPECT_EQ(pause->text().right(1), QStringLiteral("1"));
    EXPECT_TRUE(resume->isHidden());
    EXPECT_FALSE(retry->isHidden());
    EXPECT_EQ(retry->text().right(1), QStringLiteral("1"));

    auto* table = page.findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->rowCount(), 2);
    auto* failed_item = [&]() -> QTableWidgetItem* {
        for (int row = 0; row < table->rowCount(); ++row) {
            auto* item = table->item(row, 0);
            if (item && item->text().contains(QStringLiteral("failed.tar.gz"))) return item;
        }
        return nullptr;
    }();
    ASSERT_NE(failed_item, nullptr);
    EXPECT_TRUE(failed_item->text().contains(QStringLiteral("可从断点继续")));
    EXPECT_TRUE(failed_item->toolTip().contains(QStringLiteral("https://")));

    // Selecting only the downloading task zeroes the retry button count.
    failed_item->setCheckState(Qt::Checked);
    EXPECT_EQ(retry->text().right(1), QStringLiteral("1"));
    for (int row = 0; row < table->rowCount(); ++row) {
        auto* item = table->item(row, 0);
        if (item && item->text().contains(QStringLiteral("active.zip"))) {
            item->setCheckState(Qt::Checked);
        }
    }
    EXPECT_EQ(pause->text().right(1), QStringLiteral("1"));
    EXPECT_FALSE(retry->isHidden());
    EXPECT_EQ(retry->text().right(1), QStringLiteral("1"));

    table->setMinimumWidth(1000);
    QApplication::processEvents();
    auto* density = page.findChild<QPushButton*>("downloadDensityButton");
    ASSERT_NE(density, nullptr);
    density->click();
    EXPECT_EQ(page.row_density(), Density::Compact);
    EXPECT_LT(table->rowHeight(0), 56);
    density->click();
    EXPECT_EQ(page.row_density(), Density::Comfortable);
    EXPECT_EQ(table->rowHeight(0), 56);
}

TEST(DownloadQueuePolicyTest, GridSharesSelectionAndFailureExplanation) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    DownloadPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();
    page.set_display_style(TaskDisplayStyle::Grid);
    page.update_tasks({
        make_snapshot(1u, falcon::TaskStatus::Downloading, "active.zip"),
        make_snapshot(2u, falcon::TaskStatus::Failed, "resume.tar.gz",
                      "network timeout", 2048u),
    });
    QApplication::processEvents();

    QWidget* failed_card = nullptr;
    for (auto* card : page.findChildren<QWidget*>("taskCard")) {
        if (card->property("taskId").toULongLong() == 2u) {
            failed_card = card;
            break;
        }
    }
    ASSERT_NE(failed_card, nullptr);
    auto* name_label = failed_card->findChild<QWidget*>("cardFileName");
    ASSERT_NE(name_label, nullptr);
    EXPECT_TRUE(name_label->toolTip().contains(QStringLiteral("可从断点继续")));
    auto* badge = failed_card->findChild<QWidget*>("cardStatusBadge");
    ASSERT_NE(badge, nullptr);
    EXPECT_TRUE(badge->toolTip().contains(QStringLiteral("可从断点继续")));

    auto* check = failed_card->findChild<QCheckBox*>();
    ASSERT_NE(check, nullptr);
    check->click();
    QApplication::processEvents();
    auto* table = page.findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    for (int row = 0; row < table->rowCount(); ++row) {
        if (auto* item = table->item(row, 0);
            item && item->text().contains(QStringLiteral("resume.tar.gz"))) {
            EXPECT_EQ(item->checkState(), Qt::Checked);
        }
    }
    EXPECT_EQ(batch_button(page, 2)->text().right(1), QStringLiteral("1"));
}

TEST(DownloadQueuePolicyTest, FilterPrunesOutOfScopeSelectionAndUpdatesBatchCounts) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    DownloadPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();
    page.set_display_style(TaskDisplayStyle::Table);
    page.update_tasks({
        make_snapshot(1u, falcon::TaskStatus::Downloading, "active.zip"),
        make_snapshot(2u, falcon::TaskStatus::Failed, "broken.iso", "dns error"),
    });
    auto* table = page.findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    for (int row = 0; row < table->rowCount(); ++row) {
        if (auto* item = table->item(row, 0)) item->setCheckState(Qt::Checked);
    }
    EXPECT_EQ(batch_button(page, 0)->text().right(1), QStringLiteral("1"));
    EXPECT_EQ(batch_button(page, 2)->text().right(1), QStringLiteral("1"));

    // 切到「失败」筛选：可见集合只剩 2 号，1 号的勾选必须被裁剪。
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->text().startsWith(QStringLiteral("失败"))) {
            button->click();
            break;
        }
    }
    QApplication::processEvents();
    ASSERT_EQ(table->rowCount(), 1);
    EXPECT_EQ(batch_button(page, 0)->isHidden(), true);
    EXPECT_EQ(batch_button(page, 2)->text().right(1), QStringLiteral("1"));
}

} // namespace
} // namespace falcon::desktop
