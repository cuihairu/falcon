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
