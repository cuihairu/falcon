/**
 * @file trash_page_test.cpp
 * @brief Trash page widget regression tests against the ui-next recycle screen
 *
 * Pins the prototype contract:
 *  - First column header matches the prototype label, 5 columns total;
 *  - First column item weight is DemiBold (prototype .tbl .fname font-weight 600);
 *  - Header clear button uses .btn.sm.danger (#trashClearButton: card surface,
 *    outline, danger text), not a neutral tool button; disabled when empty;
 *  - Header description is derived from the configurable retention days;
 *  - Row restore/purge buttons carry entryId and emit the matching signals.
 */

#include <gtest/gtest.h>

#include <QApplication>
#include <QFont>
#include <QHeaderView>
#include <QLabel>
#include <QSettings>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QPushButton>
#include <QWidget>

#include <memory>

#include "pages/trash_page.hpp"

namespace {

/// Minimal entry matching the record written by MainWindow's delete path.
falcon::TrashEntry make_entry(std::uint64_t id, const char* name,
                              std::int64_t deleted_at)
{
    falcon::TrashEntry e;
    e.id = id;
    e.url = "https://example.com/file.zip";
    e.output_path = std::string("/home/user/Downloads/") + name;
    e.file_name = name;
    e.total_bytes = 340u * 1024u * 1024u;
    e.status = "completed";
    e.file_in_trash = false;
    e.deleted_at = deleted_at;
    return e;
}

} // namespace

namespace falcon::desktop {

class TrashPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        page_ = std::make_unique<TrashPage>();
        page_->show();
        QApplication::processEvents();
    }

    void TearDown() override
    {
        page_.reset();
        // Remove the retention key written by tests to avoid cross-case pollution.
        QSettings settings(QStringLiteral("FalconTeam"), QStringLiteral("Falcon"));
        settings.remove(QStringLiteral("desktop/trash_retention_days"));
    }

    std::unique_ptr<TrashPage> page_;
};

// Diff 14: first column header follows the prototype label.
TEST_F(TrashPageTest, FirstColumnHeaderFollowsPrototype)
{
    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->columnCount(), 5);
    EXPECT_EQ(table->horizontalHeaderItem(0)->text(), QStringLiteral("标题"));
    EXPECT_EQ(table->horizontalHeaderItem(1)->text(), QStringLiteral("大小"));
    EXPECT_EQ(table->horizontalHeaderItem(2)->text(), QStringLiteral("删除时间"));
    EXPECT_EQ(table->horizontalHeaderItem(3)->text(), QStringLiteral("剩余"));
    EXPECT_EQ(table->horizontalHeaderItem(4)->text(), QStringLiteral("操作"));
}

// Prototype .tbl .fname uses font-weight 600; match the download table's DemiBold.
TEST_F(TrashPageTest, FilenameItemIsDemiBold)
{
    page_->set_entries({make_entry(1, "old-build-v0.9.7.dmg", 0)});
    QApplication::processEvents();
    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    auto* item = table->item(0, 0);
    ASSERT_NE(item, nullptr);
    EXPECT_EQ(item->font().weight(), QFont::DemiBold);
}

// Diff 15: header clear button uses .btn.sm.danger; disabled when empty.
TEST_F(TrashPageTest, ClearButtonUsesDangerButtonForm)
{
    auto* clear = page_->findChild<QPushButton*>(
        QStringLiteral("trashClearButton"));
    ASSERT_NE(clear, nullptr);
    EXPECT_EQ(clear->text(), QStringLiteral("清空回收站"));
    EXPECT_FALSE(clear->isEnabled()) << "空回收站应禁用清空按钮";
    EXPECT_NE(clear->objectName(), QStringLiteral("toolButton"))
        << "不应复用中性工具钮形态";

    page_->set_entries({make_entry(1, "a.zip", 0)});
    QApplication::processEvents();
    EXPECT_TRUE(clear->isEnabled());
}

// Diff 16: header description follows the configurable retention days.
TEST_F(TrashPageTest, HeroDescriptionReflectsRetentionSetting)
{
    auto* desc = page_->findChild<QLabel*>(QStringLiteral("heroDescription"));
    ASSERT_NE(desc, nullptr);

    QSettings settings(QStringLiteral("FalconTeam"), QStringLiteral("Falcon"));
    settings.setValue(QStringLiteral("desktop/trash_retention_days"), 15);
    page_->set_entries({});
    EXPECT_EQ(desc->text(), QStringLiteral("删除的任务保留 15 天，到期后自动清理。"));

    settings.setValue(QStringLiteral("desktop/trash_retention_days"), 0);
    page_->set_entries({});
    EXPECT_EQ(desc->text(), QStringLiteral("删除的任务持续保留，直至手动清空。"));

    settings.remove(QStringLiteral("desktop/trash_retention_days"));
    page_->set_entries({});
    EXPECT_EQ(desc->text(), QStringLiteral("删除的任务保留 7 天，到期后自动清理。"));
}

// Empty state and table are mutually exclusive.
TEST_F(TrashPageTest, EmptyStateTogglesWithEntries)
{
    auto* empty = page_->findChild<QWidget*>(QStringLiteral("summaryCard"));
    ASSERT_NE(empty, nullptr);
    // The empty state starts hidden and switches on the first set_entries call.
    page_->set_entries({});
    QApplication::processEvents();
    EXPECT_TRUE(empty->isVisible());

    page_->set_entries({make_entry(1, "a.zip", 0), make_entry(2, "b.zip", 0)});
    QApplication::processEvents();
    EXPECT_FALSE(empty->isVisible());
    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->rowCount(), 2);
}

// The hero is compact and the empty state owns the remaining content height.
TEST_F(TrashPageTest, EmptyStateGetsMoreHeightThanPageHero)
{
    page_->resize(900, 700);
    page_->set_entries({});
    QApplication::processEvents();

    auto* hero = page_->findChild<QWidget*>(QStringLiteral("trashPageHeader"));
    auto* empty = page_->findChild<QWidget*>(QStringLiteral("summaryCard"));
    ASSERT_NE(hero, nullptr);
    ASSERT_NE(empty, nullptr);
    EXPECT_LE(hero->height(), 120);
    EXPECT_GT(empty->height(), hero->height() * 2);
}

// UI-RD-002/10: the table hugs its rows with page-level whitespace below the
// rounded border, matching the prototype .table-wrap instead of stretching to
// the bottom of the page.
TEST_F(TrashPageTest, TableHugsContentWithBottomClearance)
{
    page_->resize(900, 700);
    page_->set_entries({make_entry(1, "old-build-v0.9.7.dmg", 0),
                        make_entry(2, "temp-download.tmp", 0)});
    QApplication::processEvents();

    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    auto* hero = page_->findChild<QWidget*>(QStringLiteral("trashPageHeader"));
    ASSERT_NE(table, nullptr);
    ASSERT_NE(hero, nullptr);
    EXPECT_EQ(table->sizePolicy().verticalPolicy(), QSizePolicy::Maximum);
    const int content_budget = hero->height()
        + table->horizontalHeader()->height()
        + table->rowCount() * table->verticalHeader()->defaultSectionSize() + 60;
    EXPECT_LE(table->height(), content_budget);
    EXPECT_LT(table->y() + table->height(), page_->height() - 120);
    EXPECT_TRUE(table->cellWidget(0, 4)
                    ->findChild<QPushButton*>(QStringLiteral("trashPurgeButton")) != nullptr);
}

// Row buttons carry entryId and emit the restore/purge signals.
TEST_F(TrashPageTest, RowButtonsCarryEntryIdAndEmitSignals)
{
    std::uint64_t restored_id = 0;
    std::uint64_t purged_id = 0;
    QObject::connect(page_.get(), &TrashPage::restore_requested,
                     [&](std::uint64_t id) { restored_id = id; });
    QObject::connect(page_.get(), &TrashPage::purge_requested,
                     [&](std::uint64_t id) { purged_id = id; });
    page_->set_confirm_action_for_test([](const QString&) { return true; });
    page_->set_entries({make_entry(42, "a.zip", 0)});
    QApplication::processEvents();

    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 1);

    auto* restore = table->cellWidget(0, 4)->findChild<QPushButton*>(
        QStringLiteral("trashRestoreButton"));
    auto* purge = table->cellWidget(0, 4)->findChild<QPushButton*>(
        QStringLiteral("trashPurgeButton"));
    ASSERT_NE(restore, nullptr);
    ASSERT_NE(purge, nullptr);
    EXPECT_EQ(restore->property("entryId").toULongLong(), 42u);
    EXPECT_EQ(purge->property("entryId").toULongLong(), 42u);

    restore->click();
    purge->click();
    EXPECT_EQ(restored_id, 42u);
    EXPECT_EQ(purged_id, 42u);
}

TEST_F(TrashPageTest, PurgeAndClearConfirmBeforeEmittingAndCountLabelFollowsEmpty)
{
    int purged = 0;
    int cleared = 0;
    std::string last_prompt;
    bool allow = false;
    page_->set_confirm_action_for_test([&](const QString& prompt) {
        last_prompt = prompt.toStdString();
        return allow;
    });
    QObject::connect(page_.get(), &TrashPage::purge_requested,
                     [&purged](std::uint64_t) { ++purged; });
    QObject::connect(page_.get(), &TrashPage::clear_requested,
                     [&cleared]() { ++cleared; });

    // empty state: count label hidden and clear button disabled
    page_->set_entries({});
    QApplication::processEvents();
    auto* count_label = page_->findChild<QLabel*>(QStringLiteral("cardInfoLabel"));
    ASSERT_NE(count_label, nullptr);
    EXPECT_FALSE(count_label->isVisibleTo(page_.get()));
    auto* clear_btn = page_->findChild<QPushButton*>(QStringLiteral("trashClearButton"));
    ASSERT_NE(clear_btn, nullptr);
    EXPECT_FALSE(clear_btn->isEnabled());

    page_->set_entries({make_entry(7, "movie.mkv", 0), make_entry(8, "doc.pdf", 0)});
    QApplication::processEvents();
    EXPECT_TRUE(count_label->isVisibleTo(page_.get()));
    EXPECT_TRUE(clear_btn->isEnabled());

    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    auto* purge_btn = table->cellWidget(0, 4)->findChild<QPushButton*>(
        QStringLiteral("trashPurgeButton"));
    ASSERT_NE(purge_btn, nullptr);

    // No: do not emit signal
    allow = false;
    purge_btn->click();
    EXPECT_EQ(purged, 0);
    EXPECT_NE(last_prompt.find("movie.mkv"), std::string::npos);
    EXPECT_NE(last_prompt.find("此操作无法还原"), std::string::npos);
    clear_btn->click();
    EXPECT_EQ(cleared, 0);
    EXPECT_NE(last_prompt.find("此操作无法还原"), std::string::npos);

    // Yes: emit corresponding signal; clear prompt includes item count
    allow = true;
    purge_btn->click();
    EXPECT_EQ(purged, 1);
    clear_btn->click();
    EXPECT_EQ(cleared, 1);
    EXPECT_NE(last_prompt.find("2"), std::string::npos);
    EXPECT_NE(last_prompt.find("此操作无法还原"), std::string::npos);
}

} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // Isolate QSettings(FalconTeam, Falcon) from the real ~/.config.
    QTemporaryDir config_home;
    if (config_home.isValid()) {
        qputenv("XDG_CONFIG_HOME", config_home.path().toUtf8());
    }
    QApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
