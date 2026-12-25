/**
 * @file nas_tasks_dialog_test.cpp
 * @brief NAS task panel regression (todo NAS-014)
 *
 * 钉住设计方向：
 * - 面板只经 INasTaskClient 接口驱动；未授权设备拿到远端的拒绝时，
 *   拒绝文本出现在状态行，列表保持不变（不静默清空、不假成功）
 * - 列表展示 gid/状态/进度；暂停/继续/移除作用于选中项并回传 gid
 * - 动作完成后自动刷新；空列表有空态文案
 *
 * 自定义 main（QApplication 级，无 gtest_main）；与 device_picker 同口径。
 */

#include "dialogs/nas_tasks_dialog.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <gtest/gtest.h>

#include <memory>
#include <vector>

namespace falcon::desktop {
namespace {

/// Fake client: records calls and answers from scripted queues.
class FakeNasClient : public INasTaskClient {
public:
    NasTaskResult<std::vector<NasTaskEntry>> list_tasks() const override {
        ++list_calls;
        return list_result;
    }
    NasTaskResult<bool> pause_task(const QString& gid) const override {
        calls.emplace_back("pause", gid);
        return bool_result;
    }
    NasTaskResult<bool> resume_task(const QString& gid) const override {
        calls.emplace_back("resume", gid);
        return bool_result;
    }
    NasTaskResult<bool> remove_task(const QString& gid) const override {
        calls.emplace_back("remove", gid);
        return bool_result;
    }
    QString device_fingerprint() const override {
        return QStringLiteral("0123456789abcdef0123456789abcdef");
    }

    NasTaskResult<std::vector<NasTaskEntry>> list_result{
        std::vector<NasTaskEntry>{}, {}};
    NasTaskResult<bool> bool_result{true, {}};
    mutable int list_calls = 0;
    mutable std::vector<std::pair<QString, QString>> calls;
};

/// Run bodies inline so actions complete synchronously in tests.
void direct_runner(std::function<void()> body) { body(); }

class NasTasksDialogTest : public ::testing::Test {
protected:
    void SetUp() override {
        client_ = std::make_unique<FakeNasClient>();
        dialog_ = std::make_unique<NasTasksDialog>(
            QStringLiteral("home-nas"), client_.get(), direct_runner);
        // The ctor triggers an initial refresh through the runner.
        pump_events();
    }
    void TearDown() override {
        dialog_.reset();
        client_.reset();
    }

    static void pump_events() {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
    }

    QListWidget* task_list() const {
        return dialog_->findChild<QListWidget*>("taskList");
    }
    QLabel* status_label() const {
        return dialog_->findChild<QLabel*>("statusLabel");
    }
    QPushButton* button(const char* name) const {
        return dialog_->findChild<QPushButton*>(name);
    }

    void select_row(int row) {
        task_list()->setCurrentRow(row);
        pump_events();
    }

    std::unique_ptr<FakeNasClient> client_;
    std::unique_ptr<NasTasksDialog> dialog_;
};

TEST_F(NasTasksDialogTest, ListsTasksWithGidAndStatus) {
    client_->list_result = {{{
                                 {QStringLiteral("gid-1"),
                                  QStringLiteral("movie.mp4"),
                                  QStringLiteral("active"), 200, 50},
                                 {QStringLiteral("gid-2"),
                                  QStringLiteral("pack.zip"),
                                  QStringLiteral("paused"), 400, 400},
                             }},
                            {}};
    button("refreshButton")->click();
    pump_events();

    ASSERT_EQ(task_list()->count(), 2);
    EXPECT_TRUE(task_list()->item(0)->text().contains(QStringLiteral("movie.mp4")));
    EXPECT_TRUE(task_list()->item(1)->text().contains(QStringLiteral("paused")));
    EXPECT_EQ(task_list()->item(0)->data(Qt::UserRole + 1).toString(),
              QStringLiteral("gid-1"));
    EXPECT_EQ(status_label()->text(),
              QStringLiteral("共 2 个任务。"));
}

TEST_F(NasTasksDialogTest, PausePassesSelectedGidAndRefreshes) {
    client_->list_result = {{{
                                 {QStringLiteral("gid-1"),
                                  QStringLiteral("movie.mp4"),
                                  QStringLiteral("active"), 200, 50},
                             }},
                            {}};
    button("refreshButton")->click();
    pump_events();
    select_row(0);

    const int lists_before = client_->list_calls;
    button("pauseButton")->click();
    pump_events();

    ASSERT_EQ(client_->calls.size(), 1u);
    EXPECT_EQ(client_->calls.front().first, QStringLiteral("pause"));
    EXPECT_EQ(client_->calls.front().second, QStringLiteral("gid-1"));
    // 动作完成后自动刷新一次
    EXPECT_GT(client_->list_calls, lists_before);
}

TEST_F(NasTasksDialogTest, RefusedActionShowsRejectionText) {
    client_->list_result = {{{
                                 {QStringLiteral("gid-9"),
                                  QStringLiteral("secret.iso"),
                                  QStringLiteral("active"), 100, 10},
                             }},
                            {}};
    client_->bool_result = {false,
                            QStringLiteral("device not authorized (-32002)")};
    button("refreshButton")->click();
    pump_events();
    select_row(0);

    button("resumeButton")->click();
    pump_events();

    EXPECT_TRUE(status_label()->text().contains(
        QStringLiteral("-32002")));
    EXPECT_TRUE(status_label()->text().contains(
        QStringLiteral("被拒绝")));
    // 拒绝不清空任务列表
    ASSERT_EQ(task_list()->count(), 1);
}

TEST_F(NasTasksDialogTest, IdentityErrorSurfacesFromListCall) {
    client_->list_result = {std::vector<NasTaskEntry>{},
                            QStringLiteral("本机设备身份不可用；请先完成账号登录与设备绑定。")};
    button("refreshButton")->click();
    pump_events();

    EXPECT_TRUE(status_label()->text().contains(
        QStringLiteral("设备身份不可用")));
}

TEST_F(NasTasksDialogTest, FingerprintLabelShowsIdentity) {
    auto* label = dialog_->findChild<QLabel*>("fingerprintLabel");
    ASSERT_NE(label, nullptr);
    EXPECT_TRUE(label->text().contains(
        QStringLiteral("0123456789abcdef0123456789abcdef")));
}

TEST_F(NasTasksDialogTest, EmptyListShowsEmptyState) {
    client_->list_result = {std::vector<NasTaskEntry>{}, {}};
    button("refreshButton")->click();
    pump_events();

    ASSERT_EQ(task_list()->count(), 1);
    EXPECT_TRUE(task_list()->item(0)->text().contains(
        QStringLiteral("没有任务")));
    // 空态项不可选中
    EXPECT_FALSE(task_list()->item(0)->flags() & Qt::ItemIsSelectable);
}

} // namespace
} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-nas-tasks-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
