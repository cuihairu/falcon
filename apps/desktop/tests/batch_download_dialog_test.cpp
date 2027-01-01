#include "dialogs/batch_download_dialog.hpp"
#include "services/download_service.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QThread>

namespace falcon::desktop {
namespace {
class BatchBackend final : public IDownloadBackend {
public:
    AddTaskResult add_task(const std::string& url, const DownloadOptions& options, bool) override
    {
        calls.push_back(options);
        if (url.find("/retry") != std::string::npos && ++attempts == 1)
            return {false, 0, "output exists"};
        if (url.find("/unknown") != std::string::npos)
            return {false, 0, "private transport error", true};
        if (url.find("/throw") != std::string::npos)
            throw std::runtime_error("sensitive signed link");
        return {true, static_cast<TaskId>(calls.size() + 20), {}};
    }
    bool pause_task(TaskId) override { return true; }
    bool resume_task(TaskId) override { return true; }
    bool remove_task(TaskId) override { return true; }
    std::size_t remove_finished_tasks() override { return 0; }
    bool set_priority(TaskId, TaskPriority) override { return true; }
    void apply_global_settings(std::size_t, std::size_t, std::size_t) override {}
    std::vector<daemon::rpc::TaskSnapshot> fetch_tasks() override { return {}; }
    std::optional<daemon::rpc::GlobalStats> fetch_stats() override { return std::nullopt; }
    std::vector<DownloadOptions> calls;
    int attempts = 0;
};

class BatchDialogTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        auto fake = std::make_unique<BatchBackend>();
        backend = fake.get();
        service = std::make_unique<DownloadService>(std::move(fake), "");
        service->start();
        DownloadOptions defaults;
        defaults.output_directory = QDir::tempPath().toStdString();
        defaults.referer = "private";
        defaults.headers["Cookie"] = "secret";
        dialog = std::make_unique<BatchDownloadDialog>(service.get(), defaults, QStringList{});
        table = dialog->findChild<QTableWidget*>("batchPreview");
        text = dialog->findChild<QPlainTextEdit*>("batchLinks");
        submit = dialog->findChild<QPushButton*>("primaryButton");
        ASSERT_TRUE(table && text && submit);
        dialog->show();
        QApplication::processEvents();
    }
    bool finished()
    {
        QElapsedTimer timer;
        timer.start();
        while (!table->isEnabled() && timer.elapsed() < 3000) {
            QApplication::processEvents();
            QThread::msleep(1);
        }
        return table->isEnabled();
    }
    BatchBackend* backend = nullptr;
    std::unique_ptr<DownloadService> service;
    std::unique_ptr<BatchDownloadDialog> dialog;
    QTableWidget* table = nullptr;
    QPlainTextEdit* text = nullptr;
    QPushButton* submit = nullptr;
};

TEST_F(BatchDialogTest, TenEntriesCreateSevenAndKeepDuplicateRows)
{
    text->setPlainText("https://a.test/file.iso\nhttps://b.test/file.iso\nhttps://a.test/file.iso\n"
                       "invalid\nhttps://b.test/file.iso\nhttps://a.test/a.zip\n"
                       "https://a.test/b.txt\nhttps://a.test/c.pdf\nhttps://a.test/d.mp4\nhttps://a.test/e");
    ASSERT_EQ(table->rowCount(), 10);
    EXPECT_EQ(table->item(1, 0)->text(), "file (2).iso");
    EXPECT_TRUE(table->item(1, 2)->text().endsWith("file (2).iso"));
    table->setCurrentCell(1, 0);
    auto* selected = dialog->findChild<QLineEdit*>("batchSelectedPath");
    ASSERT_TRUE(selected);
    EXPECT_EQ(selected->text(), table->item(1, 2)->text());
    EXPECT_TRUE(submit->text().contains("7"));
    submit->click();
    ASSERT_TRUE(finished());
    EXPECT_FALSE(submit->isEnabled());
    EXPECT_TRUE(table->item(9, 3)->text().contains("#27"));
    service->stop();
    ASSERT_EQ(backend->calls.size(), 7u);
    EXPECT_EQ(backend->calls[1].output_filename, "file (2).iso");
    EXPECT_FALSE(backend->calls[1].overwrite_existing);
    EXPECT_TRUE(backend->calls[1].referer.empty());
    EXPECT_TRUE(backend->calls[1].headers.empty());
}

TEST_F(BatchDialogTest, ChangingDestinationOrAppendingTextKeepsExclusionsAndGroup)
{
    auto* group = dialog->findChild<QComboBox*>("batchGroup");
    auto* dir = dialog->findChild<QLineEdit*>("batchDirectory");
    auto* selected = dialog->findChild<QLineEdit*>("batchSelectedPath");
    ASSERT_TRUE(group && dir && selected);
    text->setPlainText("https://a.test/1.mp4\nhttps://a.test/2.mp4\nhttps://a.test/3.zip");
    group->setCurrentText(table->item(0, 1)->text());
    table->item(1, 0)->setCheckState(Qt::Unchecked);
    dir->setText(QDir::tempPath() + "/selected");
    EXPECT_TRUE(selected->text().contains("selected"));
    EXPECT_TRUE(table->isRowHidden(2));
    EXPECT_EQ(table->item(1, 0)->checkState(), Qt::Unchecked);
    text->appendPlainText("https://a.test/4.zip");
    EXPECT_TRUE(table->isRowHidden(3));
    EXPECT_EQ(table->item(1, 0)->checkState(), Qt::Unchecked);
    submit->click();
    ASSERT_TRUE(finished());
    service->stop();
    ASSERT_EQ(backend->calls.size(), 1u);
    EXPECT_EQ(backend->calls.front().output_filename, "1.mp4");
}

TEST_F(BatchDialogTest, RetryNeverReplaysSuccessOrUnknown)
{
    text->setPlainText("https://a.test/retry\nhttps://a.test/success\n"
                       "https://a.test/unknown\nhttps://a.test/throw");
    submit->click();
    ASSERT_TRUE(finished());
    EXPECT_TRUE(submit->text().contains("1"));
    EXPECT_FALSE(table->item(3, 3)->text().contains("sensitive"));
    submit->click();
    ASSERT_TRUE(finished());
    EXPECT_FALSE(submit->isEnabled());
    service->stop();
    EXPECT_EQ(backend->calls.size(), 5u);
    EXPECT_EQ(backend->attempts, 2);
}

TEST_F(BatchDialogTest, RejectsInvalidNamesSchemesAndOversizedLists)
{
    text->setPlainText("https://a.test/%2Fescape\nhttps://a.test/..\nfile:///tmp/a\n"
                       "https://user:pass@a.test/name\nhttps://a.test/aux.zip\nhttps://a.test/a%5Cb");
    for (int i = 0; i < table->rowCount(); ++i)
        EXPECT_NE(table->item(i, 0)->checkState(), Qt::Checked) << i;
    EXPECT_FALSE(submit->isEnabled());
    text->setPlainText(QStringLiteral("https://a.test/a\n").repeated(501));
    EXPECT_FALSE(submit->isEnabled());
    EXPECT_EQ(table->rowCount(), 0);
    text->setPlainText("https://a.test/name");
    dialog->findChild<QLineEdit*>("batchDirectory")->setText("relative");
    EXPECT_FALSE(submit->isEnabled());
}

TEST_F(BatchDialogTest, FilterAndCancelBothExcludeQueuedItems)
{
    text->setPlainText("https://a.test/movie.mp4\nhttps://a.test/a.zip\nhttps://a.test/b.zip");
    auto* group = dialog->findChild<QComboBox*>("batchGroup");
    ASSERT_NE(group, nullptr);
    group->setCurrentText(table->item(1, 1)->text());
    EXPECT_TRUE(table->isRowHidden(0));
    submit->click();
    static_cast<QDialog*>(dialog.get())->reject();
    ASSERT_TRUE(finished());
    service->stop();
    ASSERT_EQ(backend->calls.size(), 1u);
    EXPECT_EQ(backend->calls.front().output_filename, "a.zip");
}
} // namespace
} // namespace falcon::desktop
