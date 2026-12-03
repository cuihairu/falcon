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

#include <rpc/aria2_snapshots.hpp>

#include <QAbstractItemView>
#include <QApplication>
#include <QItemSelectionModel>
#include <QTableWidget>
#include <gtest/gtest.h>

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

    std::unique_ptr<DownloadPage> page_;
};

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

} // namespace
} // namespace falcon::desktop

// QApplication 级 main（无显示环境回落 offscreen），与 theme/clipboard 测试同口径
int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-page-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
