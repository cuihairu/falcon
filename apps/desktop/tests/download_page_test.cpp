#include <QSettings>
#include <QTemporaryDir>
/**
 * @file download_page_test.cpp
 * @brief DownloadPage multi-select batch action regressions (todo UI-DL-007)
 *
 * Pins the completed-view multi-select contract:
 * - View switching drives selection mode (Completed = ExtendedSelection, Downloading = SingleSelection)
 * - Selection is preserved by task id across snapshot refreshes
 * - Batch delete emits only for selected rows
 * - Select all covers every visible row
 *
 * Custom QApplication-level main (no gtest_main); like clipboard/theme tests,
 * it falls back to offscreen when no display is available.
 */

#include "pages/download_page.hpp"
#include "dialogs/link_favorites_dialog.hpp"
#include "utils/icon_utils.hpp"

#include <rpc/rpc_snapshots.hpp>

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QFileInfo>
#include <QFocusEvent>
#include <QCheckBox>
#include <QPushButton>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMenu>
#include <QProgressBar>
#include <QShortcut>
#include <QScrollBar>
#include <QStackedWidget>
#include <QTableWidget>
#include <QToolButton>
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace falcon::desktop {
namespace {

/// Build a completed snapshot (completed view only accepts Completed; see task_visibility).
falcon::daemon::rpc::TaskSnapshot make_completed(falcon::TaskId id)
{
    falcon::daemon::rpc::TaskSnapshot snap;
    snap.id = id;
    snap.url = "https://example.invalid/file-" + std::to_string(id) + ".bin";
    snap.output_path = "/tmp/falcon-page-test/file-" + std::to_string(id) + ".bin";
    snap.status = falcon::TaskStatus::Completed;
    snap.total_bytes = 1000;
    snap.downloaded_bytes = 1000;
    return snap;
}

std::vector<falcon::daemon::rpc::TaskSnapshot> snapshots(std::initializer_list<falcon::TaskId> ids)
{
    std::vector<falcon::daemon::rpc::TaskSnapshot> out;
    for (const auto id : ids) {
        out.push_back(make_completed(id));
    }
    return out;
}

class DownloadPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        page_ = std::make_unique<DownloadPage>();
        page_->resize(800, 600);
        // Multi-select only applies to the table view; switch out of the default card view first.
        page_->set_display_style(TaskDisplayStyle::Table);
        page_->set_view_mode(DownloadViewMode::Completed);
    }

    void TearDown() override { page_.reset(); }

    /// Select a row by task id (Select|Rows, matching the restore path).
    void select_id(falcon::TaskId id)
    {
        auto* table = page_->findChild<QTableWidget*>("taskTable");
        ASSERT_NE(table, nullptr);
        for (int row = 0; row < table->rowCount(); ++row) {
            auto* item = table->item(row, 0);
            ASSERT_NE(item, nullptr);
            if (item->data(Qt::UserRole).toULongLong() == id) {
                table->selectionModel()->select(
                    table->model()->index(row, 0),
                    QItemSelectionModel::Select | QItemSelectionModel::Rows);
                return;
            }
        }
        FAIL() << "task id " << id << " not in table";
    }

    /// Locate a synthetic device-transfer row (todo UI-D2D-001): its title has no task UserRole,
    /// so a first column without UserRole identifies it (same rule as the context menu).
    int find_transfer_row(const QString& name) const
    {
        auto* table = page_->findChild<QTableWidget*>("taskTable");
        if (!table) {
            return -1;
        }
        for (int row = 0; row < table->rowCount(); ++row) {
            auto* item = table->item(row, 0);
            if (item && !item->data(Qt::UserRole).isValid()
                && item->text() == name) {
                return row;
            }
        }
        return -1;
    }

    std::unique_ptr<DownloadPage> page_;
};

TEST_F(DownloadPageTest, EmptyStateCardFillsAvailableContentHeight)
{
    page_->set_view_mode(DownloadViewMode::Downloading);
    page_->resize(1120, 720);
    page_->show();
    QApplication::processEvents();

    auto* stack = page_->findChild<QStackedWidget*>();
    auto* title = page_->findChild<QLabel*>(QStringLiteral("emptyStateTitle"));
    ASSERT_NE(stack, nullptr);
    ASSERT_NE(title, nullptr);
    ASSERT_EQ(stack->currentWidget(), title->parentWidget()->parentWidget());

    const QWidget* card = title->parentWidget();
    EXPECT_EQ(card->height(), stack->currentWidget()->height());
    EXPECT_GE(card->height(), 300);
}

TEST_F(DownloadPageTest, EmptyStatesUseViewSpecificGlyphsAndActionIcons)
{
    page_->resize(1120, 720);
    page_->show();
    auto* glyph = page_->findChild<QLabel*>(QStringLiteral("emptyStateGlyph"));
    auto* primary = page_->findChild<QPushButton*>(QStringLiteral("primaryButton"));
    auto* secondary = page_->findChild<QPushButton*>(QStringLiteral("secondaryButton"));
    ASSERT_NE(glyph, nullptr);
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(secondary, nullptr);

    const auto check = icons::themed(icons::Id::CheckCircle, icons::ColorRole::Accent)
                           .pixmap(26, 26)
                           .toImage();
    const auto download = icons::themed(icons::Id::Download, icons::ColorRole::Accent)
                              .pixmap(26, 26)
                              .toImage();
    const auto plus = icons::themed(icons::Id::Plus, icons::ColorRole::AccentText);
    const auto search = icons::themed(icons::Id::Search, icons::ColorRole::Text);
    const auto queue_icon = icons::themed(icons::Id::Download, icons::ColorRole::Text);

    page_->set_view_mode(DownloadViewMode::Completed);
    QApplication::processEvents();
    EXPECT_EQ(glyph->pixmap().toImage(), check)
        << "completed empty state must use a completion glyph";
    EXPECT_EQ(primary->text(), QStringLiteral("新建下载"));
    EXPECT_EQ(primary->icon().pixmap(14, 14).toImage(), plus.pixmap(14, 14).toImage());
    EXPECT_EQ(secondary->text(), QStringLiteral("查看下载任务"));
    EXPECT_EQ(secondary->icon().pixmap(14, 14).toImage(),
              queue_icon.pixmap(14, 14).toImage());

    page_->set_view_mode(DownloadViewMode::Downloading);
    QApplication::processEvents();
    EXPECT_EQ(glyph->pixmap().toImage(), download)
        << "blank download queue must keep the download glyph";
    EXPECT_EQ(secondary->text(), QStringLiteral("资源搜索"));
    EXPECT_EQ(secondary->icon().pixmap(14, 14).toImage(), search.pixmap(14, 14).toImage());
}

TEST_F(DownloadPageTest, GridReflowsOnResizeWithoutReplacingCards)
{
    // Grid view is only available in Downloading (Completed is table-only, matching the prototype),
    // so switch the view first, then the display style, and populate with active tasks.
    page_->set_view_mode(DownloadViewMode::Downloading);
    page_->set_display_style(TaskDisplayStyle::Grid);
    page_->resize(1600, 600);
    page_->show();
    auto active = snapshots({1, 2, 3, 4});
    for (auto& task : active) {
        task.status = falcon::TaskStatus::Downloading;
    }
    page_->update_tasks(active);
    QApplication::processEvents();

    const auto cards = page_->findChildren<QWidget*>(QStringLiteral("taskCard"));
    ASSERT_EQ(cards.size(), 4);
    EXPECT_EQ(cards[0]->y(), cards[3]->y());
    EXPECT_GE(cards[0]->width(), 316);

    page_->resize(700, 600);
    QApplication::processEvents();
    EXPECT_EQ(page_->findChildren<QWidget*>(QStringLiteral("taskCard")), cards);
    EXPECT_EQ(cards[0]->y(), cards[1]->y());
    EXPECT_LT(cards[0]->y(), cards[2]->y());
}

TEST_F(DownloadPageTest, SeedingSummaryIsRepeatedInTooltipWhenColumnTruncates)
{
    auto task = make_completed(77);
    task.seeding_active = true;
    task.seed_uploaded_bytes = 1200;
    task.seed_downloaded_bytes = 1000;
    task.seed_total_size = 1000;
    task.seeded_seconds = 8100;
    page_->update_tasks({task});

    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 1);
    const auto* seed_cell = table->item(0, 5);
    ASSERT_NE(seed_cell, nullptr);
    const QString summary = QStringLiteral("做种中 · 1.20 · 2时15分");
    EXPECT_EQ(seed_cell->text(), summary);
    EXPECT_TRUE(seed_cell->toolTip().startsWith(summary));
    EXPECT_TRUE(seed_cell->toolTip().contains(QStringLiteral("上传")));
    EXPECT_TRUE(seed_cell->toolTip().contains(QStringLiteral("下载")));
}

TEST_F(DownloadPageTest, QuickActionsMatchTaskAndRefreshWithoutReplacingCard)
{
    page_->update_tasks(snapshots({77}));
    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 1);
    auto* completed_actions = table->cellWidget(0, 6);
    ASSERT_NE(completed_actions, nullptr);
    // UI-UX-003: match My Resources' Open Folder wording and provide the full folder tooltip
    auto* open_folder = completed_actions->findChild<QPushButton*>(
        QStringLiteral("openCompletedButton"));
    ASSERT_NE(open_folder, nullptr);
    EXPECT_EQ(open_folder->text(), QStringLiteral("打开文件夹"));
    EXPECT_TRUE(open_folder->toolTip().startsWith(QStringLiteral("打开文件夹：")));
    EXPECT_GE(open_folder->minimumWidth(), 105);
    auto* more = completed_actions->findChild<QToolButton*>("completedMoreButton");
    ASSERT_NE(more, nullptr);
    ASSERT_NE(more->menu(), nullptr);
    auto* publish = completed_actions->findChild<QAction*>("publishCompletedAction");
    ASSERT_NE(publish, nullptr);
    QString published_file;
    QObject::connect(page_.get(), &DownloadPage::publish_requested,
                     [&](const QString& file) { published_file = file; });
    publish->trigger();
    EXPECT_TRUE(published_file.endsWith("file-77.bin"));

    page_->set_view_mode(DownloadViewMode::Downloading);
    auto active = make_completed(88);
    active.status = falcon::TaskStatus::Downloading;
    page_->update_tasks({active});
    ASSERT_EQ(table->rowCount(), 1);
    auto* active_actions = table->cellWidget(0, 6);
    ASSERT_NE(active_actions, nullptr);
    ASSERT_NE(active_actions->findChild<QPushButton*>("sourceAction"), nullptr);
    ASSERT_NE(active_actions->findChild<QToolButton*>("cardActionButton"), nullptr);
    auto* toggle = active_actions->findChild<QPushButton*>("taskToggle");
    ASSERT_NE(toggle, nullptr);
    EXPECT_EQ(toggle->text(), QStringLiteral("暂停"));
    page_->set_display_style(TaskDisplayStyle::Grid);
    page_->show();
    QApplication::processEvents();
    auto* card = page_->findChild<QWidget*>("taskCard");
    ASSERT_NE(card, nullptr);
    auto* check = card->findChild<QCheckBox*>();
    ASSERT_NE(check, nullptr);
    check->click();
    active.status = falcon::TaskStatus::Failed;
    page_->update_tasks({active});
    EXPECT_EQ(page_->findChild<QWidget*>("taskCard"), card);
    EXPECT_TRUE(check->isChecked());
    EXPECT_EQ(toggle->text(), QStringLiteral("重试"));
    EXPECT_EQ(card->findChild<QPushButton*>("taskToggle")->text(), QStringLiteral("重试"));
}

TEST_F(DownloadPageTest, CompletedActionsStayReadableAcrossThreeWindowWidths)
{
    page_->show();
    page_->update_tasks(snapshots({91}));
    auto* table = page_->findChild<QTableWidget*>("taskTable");
    ASSERT_NE(table, nullptr);

    for (const QSize& size : {QSize(960, 640), QSize(1120, 720), QSize(1440, 900)}) {
        page_->resize(size);
        QApplication::processEvents();
        ASSERT_EQ(table->rowCount(), 1);
        EXPECT_FALSE(table->horizontalScrollBar()->isVisible())
            << "completed columns must fit the viewport at width " << size.width();
        auto* actions = table->cellWidget(0, 6);
        ASSERT_NE(actions, nullptr);
        auto* folder = actions->findChild<QPushButton*>("openCompletedButton");
        ASSERT_NE(folder, nullptr);
        EXPECT_GE(folder->minimumWidth(), 105);
        EXPECT_GE(folder->width(), 105) << "window " << size.width();
        auto* more = actions->findChild<QToolButton*>("completedMoreButton");
        ASSERT_NE(more, nullptr);
        EXPECT_TRUE(more->isVisible());
        ASSERT_NE(more->menu(), nullptr);
        const auto menu_texts = more->menu()->actions();
        ASSERT_EQ(menu_texts.size(), 2);
        EXPECT_EQ(menu_texts.at(0)->text(), QStringLiteral("复制路径"));
        EXPECT_EQ(menu_texts.at(1)->text(), QStringLiteral("发布"));
        EXPECT_GE(table->horizontalHeader()->sectionSize(6),
                  folder->width() + more->width() + 4)
            << "window " << size.width();
    }

    auto* actions = table->cellWidget(0, 6);
    ASSERT_NE(actions, nullptr);
    auto* copy_path = actions->findChild<QAction*>("copyCompletedPathAction");
    ASSERT_NE(copy_path, nullptr);
    copy_path->trigger();
    if (auto* clipboard = QApplication::clipboard()) {
        EXPECT_TRUE(clipboard->text().endsWith("file-91.bin"));
    }
}

TEST_F(DownloadPageTest, CheckedBatchIsSharedAcrossViewsAndScopedToVisibleTasks)
{
    page_->set_view_mode(DownloadViewMode::Downloading);
    auto tasks = snapshots({1, 2, 3, 4});
    tasks[0].status = tasks[1].status = falcon::TaskStatus::Downloading;
    tasks[2].status = falcon::TaskStatus::Paused;
    tasks[3].status = falcon::TaskStatus::Failed;
    page_->update_tasks(tasks);
    page_->show();
    QApplication::processEvents();
    auto* table = page_->findChild<QTableWidget*>("taskTable");
    ASSERT_NE(table, nullptr);
    table->item(0, 0)->setCheckState(Qt::Checked);
    QList<falcon::TaskId> paused;
    QObject::connect(page_.get(), &DownloadPage::pause_requested,
                     [&](falcon::TaskId id) { paused << id; });
    const auto find_action = [&](const QString& text) -> QPushButton* {
        for (auto* b : page_->findChildren<QPushButton*>("downloadBatchButton")) {
            if (b->isVisible() && b->text() == text) return b;
        }
        return nullptr;
    };
    ASSERT_NE(find_action("暂停 1"), nullptr);
    find_action("暂停 1")->click();
    EXPECT_EQ(paused, QList<falcon::TaskId>({1}));
    EXPECT_EQ(find_action("继续 1"), nullptr);
    ASSERT_NE(find_action("移除 1"), nullptr);
    page_->set_display_style(TaskDisplayStyle::Grid);
    QApplication::processEvents();
    auto* first = page_->findChild<QWidget*>("taskCard");
    ASSERT_NE(first, nullptr);
    EXPECT_TRUE(first->findChild<QCheckBox*>()->isChecked());
    page_->set_text_filter("file-2");
    EXPECT_EQ(find_action("移除 1"), nullptr);
    ASSERT_NE(find_action("暂停 1"), nullptr);
    find_action("暂停 1")->click();
    EXPECT_EQ(paused, QList<falcon::TaskId>({1, 2}));
    page_->set_text_filter({});
    EXPECT_NE(find_action("重试 1"), nullptr);
    EXPECT_NE(find_action("继续 1"), nullptr);
    EXPECT_NE(find_action("暂停 2"), nullptr);
}

TEST_F(DownloadPageTest, TableKeepsTitleReadableAndReordersVisualColumnsOnly)
{
    page_->set_view_mode(DownloadViewMode::Downloading);
    auto task = make_completed(1);
    task.status = falcon::TaskStatus::Downloading;
    page_->update_tasks({task});
    page_->show();
    QApplication::processEvents();

    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    EXPECT_GE(table->columnWidth(0), 160);
    EXPECT_FALSE(table->horizontalScrollBar()->isVisible());
    EXPECT_EQ(table->horizontalHeader()->logicalIndex(0), 0);
    EXPECT_EQ(table->horizontalHeader()->logicalIndex(1), 2);
    EXPECT_EQ(table->horizontalHeader()->logicalIndex(2), 1);
    ASSERT_NE(table->item(0, 0), nullptr);
    EXPECT_EQ(table->item(0, 0)->text(), QStringLiteral("file-1.bin"));
}

// View switching drives selection mode: Completed = multi-select, Downloading = single-select
TEST_F(DownloadPageTest, SelectionModeFollowsView)
{
    auto* table = page_->findChild<QTableWidget*>("taskTable");
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->selectionMode(), QAbstractItemView::ExtendedSelection);

    page_->set_view_mode(DownloadViewMode::Downloading);
    EXPECT_EQ(table->selectionMode(), QAbstractItemView::SingleSelection);

    page_->set_view_mode(DownloadViewMode::Completed);
    EXPECT_EQ(table->selectionMode(), QAbstractItemView::ExtendedSelection);
}

// Completed view hides the status column (index 4 = kColStatus layout contract):
// visible_in_completed only yields Completed, so status is constant noise,
// same rationale as the constant 100% progress column; visible while downloading
TEST_F(DownloadPageTest, StatusColumnHiddenOnlyInCompletedView)
{
    auto* table = page_->findChild<QTableWidget*>("taskTable");
    ASSERT_NE(table, nullptr);
    EXPECT_TRUE(table->isColumnHidden(4));  // SetUp already switched to Completed

    page_->set_view_mode(DownloadViewMode::Downloading);
    EXPECT_FALSE(table->isColumnHidden(4));

    page_->set_view_mode(DownloadViewMode::Completed);
    EXPECT_TRUE(table->isColumnHidden(4));
}

TEST_F(DownloadPageTest, SharingViewShowsLiveUploadRateForActiveAndSeedingTasks)
{
    auto uploading = make_completed(901);
    uploading.status = falcon::TaskStatus::Downloading;
    uploading.seeding_active = false;
    uploading.upload_active = true;
    uploading.upload_speed = 1536;

    auto seeding = make_completed(902);
    seeding.seeding_active = true;
    seeding.upload_active = false;
    seeding.upload_speed = 512;

    page_->set_view_mode(DownloadViewMode::Sharing);
    page_->update_tasks({uploading, seeding});

    auto* table = page_->findChild<QTableWidget*>("taskTable");
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 2);
    EXPECT_EQ(table->horizontalHeaderItem(3)->text(), QStringLiteral("上传速度"));
    EXPECT_TRUE(table->isColumnHidden(1));

    bool found_uploading = false;
    bool found_seeding = false;
    for (int row = 0; row < table->rowCount(); ++row) {
        const auto id = table->item(row, 0)->data(Qt::UserRole).toULongLong();
        if (id == 901) {
            found_uploading = true;
            EXPECT_FALSE(table->item(row, 3)->text().isEmpty());
            EXPECT_EQ(table->item(row, 3)->data(Qt::UserRole).toULongLong(), 1536u);
            EXPECT_EQ(table->item(row, 4)->text(), QStringLiteral("P2P 上传中"));
        } else if (id == 902) {
            found_seeding = true;
            EXPECT_FALSE(table->item(row, 3)->text().isEmpty());
            EXPECT_EQ(table->item(row, 3)->data(Qt::UserRole).toULongLong(), 512u);
            EXPECT_EQ(table->item(row, 4)->text(), QStringLiteral("做种中"));
        }
    }
    EXPECT_TRUE(found_uploading);
    EXPECT_TRUE(found_seeding);
}

// Selection is preserved by task id across refreshes despite row reordering,
// while vanished tasks naturally drop out.
TEST_F(DownloadPageTest, SelectionPreservedByTaskIdAcrossRefresh)
{
    page_->update_tasks(snapshots({1, 2, 3}));
    select_id(1);
    select_id(3);
    EXPECT_EQ(page_->selected_task_ids().size(), 2);

    // Refresh 1: task 4 is added and rows reorder; tasks 1 and 3 remain selected.
    page_->update_tasks(snapshots({4, 2, 3, 1}));
    const auto kept = page_->selected_task_ids();
    ASSERT_EQ(kept.size(), 2);
    EXPECT_TRUE(kept.contains(1));
    EXPECT_TRUE(kept.contains(3));

    // Refresh 2: task 1 disappears and drops out; task 3 stays selected.
    page_->update_tasks(snapshots({4, 2, 3}));
    const auto after_drop = page_->selected_task_ids();
    ASSERT_EQ(after_drop.size(), 1);
    EXPECT_TRUE(after_drop.contains(3));
}

// Batch delete only affects selected items: unselected tasks emit no signals.
// Direct connection collects signals synchronously without an event loop.
TEST_F(DownloadPageTest, BatchRemoveEmitsOnlySelectedIds)
{
    page_->update_tasks(snapshots({1, 2, 3}));
    select_id(1);
    select_id(3);

    std::vector<falcon::TaskId> removed;
    const auto conn = QObject::connect(
        page_.get(), &DownloadPage::remove_task_requested,
        [&](falcon::TaskId id) { removed.push_back(id); });
    page_->remove_selected_to_trash();
    QObject::disconnect(conn);

    ASSERT_EQ(removed.size(), size_t{2});
    EXPECT_EQ(removed[0], falcon::TaskId{1});
    EXPECT_EQ(removed[1], falcon::TaskId{3});
}

// Batch purge (no confirmation entry here) likewise emits only selected ids.
TEST_F(DownloadPageTest, BatchPurgeEmitsOnlySelectedIds)
{
    page_->update_tasks(snapshots({5, 6}));
    select_id(6);

    std::vector<falcon::TaskId> purged;
    const auto conn = QObject::connect(
        page_.get(), &DownloadPage::purge_task_requested,
        [&](falcon::TaskId id) { purged.push_back(id); });
    page_->purge_selected_tasks_immediate();
    QObject::disconnect(conn);

    ASSERT_EQ(purged.size(), size_t{1});
    EXPECT_EQ(purged[0], falcon::TaskId{6});
}

// Select all covers every visible row; clear then select all restores them.
TEST_F(DownloadPageTest, SelectAllCoversAllVisibleRows)
{
    page_->update_tasks(snapshots({7, 8, 9}));
    EXPECT_TRUE(page_->selected_task_ids().isEmpty());

    page_->select_all_completed_tasks();
    const auto ids = page_->selected_task_ids();
    ASSERT_EQ(ids.size(), 3);
    EXPECT_TRUE(ids.contains(7));
    EXPECT_TRUE(ids.contains(8));
    EXPECT_TRUE(ids.contains(9));
}

// ---- Link favorites (todo UI-DL-010): view/remove/reopen/restart persistence ----

class LinkFavoritesTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        // Test organization/app name are isolated in main() (falcon-page-test.conf), so user
        // settings stay untouched; each test clears favorites first.
        LinkFavoritesDialog::save_favorites({});
    }
};

// Restart persistence: QSettings uses the same key, so a new instance reads the full list.
TEST_F(LinkFavoritesTest, FavoritesPersistAcrossInstances)
{
    LinkFavoritesDialog::save_favorites(
        {QStringLiteral("https://a.example/1.bin"),
         QStringLiteral("https://b.example/2.bin")});

    // New instance simulates the first View after restart.
    LinkFavoritesDialog dialog;
    ASSERT_EQ(dialog.load_favorites().size(), 2);
    auto* list = dialog.findChild<QListWidget*>();
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->count(), 2);
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("https://a.example/1.bin"));
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("https://b.example/2.bin"));
}

// Remove: the selected row is persisted immediately and absent in a new instance.
TEST_F(LinkFavoritesTest, RemoveSelectedPersistsImmediately)
{
    LinkFavoritesDialog::save_favorites(
        {QStringLiteral("https://a.example/1.bin"),
         QStringLiteral("https://b.example/2.bin")});

    LinkFavoritesDialog dialog;
    auto* list = dialog.findChild<QListWidget*>();
    ASSERT_NE(list, nullptr);
    list->setCurrentRow(0);
    dialog.remove_selected();

    EXPECT_FALSE(LinkFavoritesDialog::load_favorites()
                     .contains(QStringLiteral("https://a.example/1.bin")));
    EXPECT_TRUE(LinkFavoritesDialog::load_favorites()
                    .contains(QStringLiteral("https://b.example/2.bin")));

    // View in a new instance confirms removal was persisted.
    LinkFavoritesDialog reopened;
    auto* reopened_list = reopened.findChild<QListWidget*>();
    ASSERT_NE(reopened_list, nullptr);
    ASSERT_EQ(reopened_list->count(), 1);
    EXPECT_EQ(reopened_list->item(0)->text(),
              QStringLiteral("https://b.example/2.bin"));
}

// Reopen: the selected item emits redownload_requested (empty dir = default download dir),
// sharing the UI-DL-008 redownload path.
TEST_F(LinkFavoritesTest, RedownloadEmitsRequestForSelection)
{
    LinkFavoritesDialog::save_favorites(
        {QStringLiteral("magnet:?xt=urn:btih:abc")});

    LinkFavoritesDialog dialog;
    auto* list = dialog.findChild<QListWidget*>();
    ASSERT_NE(list, nullptr);
    list->setCurrentRow(0);

    // Manual capture (this test target does not link Qt6::Test, so no QSignalSpy).
    QString captured_url, captured_dir;
    int emissions = 0;
    QObject::connect(&dialog, &LinkFavoritesDialog::redownload_requested,
                     [&captured_url, &captured_dir, &emissions](
                         const QString& url, const QString& dir) {
                         ++emissions;
                         captured_url = url;
                         captured_dir = dir;
                     });
    dialog.redownload_selected();
    ASSERT_EQ(emissions, 1);
    EXPECT_EQ(captured_url, QStringLiteral("magnet:?xt=urn:btih:abc"));
    EXPECT_EQ(captured_dir, QString());
}

// Deduplication: favoriting the same link twice stores one entry (add_favorite reports this).
TEST_F(LinkFavoritesTest, AddFavoriteDeduplicates)
{
    EXPECT_TRUE(LinkFavoritesDialog::add_favorite(
        QStringLiteral("https://a.example/1.bin")));
    EXPECT_FALSE(LinkFavoritesDialog::add_favorite(
        QStringLiteral("https://a.example/1.bin")));
    EXPECT_FALSE(LinkFavoritesDialog::add_favorite(QString()));
    const auto favorites = LinkFavoritesDialog::load_favorites();
    ASSERT_EQ(favorites.size(), 1);
    EXPECT_EQ(favorites.front(), QStringLiteral("https://a.example/1.bin"));

    // The page's static entry uses the same method as the dialog (and the menu lambda).
    DownloadPage::add_link_favorite(QStringLiteral("https://c.example/3.bin"));
    EXPECT_TRUE(LinkFavoritesDialog::load_favorites()
                    .contains(QStringLiteral("https://c.example/3.bin")));
}

// ---- Task menu shortcuts (todo UI-DL-012): menu items and shortcuts share code ----

// Shortcut setup: four keys in both table and card views (Ctrl+P/Ctrl+C/Ctrl+E/Return),
// shortcuts shown in the menu also work after the menu closes.
TEST_F(DownloadPageTest, ShortcutsRegisteredForBothViews)
{
    const auto shortcuts = page_->findChildren<QShortcut*>();
    ASSERT_EQ(shortcuts.size(), 22);

    int ctrl_p = 0, ctrl_c = 0, ctrl_e = 0, enter = 0;
    for (const auto* sc : shortcuts) {
        const QString key = sc->key().toString();
        if (key == QLatin1String("Ctrl+P")) ++ctrl_p;
        else if (key == QLatin1String("Ctrl+C")) ++ctrl_c;
        else if (key == QLatin1String("Ctrl+E")) ++ctrl_e;
        else if (key == QLatin1String("Return")) ++enter;
    }
    EXPECT_EQ(ctrl_p, 2);
    EXPECT_EQ(ctrl_c, 2);
    EXPECT_EQ(ctrl_e, 2);
    EXPECT_EQ(enter, 2);
    for (const auto* key : {"Ctrl+A", "Esc", "Ctrl+I", "Ctrl+Y", "Del", "Shift+Del", "F2"}) {
        const auto matches = std::count_if(shortcuts.begin(), shortcuts.end(), [key](const QShortcut* shortcut) {
            return shortcut->key() == QKeySequence(QString::fromLatin1(key));
        });
        EXPECT_EQ(matches, 2) << key;
    }
}

// Pause/resume shares the menu state semantics: downloading/preparing -> pause,
// paused/failed -> resume; other states do nothing.
TEST_F(DownloadPageTest, PauseResumeSharesMenuBranches)
{
    std::vector<falcon::TaskId> paused, resumed;
    QObject::connect(page_.get(), &DownloadPage::pause_requested,
                     [&](falcon::TaskId id) { paused.push_back(id); });
    QObject::connect(page_.get(), &DownloadPage::resume_requested,
                     [&](falcon::TaskId id) { resumed.push_back(id); });

    page_->pause_or_resume_task(1, falcon::TaskStatus::Downloading);
    page_->pause_or_resume_task(2, falcon::TaskStatus::Preparing);
    page_->pause_or_resume_task(3, falcon::TaskStatus::Paused);
    page_->pause_or_resume_task(4, falcon::TaskStatus::Failed);
    // No action for queued/terminal states.
    page_->pause_or_resume_task(5, falcon::TaskStatus::Pending);
    page_->pause_or_resume_task(6, falcon::TaskStatus::Completed);

    ASSERT_EQ(paused.size(), 2u);
    EXPECT_EQ(paused[0], falcon::TaskId{1});
    EXPECT_EQ(paused[1], falcon::TaskId{2});
    ASSERT_EQ(resumed.size(), 2u);
    EXPECT_EQ(resumed[0], falcon::TaskId{3});
    EXPECT_EQ(resumed[1], falcon::TaskId{4});
}

// Copy link shares the implementation: copy to clipboard; ignore empty strings.
TEST_F(DownloadPageTest, CopyUrlViaSharedAction)
{
    QApplication::clipboard()->clear();
    page_->copy_task_url(QStringLiteral("https://example.invalid/copy.bin"));
    EXPECT_EQ(QApplication::clipboard()->text(),
              QStringLiteral("https://example.invalid/copy.bin"));

    QApplication::clipboard()->clear();
    page_->copy_task_url(QString());
    EXPECT_TRUE(QApplication::clipboard()->text().isEmpty());
}

// Current task resolution (table path): follows the selected row.
TEST_F(DownloadPageTest, CurrentRecordFollowsTableSelection)
{
    page_->update_tasks(snapshots({11, 12}));
    EXPECT_EQ(page_->current_record_for_shortcut(), nullptr);

    select_id(12);
    const auto* current = page_->current_record_for_shortcut();
    ASSERT_NE(current, nullptr);
    EXPECT_EQ(current->snapshot.id, falcon::TaskId{12});
}

// Current task resolution (card path): follows the focused card after FocusIn.
TEST_F(DownloadPageTest, CurrentRecordFollowsFocusedCard)
{
    // Card path only exists in Downloading; Completed is table-only.
    page_->set_view_mode(DownloadViewMode::Downloading);
    auto active = snapshots({13});
    active.front().status = falcon::TaskStatus::Downloading;
    page_->update_tasks(active);
    page_->set_display_style(TaskDisplayStyle::Grid);

    // Find the card for taskId==13 and deliver FocusIn (real path = click to focus).
    QWidget* card = nullptr;
    const auto cards = page_->findChildren<QWidget*>();
    for (auto* w : cards) {
        if (w->property("taskId").isValid() &&
            w->property("taskId").toULongLong() == 13ull &&
            w->objectName() == QLatin1String("taskCard")) {
            card = w;
            break;
        }
    }
    ASSERT_NE(card, nullptr);

    QFocusEvent focus_in(QEvent::FocusIn, Qt::MouseFocusReason);
    QApplication::sendEvent(card, &focus_in);

    const auto* current = page_->current_record_for_shortcut();
    ASSERT_NE(current, nullptr);
    EXPECT_EQ(current->snapshot.id, falcon::TaskId{13});
}

// ==========================================================================
// Synthetic device-transfer rows (todo UI-D2D-001)
// ==========================================================================

namespace {

DeviceTransferSnapshot make_transfer(const QString& id, const QString& direction,
                                     const QString& status, quint64 size,
                                     quint64 transferred)
{
    DeviceTransferSnapshot row;
    row.id = id;
    row.device_id = QStringLiteral("aa11bb22cc33dd44");
    row.direction = direction;
    row.name = QStringLiteral("file-") + id + QStringLiteral(".bin");
    row.status = status;
    row.size = size;
    row.transferred = transferred;
    return row;
}

} // namespace

// Active rows go to Downloading and terminal rows to Completed, so progress appears under
// the device-transfer category; status text matches the direction x state matrix.
TEST_F(DownloadPageTest, DeviceTransferRowsFollowViewAndStatus)
{
    page_->set_device_transfer_enabled(true);
    page_->update_tasks(snapshots({40}));
    page_->update_device_transfers({
        make_transfer(QStringLiteral("t-queued"), QStringLiteral("send"),
                      QStringLiteral("queued"), 1000, 0),
        make_transfer(QStringLiteral("t-sending"), QStringLiteral("send"),
                      QStringLiteral("sending"), 1000, 550),
        make_transfer(QStringLiteral("t-recv"), QStringLiteral("receive"),
                      QStringLiteral("sending"), 2000, 500),
        make_transfer(QStringLiteral("t-done"), QStringLiteral("send"),
                      QStringLiteral("done"), 1000, 1000),
        make_transfer(QStringLiteral("t-failed"), QStringLiteral("receive"),
                      QStringLiteral("failed"), 1000, 300),
        make_transfer(QStringLiteral("t-refused"), QStringLiteral("send"),
                      QStringLiteral("refused"), 1000, 0),
    });

    // Completed view: terminal transfer rows + task rows.
    auto* table = page_->findChild<QTableWidget*>("taskTable");
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->rowCount(), 4);  // 1 task + 3 terminal rows
    const int done_row = find_transfer_row(QStringLiteral("file-t-done.bin"));
    ASSERT_GE(done_row, 0);
    EXPECT_FALSE(table->item(done_row, 0)->data(Qt::UserRole).isValid());
    EXPECT_EQ(table->item(done_row, 4)->text(), QStringLiteral("已发送"));
    EXPECT_EQ(table->item(done_row, 7)->text(), QStringLiteral("设备间传输"));
    // Progress column has a bar only (prototype mini-progress): value in tooltip, no text.
    auto* done_bar = table->cellWidget(done_row, 1)
                         ? table->cellWidget(done_row, 1)
                               ->findChild<QProgressBar*>("taskProgressBar")
                         : nullptr;
    ASSERT_NE(done_bar, nullptr);
    EXPECT_EQ(done_bar->value(), 100);
    EXPECT_EQ(done_bar->toolTip(), QStringLiteral("100%"));
    EXPECT_EQ(table->cellWidget(done_row, 1)->findChild<QLabel*>("progressPctLabel"),
              nullptr);

    const int recv_row = find_transfer_row(QStringLiteral("file-t-failed.bin"));
    ASSERT_GE(recv_row, 0);
    EXPECT_EQ(table->item(recv_row, 4)->text(), QStringLiteral("接收失败"));

    const int refused_row =
        find_transfer_row(QStringLiteral("file-t-refused.bin"));
    ASSERT_GE(refused_row, 0);
    EXPECT_EQ(table->item(refused_row, 4)->text(), QStringLiteral("对方拒绝"));
    // Size column uses the same formatter as normal rows; speed is always a placeholder.
    const int done_size_text_row = done_row;
    EXPECT_EQ(table->item(refused_row, 2)->text(),
              table->item(done_size_text_row, 2)->text());
    EXPECT_EQ(table->item(refused_row, 3)->text(), QStringLiteral("—"));

    // Downloading view: active transfer rows carry live progress.
    page_->set_view_mode(DownloadViewMode::Downloading);
    // Completed task rows are filtered out, leaving 3 active transfer rows.
    EXPECT_EQ(table->rowCount(), 3);
    const int sending_row =
        find_transfer_row(QStringLiteral("file-t-sending.bin"));
    ASSERT_GE(sending_row, 0);
    EXPECT_EQ(table->item(sending_row, 4)->text(), QStringLiteral("发送中"));
    auto* sending_bar = table->cellWidget(sending_row, 1)
                            ? table->cellWidget(sending_row, 1)
                                  ->findChild<QProgressBar*>("taskProgressBar")
                            : nullptr;
    ASSERT_NE(sending_bar, nullptr);
    // 550/1000 -> 55 (floor), value in tooltip.
    EXPECT_EQ(sending_bar->value(), 55);
    EXPECT_EQ(sending_bar->toolTip(), QStringLiteral("55%"));
    const int queued_row =
        find_transfer_row(QStringLiteral("file-t-queued.bin"));
    ASSERT_GE(queued_row, 0);
    EXPECT_EQ(table->item(queued_row, 4)->text(), QStringLiteral("排队发送"));
    const int recv_active =
        find_transfer_row(QStringLiteral("file-t-recv.bin"));
    ASSERT_GE(recv_active, 0);
    EXPECT_EQ(table->item(recv_active, 4)->text(), QStringLiteral("接收中"));
}

// Transfer rows reattach after full snapshot rebuilds and view switches.
TEST_F(DownloadPageTest, DeviceTransferRowsReappliedAfterTaskRefresh)
{
    page_->update_tasks(snapshots({40}));
    page_->update_device_transfers({
        make_transfer(QStringLiteral("t-active"), QStringLiteral("send"),
                      QStringLiteral("sending"), 1000, 400),
    });
    EXPECT_EQ(find_transfer_row(QStringLiteral("file-t-active.bin")), -1);

    page_->set_view_mode(DownloadViewMode::Downloading);
    EXPECT_GE(find_transfer_row(QStringLiteral("file-t-active.bin")), 0);

    // update_tasks rebuilds the whole table: transfer rows must reattach.
    page_->update_tasks(snapshots({40, 41, 42}));
    EXPECT_GE(find_transfer_row(QStringLiteral("file-t-active.bin")), 0);

    // Round-trip view switches (both rerender paths) keep them.
    page_->set_view_mode(DownloadViewMode::Completed);
    EXPECT_EQ(find_transfer_row(QStringLiteral("file-t-active.bin")), -1);
    page_->set_view_mode(DownloadViewMode::Downloading);
    EXPECT_GE(find_transfer_row(QStringLiteral("file-t-active.bin")), 0);
}

// Transfer row context menu Cancel emits the transfer id (no task id).
TEST_F(DownloadPageTest, TransferContextMenuCancelEmitsSignal)
{
    page_->set_view_mode(DownloadViewMode::Downloading);
    page_->update_device_transfers({
        make_transfer(QStringLiteral("t-cancel-me"), QStringLiteral("send"),
                      QStringLiteral("sending"), 1000, 200),
    });
    const int row = find_transfer_row(QStringLiteral("file-t-cancel-me.bin"));
    ASSERT_GE(row, 0);

    QStringList cancelled;
    QStringList sent;
    QObject::connect(page_.get(), &DownloadPage::cancel_device_transfer_requested,
                     page_.get(),
                     [&cancelled](const QString& id) { cancelled << id; });
    QObject::connect(page_.get(), &DownloadPage::send_to_device_requested,
                     page_.get(),
                     [&sent](const QString& path) { sent << path; });

    // Assembly and popup are separate: tests inspect actions without popping the menu,
    // because QMenu::exec starts a nested loop that hangs under offscreen.
    auto* menu = page_->build_transfer_context_menu(row);
    ASSERT_NE(menu, nullptr);
    const auto actions = menu->actions();
    ASSERT_EQ(static_cast<int>(actions.size()), 1);  // Transfer rows only have the Cancel action
    auto* cancel_action = actions.value(0);
    ASSERT_EQ(cancel_action->text(), QStringLiteral("取消传输"));
    EXPECT_TRUE(cancel_action->isEnabled());
    cancel_action->trigger();
    delete menu;

    ASSERT_EQ(cancelled.size(), 1);
    EXPECT_EQ(cancelled.first(), QStringLiteral("t-cancel-me"));
    EXPECT_TRUE(sent.isEmpty());  // Transfer rows take the transfer branch, not task actions
}

// Terminal transfer rows: Cancel is disabled (same as daemon semantics).
TEST_F(DownloadPageTest, TransferContextMenuCancelDisabledForTerminal)
{
    page_->update_device_transfers({
        make_transfer(QStringLiteral("t-done"), QStringLiteral("send"),
                      QStringLiteral("done"), 1000, 1000),
    });
    const int row = find_transfer_row(QStringLiteral("file-t-done.bin"));
    ASSERT_GE(row, 0);

    auto* menu = page_->build_transfer_context_menu(row);
    ASSERT_NE(menu, nullptr);
    const auto actions = menu->actions();
    ASSERT_EQ(static_cast<int>(actions.size()), 1);
    auto* cancel_action = actions.value(0);
    ASSERT_EQ(cancel_action->text(), QStringLiteral("取消传输"));
    EXPECT_FALSE(cancel_action->isEnabled());
    delete menu;
}

// Send to Another Device is gated by daemon mode and emits the finished file path.
TEST_F(DownloadPageTest, SendToDeviceActionGatedByDaemonMode)
{
    const QString save_path = QStringLiteral("/tmp/falcon-page-test/file-40.bin");

    // In-process engine mode (default off): the action is absent from the menu.
    {
        QMenu scratch(page_.get());
        EXPECT_EQ(page_->append_send_to_device_action(scratch, save_path),
                  nullptr);
        EXPECT_EQ(static_cast<int>(scratch.actions().size()), 0);
    }

    // Daemon mode: the action appears and emits the finished file path.
    page_->set_device_transfer_enabled(true);
    QStringList sent;
    QObject::connect(page_.get(), &DownloadPage::send_to_device_requested,
                     page_.get(),
                     [&sent](const QString& path) { sent << path; });
    {
        QMenu scratch(page_.get());
        auto* send_action =
            page_->append_send_to_device_action(scratch, save_path);
        ASSERT_NE(send_action, nullptr);
        ASSERT_EQ(static_cast<int>(scratch.actions().size()), 1);
        ASSERT_EQ(send_action->text(), QStringLiteral("发送到其他设备"));
        send_action->trigger();
    }
    ASSERT_EQ(sent.size(), 1);
    EXPECT_EQ(sent.first(), save_path);
}

// ---- Task context menus (ui-next task-context-menu / completed-context-menu) ----
// Assembly/exec separation (same as build_transfer_context_menu): tests inspect actions,
// avoiding exec (nested loop hangs in headless environments).

/// Find the row for a task id (same rule as select_id: first column UserRole).
int row_of_id(DownloadPage& page, falcon::TaskId id)
{
    auto* table = page.findChild<QTableWidget*>("taskTable");
    EXPECT_NE(table, nullptr);
    for (int row = 0; row < table->rowCount(); ++row) {
        auto* item = table->item(row, 0);
        if (item && item->data(Qt::UserRole).toULongLong() == id) {
            return row;
        }
    }
    return -1;
}

/// Find a menu action by text (top level only; submenus are not expanded).
QAction* action_with_text(const QMenu& menu, const QString& text)
{
    for (auto* action : menu.actions()) {
        if (action->text() == text) {
            return action;
        }
    }
    return nullptr;
}

// Downloading menu: Pause matches the prototype; no completed items; Purge disabled
// (as in the prototype); Delete has no Task suffix.
TEST_F(DownloadPageTest, DownloadingMenuPauseDownloadLabelAndPurgeDisabled)
{
    page_->set_view_mode(DownloadViewMode::Downloading);
    page_->set_display_style(TaskDisplayStyle::Table);
    auto active = snapshots({1, 2});
    for (auto& task : active) {
        task.status = falcon::TaskStatus::Downloading;
    }
    page_->update_tasks(active);

    auto* menu = page_->build_task_context_menu(row_of_id(*page_, 1));
    ASSERT_NE(menu, nullptr);
    const auto* pause = action_with_text(*menu, QStringLiteral("暂停下载"));
    ASSERT_NE(pause, nullptr);
    EXPECT_TRUE(pause->isEnabled());
    EXPECT_EQ(action_with_text(*menu, QStringLiteral("暂停")), nullptr);  // Old short label no longer coexists
    EXPECT_EQ(action_with_text(*menu, QStringLiteral("打开文件")), nullptr);
    const auto* del = action_with_text(*menu, QStringLiteral("删除"));
    ASSERT_NE(del, nullptr);
    EXPECT_EQ(action_with_text(*menu, QStringLiteral("删除任务")), nullptr);
    const auto* purge = action_with_text(*menu, QStringLiteral("彻底删除"));
    ASSERT_NE(purge, nullptr);
    EXPECT_FALSE(purge->isEnabled());
    delete menu;
}

// Completed single-selection menu: full completed items (Open/Rename/Select All Ctrl+A),
// with both Delete and Purge enabled (matching the prototype).
TEST_F(DownloadPageTest, CompletedSingleMenuCarriesSelectAllAndEnabledPurge)
{
    page_->update_tasks(snapshots({1}));

    auto* menu = page_->build_task_context_menu(row_of_id(*page_, 1));
    ASSERT_NE(menu, nullptr);
    EXPECT_NE(action_with_text(*menu, QStringLiteral("打开文件")), nullptr);
    EXPECT_NE(action_with_text(*menu, QStringLiteral("重命名")), nullptr);
    EXPECT_EQ(action_with_text(*menu, QStringLiteral("暂停下载")), nullptr);
    const auto* select_all = action_with_text(*menu, QStringLiteral("全选"));
    ASSERT_NE(select_all, nullptr);
    const auto* del = action_with_text(*menu, QStringLiteral("删除"));
    ASSERT_NE(del, nullptr);
    const auto* purge = action_with_text(*menu, QStringLiteral("彻底删除"));
    ASSERT_NE(purge, nullptr);
    EXPECT_TRUE(purge->isEnabled());
    delete menu;
}

// Redownload (UI-RD-002 difference 42): completed row menu includes it and emits
// the original URL + save directory (UI-DL-008); downloading rows omit it.
// Downloading rows omit this action.
TEST_F(DownloadPageTest, CompletedMenuRedownloadEmitsOriginalUrlAndDir)
{
    auto completed = snapshots({1});
    completed[0].output_path = "/tmp/falcon-page-test/kept/file-1.bin";
    page_->update_tasks(completed);

    std::vector<std::pair<QString, QString>> requests;
    const auto conn = QObject::connect(
        page_.get(), &DownloadPage::redownload_requested,
        [&](const QString& url, const QString& dir) {
            requests.emplace_back(url, dir);
        });

    auto* menu = page_->build_task_context_menu(row_of_id(*page_, 1));
    ASSERT_NE(menu, nullptr);
    auto* redownload = action_with_text(*menu, QStringLiteral("重新下载"));
    ASSERT_NE(redownload, nullptr) << "已完成行菜单须含「重新下载」";
    EXPECT_TRUE(redownload->isEnabled());
    redownload->trigger();
    ASSERT_EQ(requests.size(), 1u);
    EXPECT_EQ(requests[0].first, QString::fromStdString(completed[0].url));
    EXPECT_EQ(requests[0].second, QFileInfo(QStringLiteral("/tmp/falcon-page-test/kept/file-1.bin")).absolutePath());
    delete menu;

    auto active = snapshots({2});
    active[0].status = falcon::TaskStatus::Downloading;
    page_->set_view_mode(DownloadViewMode::Downloading);
    page_->update_tasks(active);
    menu = page_->build_task_context_menu(row_of_id(*page_, 2));
    ASSERT_NE(menu, nullptr);
    EXPECT_EQ(action_with_text(*menu, QStringLiteral("重新下载")), nullptr)
        << "下载中行菜单不出「重新下载」";
    delete menu;
}

// UIP-074: status filter pills use their own objectName instead of shared #downloadState.
TEST_F(DownloadPageTest, StatusFilterUsesSoftPillObjectNames)
{
    page_->update_tasks(snapshots({1}));
    auto* bar = page_->findChild<QWidget*>(QStringLiteral("downloadFilterBar"));
    ASSERT_NE(bar, nullptr) << "状态筛选容器应为 #downloadFilterBar";
    const auto buttons = bar->findChildren<QPushButton*>(QStringLiteral("downloadFilterButton"));
    EXPECT_GE(buttons.size(), 3) << "状态按钮应为 #downloadFilterButton";
    for (auto* button : buttons) {
        EXPECT_NE(button->objectName(), QStringLiteral("downloadState"))
            << "不再占用其它页共用的下划线样式";
    }
    bool checked_seen = false;
    for (auto* button : buttons) {
        if (button->isChecked()) checked_seen = true;
    }
    EXPECT_TRUE(checked_seen) << "应有一个选中状态按钮";
}

// UIP-072: the node count column is hidden in Completed and shown in Downloading.
TEST_F(DownloadPageTest, CompletedViewHidesNodesColumnEvenWithSeeders)
{
    auto completed = snapshots({1});
    completed[0].status = falcon::TaskStatus::Completed;
    completed[0].num_seeders = 12;
    page_->set_view_mode(DownloadViewMode::Completed);
    page_->update_tasks(completed);
    page_->resize(1280, 720);
    QApplication::processEvents();
    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    int nodes_column = -1;
    for (int column = 0; column < table->columnCount(); ++column) {
        const auto* header = table->horizontalHeaderItem(column);
        if (header && header->text() == QStringLiteral("节点")) nodes_column = column;
    }
    ASSERT_GE(nodes_column, 0) << "表格应有「节点」列定义";
    EXPECT_TRUE(table->isColumnHidden(nodes_column)) << "已完成视图节点列应隐藏";

    auto active = snapshots({2});
    active[0].status = falcon::TaskStatus::Downloading;
    active[0].num_seeders = 7;
    page_->set_view_mode(DownloadViewMode::Downloading);
    // The column needs a >=1040px viewport before the refresh recomputes it.
    page_->resize(1600, 720);
    table->setMinimumWidth(1200);
    QApplication::processEvents();
    page_->update_tasks(active);
    QApplication::processEvents();
    EXPECT_FALSE(table->isColumnHidden(nodes_column))
        << "下载中视图节点列应显示 (viewport=" << table->viewport()->width() << ")";
}

// UIP-069: 14px menu icons, danger attribute on delete, Redownload in completed grid menu.
TEST_F(DownloadPageTest, ContextMenusCarryIconsDangerRoleAndGridRedownload)
{
    auto completed = snapshots({1});
    completed[0].output_path = "/tmp/falcon-page-test/kept/file-1.bin";
    page_->update_tasks(completed);
    auto* menu = page_->build_task_context_menu(row_of_id(*page_, 1));
    ASSERT_NE(menu, nullptr);
    for (auto* action : menu->actions()) {
        if (action->isSeparator()) continue;
        EXPECT_FALSE(action->icon().isNull())
            << action->text().toStdString() << " 应有图标";
    }
    const auto* del = action_with_text(*menu, QStringLiteral("删除"));
    ASSERT_NE(del, nullptr);
    EXPECT_TRUE(del->property("danger").toBool()) << "删除项应为 danger 色";
    const auto* purge = action_with_text(*menu, QStringLiteral("彻底删除"));
    ASSERT_NE(purge, nullptr);
    EXPECT_TRUE(purge->property("danger").toBool());
    delete menu;

    // Grid completed menu reuses the table's redownload entry.
    std::vector<QString> urls;
    const auto conn = QObject::connect(
        page_.get(), &DownloadPage::redownload_requested,
        [&](const QString& url, const QString&) { urls.push_back(url); });
    auto* grid_menu = page_->build_grid_context_menu(completed[0],
                                                     QStringLiteral("/tmp/falcon-page-test/kept/file-1.bin"));
    ASSERT_NE(grid_menu, nullptr);
    auto* redownload = action_with_text(*grid_menu, QStringLiteral("重新下载"));
    ASSERT_NE(redownload, nullptr) << "网格已完成菜单须含「重新下载」";
    redownload->trigger();
    ASSERT_EQ(urls.size(), 1u);
    EXPECT_EQ(urls[0], QString::fromStdString(completed[0].url));
    delete grid_menu;
    QObject::disconnect(conn);
}

// Move File To (UI-RD-002 difference 43): labeled directory items + custom path...
// Current directory is checked and disabled; Software emits the Software target;
// custom path emits the injected target, while cancel emits nothing.
TEST_F(DownloadPageTest, MoveMenuUsesLabeledDirsAndCustomPath)
{
    auto completed = snapshots({1});
    completed[0].status = falcon::TaskStatus::Completed;
    completed[0].output_path = "/data/downloads/movie.iso";
    page_->update_tasks(completed);

    std::vector<QString> moved;
    const auto conn = QObject::connect(
        page_.get(), &DownloadPage::move_task_requested,
        [&](falcon::TaskId, const QString& dir) { moved.push_back(dir); });

    QString picker_result;
    int picker_calls = 0;
    page_->set_custom_dir_picker([&](QWidget*) {
        ++picker_calls;
        return picker_result;
    });

    auto* menu = page_->build_task_context_menu(row_of_id(*page_, 1));
    ASSERT_NE(menu, nullptr);
    QMenu* move_menu = nullptr;
    for (auto* action : menu->actions()) {
        if (action->text() == QStringLiteral("移动文件到")) {
            move_menu = action->menu();
        }
    }
    ASSERT_NE(move_menu, nullptr);

    QAction* default_dir = nullptr;
    QAction* software = nullptr;
    QAction* iso = nullptr;
    QAction* custom = nullptr;
    for (auto* action : move_menu->actions()) {
        const QString text = action->text();
        if (text.startsWith(QStringLiteral("默认目录"))) {
            default_dir = action;
        } else if (text.startsWith(QStringLiteral("软件"))) {
            software = action;
        } else if (text.startsWith(QStringLiteral("系统镜像"))) {
            iso = action;
        } else if (text == QStringLiteral("自定义路径…")) {
            custom = action;
        }
    }
    ASSERT_NE(default_dir, nullptr);
    ASSERT_NE(software, nullptr);
    ASSERT_NE(iso, nullptr);
    ASSERT_NE(custom, nullptr);
    // Label + path subtitle (prototype 'Software /Downloads/Software' shape).
    EXPECT_TRUE(software->text().contains(QStringLiteral("/data/downloads/Software")));
    EXPECT_TRUE(iso->text().contains(QStringLiteral("/data/downloads/ISO")));
    EXPECT_TRUE(default_dir->isCheckable());
    EXPECT_TRUE(default_dir->isChecked());
    EXPECT_FALSE(default_dir->isEnabled());
    default_dir->trigger();
    EXPECT_TRUE(moved.empty()) << "当前目录项置灰不得发出移动";

    software->trigger();
    ASSERT_EQ(moved.size(), size_t{1});
    EXPECT_EQ(moved.back(), QFileInfo(QStringLiteral("/data/downloads/Software/file.bin")).absolutePath());

    picker_result = QStringLiteral("/mnt/custom");
    custom->trigger();
    ASSERT_EQ(picker_calls, 1);
    ASSERT_EQ(moved.size(), size_t{2});
    EXPECT_EQ(moved.back(), QStringLiteral("/mnt/custom"));

    picker_result.clear(); // cancel
    custom->trigger();
    EXPECT_EQ(moved.size(), size_t{2}) << "取消自定义路径不得发出移动";

    QObject::disconnect(conn);
    delete menu;
}

namespace {
int index_of_text(const QMenu& menu, const QString& text)
{
    const auto actions = menu.actions();
    for (int i = 0; i < actions.size(); ++i) {
        if (actions[i]->text() == text) {
            return i;
        }
    }
    return -1;
}
}  // namespace

// Difference 42: completed row menu order is Purge -> Move File To -> Copy Link
// (downloading keeps its original order), consistent in table and card views.
TEST_F(DownloadPageTest, CompletedMenuOrdersPurgeMoveThenCopy)
{
    auto completed = snapshots({1});
    page_->set_view_mode(DownloadViewMode::Completed);
    page_->set_display_style(TaskDisplayStyle::Table);
    page_->update_tasks(completed);

    auto* table_menu = page_->build_task_context_menu(row_of_id(*page_, 1));
    ASSERT_NE(table_menu, nullptr);
    const int purge = index_of_text(*table_menu, QStringLiteral("彻底删除"));
    const int move = index_of_text(*table_menu, QStringLiteral("移动文件到"));
    const int copy = index_of_text(*table_menu, QStringLiteral("复制下载链接"));
    ASSERT_GE(purge, 0);
    ASSERT_GE(move, 0);
    ASSERT_GE(copy, 0);
    EXPECT_LT(purge, move);
    EXPECT_LT(move, copy) << "已完成行：彻底删除 → 移动文件到 → 复制下载链接";
    delete table_menu;

    page_->set_display_style(TaskDisplayStyle::Grid);
    QMenu* grid_menu = page_->build_grid_context_menu(completed[0], QString::fromStdString(completed[0].output_path));
    ASSERT_NE(grid_menu, nullptr);
    EXPECT_LT(index_of_text(*grid_menu, QStringLiteral("彻底删除")),
              index_of_text(*grid_menu, QStringLiteral("移动文件到")));
    EXPECT_LT(index_of_text(*grid_menu, QStringLiteral("移动文件到")),
              index_of_text(*grid_menu, QStringLiteral("复制下载链接")));
    delete grid_menu;

    // Downloading rows: Copy Link still precedes Purge (original order).
    auto active = snapshots({2});
    active[0].status = falcon::TaskStatus::Downloading;
    page_->set_display_style(TaskDisplayStyle::Table);
    page_->set_view_mode(DownloadViewMode::Downloading);
    page_->update_tasks(active);
    table_menu = page_->build_task_context_menu(row_of_id(*page_, 2));
    ASSERT_NE(table_menu, nullptr);
    EXPECT_LT(index_of_text(*table_menu, QStringLiteral("复制下载链接")),
              index_of_text(*table_menu, QStringLiteral("彻底删除")));
    delete table_menu;
}

// Difference 42: with multi-selection active, non-batch row menus append
// Clear Selection at the bottom, matching the prototype context-menu tail contract.
TEST_F(DownloadPageTest, CompletedMultiSelectionMenuOffersClearSelectionAtEnd)
{
    page_->set_view_mode(DownloadViewMode::Completed);
    page_->set_display_style(TaskDisplayStyle::Table);
    page_->update_tasks(snapshots({1, 2, 3}));
    // Row 1 is unselected while 2/3 are selected: right-click on row 1 takes the single path
    select_id(2);
    select_id(3);
    ASSERT_EQ(page_->selected_task_ids().size(), 2);

    auto* menu = page_->build_task_context_menu(row_of_id(*page_, 1));
    ASSERT_NE(menu, nullptr);
    EXPECT_EQ(index_of_text(*menu, QStringLiteral("删除选中（2 项）")), -1)
        << "当前行未选中 → 单选菜单";
    auto* clear_sel = action_with_text(*menu, QStringLiteral("取消全选"));
    ASSERT_NE(clear_sel, nullptr) << "多选真值下菜单底部须出「取消全选」";
    EXPECT_EQ(menu->actions().last(), clear_sel) << "取消全选须为末项";
    const int del = index_of_text(*menu, QStringLiteral("删除"));
    EXPECT_GT(index_of_text(*menu, QStringLiteral("取消全选")), del);
    clear_sel->trigger();
    EXPECT_TRUE(page_->selected_task_ids().empty());
    delete menu;
}

// Completed multi-select batch menu: Select All / Clear Selection / Delete Selected /
// Purge Selected; Clear Selection empties and Select All restores the selection.
TEST_F(DownloadPageTest, CompletedBatchMenuOffersClearSelection)
{
    page_->update_tasks(snapshots({1, 2, 3}));
    select_id(1);
    select_id(2);
    ASSERT_EQ(page_->selected_task_ids().size(), 2);

    auto* menu = page_->build_task_context_menu(row_of_id(*page_, 1));
    ASSERT_NE(menu, nullptr);
    ASSERT_NE(action_with_text(*menu, QStringLiteral("删除选中（2 项）")), nullptr);
    auto* clear_sel = action_with_text(*menu, QStringLiteral("取消全选"));
    ASSERT_NE(clear_sel, nullptr);
    clear_sel->trigger();
    EXPECT_TRUE(page_->selected_task_ids().isEmpty());

    auto* select_all = action_with_text(*menu, QStringLiteral("全选"));
    ASSERT_NE(select_all, nullptr);
    select_all->trigger();
    EXPECT_EQ(page_->selected_task_ids().size(), 3);
    delete menu;
}

// UIP-068: context menu Delete honors checked set and confirms first (No = no signals, Yes = target set);
// when row outside checked set, clear old checks and confirm only that row; batch Delete selected menu uses same confirm shell
TEST_F(DownloadPageTest, ContextDeleteUsesCheckedSetWithConfirmation)
{
    page_->set_view_mode(DownloadViewMode::Completed);
    page_->set_display_style(TaskDisplayStyle::Table);
    page_->update_tasks(snapshots({1, 2, 3}));
    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);

    bool allow = false;
    int confirm_calls = 0;
    int last_count = 0;
    QString last_prompt;
    QList<falcon::TaskId> emitted;
    DownloadPage::set_remove_to_trash_confirm_for_test(
        [&](const QString& prompt, int count) {
            ++confirm_calls;
            last_prompt = prompt;
            last_count = count;
            return allow;
        });
    QObject::connect(page_.get(), &DownloadPage::remove_task_requested,
                     [&](falcon::TaskId id) { emitted.append(id); });

    // check shards 2 and 3 via table checkbox itemChanged public model path
    table->item(row_of_id(*page_, 2), 0)->setCheckState(Qt::Checked);
    table->item(row_of_id(*page_, 3), 0)->setCheckState(Qt::Checked);

    // right-click target inside checked set on row 2: applies to {2,3}
    auto* menu_in = page_->build_task_context_menu(row_of_id(*page_, 2));
    auto* del_in = action_with_text(*menu_in, QStringLiteral("删除"));
    ASSERT_NE(del_in, nullptr);
    allow = false;
    del_in->trigger();
    EXPECT_EQ(confirm_calls, 1);
    EXPECT_TRUE(emitted.isEmpty()) << "确认 No 时不发任何删除信号";
    EXPECT_EQ(last_count, 2);
    EXPECT_TRUE(last_prompt.contains(QStringLiteral("移到回收站（2 项，7 天内可还原）")))
        << last_prompt.toStdString();

    allow = true;
    del_in->trigger();
    EXPECT_EQ(emitted.size(), 2);
    EXPECT_TRUE(emitted.contains(2));
    EXPECT_TRUE(emitted.contains(3));
    delete menu_in;

    // right-click target outside checked set on row 1: clear old checks, confirm only row 1
    emitted.clear();
    auto* menu_out = page_->build_task_context_menu(row_of_id(*page_, 1));
    auto* del_out = action_with_text(*menu_out, QStringLiteral("删除"));
    ASSERT_NE(del_out, nullptr);
    del_out->trigger();
    ASSERT_EQ(emitted.size(), 1);
    EXPECT_EQ(emitted.first(), 1);
    delete menu_out;

    // old checks cleared: right-click row 2 again only targets 2 (no leftover {2,3} checks)
    emitted.clear();
    auto* menu_two = page_->build_task_context_menu(row_of_id(*page_, 2));
    action_with_text(*menu_two, QStringLiteral("删除"))->trigger();
    ASSERT_EQ(emitted.size(), 1);
    EXPECT_EQ(emitted.first(), 2);
    delete menu_two;

    // multi-select batch menu Delete selected (2 items) also confirms first
    emitted.clear();
    confirm_calls = 0;
    select_id(1);
    select_id(3);
    auto* batch_menu = page_->build_task_context_menu(row_of_id(*page_, 1));
    auto* del_sel = action_with_text(*batch_menu, QStringLiteral("删除选中（2 项）"));
    ASSERT_NE(del_sel, nullptr);
    allow = false;
    del_sel->trigger();
    EXPECT_EQ(confirm_calls, 1);
    EXPECT_TRUE(emitted.isEmpty());
    allow = true;
    del_sel->trigger();
    EXPECT_EQ(emitted.size(), 2);
    EXPECT_TRUE(emitted.contains(1) && emitted.contains(3));
    delete batch_menu;

    DownloadPage::set_remove_to_trash_confirm_for_test(nullptr);
}

} // namespace
} // namespace falcon::desktop

// QApplication-level main (offscreen fallback), same as theme/clipboard tests.
int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QTemporaryDir config;
    if (!config.isValid()) return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config.path());
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-page-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
