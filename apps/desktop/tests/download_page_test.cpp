#include <QSettings>
#include <QTemporaryDir>
/**
 * @file download_page_test.cpp
 * @brief DownloadPage 多选批量动作回归测试（todo UI-DL-007）
 *
 * 钉住已完成视图的多选契约：
 * - 视图切换联动选择模式（已完成 = ExtendedSelection，下载中 = SingleSelection）
 * - 快照刷新后按任务 id 保持选择（行移位/新增不破坏，消失任务自然落选）
 * - 批量删除只发选中项的信号（未选中项零副作用）
 * - 全选覆盖当前视图全部行
 *
 * 自定义 main（QApplication 级，无 gtest_main）；与 clipboard/theme 测试
 * 同口径：无显示环境自动回落 offscreen。
 */

#include "pages/download_page.hpp"
#include "dialogs/link_favorites_dialog.hpp"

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

/// 构造已完成态快照（completed 视图只收 Completed，见 task_visibility）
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
        // 多选只作用于表格视图（网格卡片无选中模型）；默认卡片视图先切表
        page_->set_display_style(TaskDisplayStyle::Table);
        page_->set_view_mode(DownloadViewMode::Completed);
    }

    void TearDown() override { page_.reset(); }

    /// 按任务 id 选中一行（Select|Rows，与还原路径同 API）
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

    /// 设备间传输行定位（todo UI-D2D-001）：合成行标题不带任务 UserRole，
    /// 故「第一列无 UserRole」即传输行的判定口径（同右键菜单分支）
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

TEST_F(DownloadPageTest, GridReflowsOnResizeWithoutReplacingCards)
{
    // 网格只在「下载中」视图可用（已完成视图固定表格，与原型一致），
    // 故先切视图再切显示样式，并用活跃任务填卡。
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
    // UI-UX-003：与「我的资源」统一「打开文件夹」表达，并附完整文件夹 tooltip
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

// 视图切换联动选择模式：已完成 = 多选（Ctrl+A 原生生效），下载中 = 单选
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

// 已完成视图隐藏「状态」列（列 4 = DownloadPage::kColStatus 布局契约）：
// visible_in_completed 只收 Completed，状态恒「已完成」= 无信息量噪音，
// 与恒 100% 的进度列同一判据；下载中视图保持可见
TEST_F(DownloadPageTest, StatusColumnHiddenOnlyInCompletedView)
{
    auto* table = page_->findChild<QTableWidget*>("taskTable");
    ASSERT_NE(table, nullptr);
    EXPECT_TRUE(table->isColumnHidden(4));  // SetUp 已切到已完成视图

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

// 快照刷新后按任务 id 保持选择：行序变化（新任务插入 + 重排）不破坏
// 选中集合；已消失任务自然落选（验收「列表刷新后按任务 ID 保持选择」）
TEST_F(DownloadPageTest, SelectionPreservedByTaskIdAcrossRefresh)
{
    page_->update_tasks(snapshots({1, 2, 3}));
    select_id(1);
    select_id(3);
    EXPECT_EQ(page_->selected_task_ids().size(), 2);

    // 刷新一：任务 4 新增且行序重排——1、3 都还在，选择集合原样保持
    page_->update_tasks(snapshots({4, 2, 3, 1}));
    const auto kept = page_->selected_task_ids();
    ASSERT_EQ(kept.size(), 2);
    EXPECT_TRUE(kept.contains(1));
    EXPECT_TRUE(kept.contains(3));

    // 刷新二：任务 1 消失——落选，3 保持
    page_->update_tasks(snapshots({4, 2, 3}));
    const auto after_drop = page_->selected_task_ids();
    ASSERT_EQ(after_drop.size(), 1);
    EXPECT_TRUE(after_drop.contains(3));
}

// 批量删除只影响选中项：未选中的任务零信号（验收「批量动作只影响选中项」）。
// 直接连接同步收集（同线程直连，无需事件循环/QSignalSpy）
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

// 批量彻底删除（无确认入口，菜单路径挂确认包装）同样只发选中项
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

// 全选覆盖当前视图全部行；清空后再全选可恢复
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

// ---- 链接收藏库（todo UI-DL-010）：查看/移除/再次打开/重启保持 ----

class LinkFavoritesTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        // 测试组织/应用名在 main() 隔离（falcon-page-test.conf），不污染
        // 用户配置；每个用例先清空收藏，用例间互不可见
        LinkFavoritesDialog::save_favorites({});
    }
};

// 重启保持：存取走 QSettings 同键，新实例（跨实例）读回全量列表
TEST_F(LinkFavoritesTest, FavoritesPersistAcrossInstances)
{
    LinkFavoritesDialog::save_favorites(
        {QStringLiteral("https://a.example/1.bin"),
         QStringLiteral("https://b.example/2.bin")});

    // 新实例 = 模拟重启后的第一次「查看」
    LinkFavoritesDialog dialog;
    ASSERT_EQ(dialog.load_favorites().size(), 2);
    auto* list = dialog.findChild<QListWidget*>();
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->count(), 2);
    EXPECT_EQ(list->item(0)->text(), QStringLiteral("https://a.example/1.bin"));
    EXPECT_EQ(list->item(1)->text(), QStringLiteral("https://b.example/2.bin"));
}

// 移除：选中行移除后立即落盘，再开实例不再出现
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

    // 新实例查看 = 移除已持久化
    LinkFavoritesDialog reopened;
    auto* reopened_list = reopened.findChild<QListWidget*>();
    ASSERT_NE(reopened_list, nullptr);
    ASSERT_EQ(reopened_list->count(), 1);
    EXPECT_EQ(reopened_list->item(0)->text(),
              QStringLiteral("https://b.example/2.bin"));
}

// 再次打开：选中项发 redownload_requested（空目录=默认下载目录），
// 与 UI-DL-008 重新下载同链路
TEST_F(LinkFavoritesTest, RedownloadEmitsRequestForSelection)
{
    LinkFavoritesDialog::save_favorites(
        {QStringLiteral("magnet:?xt=urn:btih:abc")});

    LinkFavoritesDialog dialog;
    auto* list = dialog.findChild<QListWidget*>();
    ASSERT_NE(list, nullptr);
    list->setCurrentRow(0);

    // 手动捕获（测试 target 不链 Qt6::Test，不用 QSignalSpy）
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

// 入口去重：同一链接重复收藏只落一条（add_favorite 返回值如实上报）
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

    // 页面静态入口与对话框静态方法同路（菜单 lambda 走的就是它）
    DownloadPage::add_link_favorite(QStringLiteral("https://c.example/3.bin"));
    EXPECT_TRUE(LinkFavoritesDialog::load_favorites()
                    .contains(QStringLiteral("https://c.example/3.bin")));
}

// ---- 任务菜单快捷键（todo UI-DL-012）：菜单项与快捷键共用实现 ----

// 快捷键装配：表格与卡片两视图各 4 键（Ctrl+P/Ctrl+C/Ctrl+E/Return），
// 菜单里标注的快捷键在菜单关闭后同样生效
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

// 暂停/继续共用实现与菜单状态分支同语义：下载中/准备中→暂停，
// 暂停/失败→继续，其余状态无动作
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
    // 排队/终态无动作
    page_->pause_or_resume_task(5, falcon::TaskStatus::Pending);
    page_->pause_or_resume_task(6, falcon::TaskStatus::Completed);

    ASSERT_EQ(paused.size(), 2u);
    EXPECT_EQ(paused[0], falcon::TaskId{1});
    EXPECT_EQ(paused[1], falcon::TaskId{2});
    ASSERT_EQ(resumed.size(), 2u);
    EXPECT_EQ(resumed[0], falcon::TaskId{3});
    EXPECT_EQ(resumed[1], falcon::TaskId{4});
}

// 复制链接共用实现：进剪贴板；空串忽略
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

// 「当前任务」解析·表格路径：跟随选中行
TEST_F(DownloadPageTest, CurrentRecordFollowsTableSelection)
{
    page_->update_tasks(snapshots({11, 12}));
    EXPECT_EQ(page_->current_record_for_shortcut(), nullptr);

    select_id(12);
    const auto* current = page_->current_record_for_shortcut();
    ASSERT_NE(current, nullptr);
    EXPECT_EQ(current->snapshot.id, falcon::TaskId{12});
}

// 「当前任务」解析·卡片路径：卡片聚焦（FocusIn）后跟踪该卡片
TEST_F(DownloadPageTest, CurrentRecordFollowsFocusedCard)
{
    // 卡片路径只在「下载中」视图存在；已完成视图固定表格。
    page_->set_view_mode(DownloadViewMode::Downloading);
    auto active = snapshots({13});
    active.front().status = falcon::TaskStatus::Downloading;
    page_->update_tasks(active);
    page_->set_display_style(TaskDisplayStyle::Grid);

    // 找到 taskId==13 的卡片，直接投递 FocusIn（真实路径 = 点击聚焦）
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
// 设备间传输合成行（todo UI-D2D-001）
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

// 活动行归「下载中」、终态行归「已完成」：进度出现在下载列表的
// 「设备间传输」类别下（用户验收点）；方向 × 状态的状态文案与判定面一致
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

    // 「已完成」视图：终态传输行 + 任务行
    auto* table = page_->findChild<QTableWidget*>("taskTable");
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->rowCount(), 4);  // 1 任务 + 3 终态
    const int done_row = find_transfer_row(QStringLiteral("file-t-done.bin"));
    ASSERT_GE(done_row, 0);
    EXPECT_FALSE(table->item(done_row, 0)->data(Qt::UserRole).isValid());
    EXPECT_EQ(table->item(done_row, 4)->text(), QStringLiteral("已发送"));
    EXPECT_EQ(table->item(done_row, 7)->text(), QStringLiteral("设备间传输"));
    // 进度列仅进度条（原型 mini-progress）：数值挂 tooltip，无百分比文字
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
    // 大小列与非拒收的同尺寸行一致（格式化经同一入口），速度列始终为占位
    const int done_size_text_row = done_row;
    EXPECT_EQ(table->item(refused_row, 2)->text(),
              table->item(done_size_text_row, 2)->text());
    EXPECT_EQ(table->item(refused_row, 3)->text(), QStringLiteral("—"));

    // 「下载中」视图：活动传输行带实时进度
    page_->set_view_mode(DownloadViewMode::Downloading);
    // 任务行（Completed）被视图过滤，剩下 3 条活动传输行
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
    // 550/1000 → 55（向下取整），数值挂 tooltip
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

// 传输行在任务快照全量重建 / 视图切换后自动重挂（合成行不丢）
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

    // update_tasks 会整表重建：传输行必须重新挂上
    page_->update_tasks(snapshots({40, 41, 42}));
    EXPECT_GE(find_transfer_row(QStringLiteral("file-t-active.bin")), 0);

    // 视图往返（rerender 两条路径）也不丢
    page_->set_view_mode(DownloadViewMode::Completed);
    EXPECT_EQ(find_transfer_row(QStringLiteral("file-t-active.bin")), -1);
    page_->set_view_mode(DownloadViewMode::Downloading);
    EXPECT_GE(find_transfer_row(QStringLiteral("file-t-active.bin")), 0);
}

// 传输行右键「取消传输」：发 cancel 信号，携带该行传输 id（无任务 id）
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

    // 装配与弹出分离：测试直接查装配出的动作，不必真弹菜单
    // （QMenu::exec 在无头测试里起嵌套循环，offscreen 下拉会挂住）
    auto* menu = page_->build_transfer_context_menu(row);
    ASSERT_NE(menu, nullptr);
    const auto actions = menu->actions();
    ASSERT_EQ(static_cast<int>(actions.size()), 1);  // 传输行只有取消一项
    auto* cancel_action = actions.value(0);
    ASSERT_EQ(cancel_action->text(), QStringLiteral("取消传输"));
    EXPECT_TRUE(cancel_action->isEnabled());
    cancel_action->trigger();
    delete menu;

    ASSERT_EQ(cancelled.size(), 1);
    EXPECT_EQ(cancelled.first(), QStringLiteral("t-cancel-me"));
    EXPECT_TRUE(sent.isEmpty());  // 传输行走传输分支，不触达任务动作
}

// 终态传输行：「取消传输」置灰（daemon 侧同语义——终态无可取消的动作）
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

// 「发送到其他设备」由 daemon 模式开关门控，启用后发的是成品路径信号
TEST_F(DownloadPageTest, SendToDeviceActionGatedByDaemonMode)
{
    const QString save_path = QStringLiteral("/tmp/falcon-page-test/file-40.bin");

    // 进程内引擎模式（开关默认关）：菜单里不出现该项
    {
        QMenu scratch(page_.get());
        EXPECT_EQ(page_->append_send_to_device_action(scratch, save_path),
                  nullptr);
        EXPECT_EQ(static_cast<int>(scratch.actions().size()), 0);
    }

    // daemon 模式：动作挂上，触发后发的是成品文件路径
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

// ---- 任务右键菜单（ui-next task-context-menu / completed-context-menu 对照轮）----
// 装配/exec 分离（同 build_transfer_context_menu 惯例）：测试直查动作，
// 不 exec（无头环境 exec 起嵌套循环会挂住）

/// 按任务 id 求行号（select_id 同口径：第一列 UserRole）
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

/// 菜单内按文本找动作（子菜单不展开，只查顶层）
QAction* action_with_text(const QMenu& menu, const QString& text)
{
    for (auto* action : menu.actions()) {
        if (action->text() == text) {
            return action;
        }
    }
    return nullptr;
}

// 下载中菜单：「暂停下载」逐字对齐原型；无完成态项；「彻底删除」置灰
// （原型下载中菜单同款禁用）；「删除」不带「任务」后缀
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
    EXPECT_EQ(action_with_text(*menu, QStringLiteral("暂停")), nullptr);  // 旧短标签不再并存
    EXPECT_EQ(action_with_text(*menu, QStringLiteral("打开文件")), nullptr);
    const auto* del = action_with_text(*menu, QStringLiteral("删除"));
    ASSERT_NE(del, nullptr);
    EXPECT_EQ(action_with_text(*menu, QStringLiteral("删除任务")), nullptr);
    const auto* purge = action_with_text(*menu, QStringLiteral("彻底删除"));
    ASSERT_NE(purge, nullptr);
    EXPECT_FALSE(purge->isEnabled());
    delete menu;
}

// 已完成单选菜单：完成态项齐（打开文件/重命名/全选 Ctrl A），「删除」
// 与「彻底删除」均可用（原型完成态可直接彻底删除）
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

// 「重新下载」行右键（UI-RD-002 差异 42）：已完成行菜单含此项——发出
// 原链接 + 原保存目录（UI-DL-008 语义，MainWindow 同名不覆盖）；下载中行
// 不出该项。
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

// UIP-074：下载状态筛选用独立 objectName 的软底药丸，不再占用共享 #downloadState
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

// UIP-072：已完成视图不显示「节点」列，下载中视图才显示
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

// UIP-069：菜单项挂 14px 图标、删除项带 danger 属性，网格已完成菜单补「重新下载」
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

// 「移动文件到」（UI-RD-002 差异 43）：标签目录项 + 自定义路径…
// 默认目录（= 当前所在目录）勾选置灰；点「软件」发出 Software 目标；
// 自定义路径经注入桩取目标后发出，取消不发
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
    // 标签 + 路径副行（原型「软件 /Downloads/Software」形态）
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

    picker_result.clear(); // 取消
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

// 差异 42：已完成行菜单按原型顺序 彻底删除 → 移动文件到 → 复制下载链接
// （下载中行保持原序），表格与卡片两视图一致；设置变化在装配期一次生效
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

    // 下载中行：复制链接仍在彻底删除之前（原序不动）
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

// 差异 42：已完成多选真值下，未命中批量分支的行菜单底部（删除之后）出
// 「取消全选」，触发即清空选择——原型 ctx-menu 末项契约
TEST_F(DownloadPageTest, CompletedMultiSelectionMenuOffersClearSelectionAtEnd)
{
    page_->set_view_mode(DownloadViewMode::Completed);
    page_->set_display_style(TaskDisplayStyle::Table);
    page_->update_tasks(snapshots({1, 2, 3}));
    // 行 1 不在选中集、2/3 选中：右键行 1 不命中批量分支，但选中数是多选真值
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

// 已完成多选批量菜单：全选 / 取消全选（原型多选态契约）/ 删除选中 / 彻底
// 删除选中；触发「取消全选」清空选择，「全选」恢复全量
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

// QApplication 级 main（无显示环境回落 offscreen），与 theme/clipboard 测试同口径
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
