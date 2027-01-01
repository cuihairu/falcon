/**
 * @file completed_file_page_test.cpp
 * @brief UI-UX-003 completed file discovery Qt regression tests
 *
 * 隔离：XDG_CONFIG_HOME / APPDATA 指向临时目录。
 */

#include "pages/download_page.hpp"
#include "pages/my_library_page.hpp"
#include "services/media_nfo.hpp"

#include <QCheckBox>
#include <QElapsedTimer>
#include <QFile>

#include <rpc/rpc_snapshots.hpp>

#include <gtest/gtest.h>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTableWidget>
#include <QToolButton>

#include <string>
#include <vector>

namespace falcon::desktop {
namespace {

falcon::daemon::rpc::TaskSnapshot completed_task(falcon::TaskId id,
                                                 const std::string& path,
                                                 qint64 completed_at,
                                                 bool seeding = false)
{
    falcon::daemon::rpc::TaskSnapshot snap;
    snap.id = id;
    snap.status = falcon::TaskStatus::Completed;
    snap.output_path = path;
    snap.url = "https://example.invalid/" + path.substr(path.find_last_of("/\\") + 1);
    snap.total_bytes = 4096u;
    snap.completed_at = completed_at;
    snap.seeding_active = seeding;
    return snap;
}

QStringList pill_texts(QWidget& page)
{
    QStringList out;
    for (auto* button : page.findChildren<QPushButton*>("libraryCategoryButton")) {
        out << button->text();
    }
    return out;
}

QPushButton* find_button(QWidget& root, const QString& object_name)
{
    return root.findChild<QPushButton*>(object_name);
}

TEST(MediaNfoTest, ReadsMovieEpisodeAndIgnoresNestedFields) {
    auto movie = media::parse_nfo(R"(<movie><title>远星 &amp; 来信</title><year>2026</year>
        <actor><title>Other</title></actor><plot><![CDATA[观测站]]></plot>
        <uniqueid type="TMDB">123</uniqueid><uniqueid type="imdb">tt456</uniqueid></movie>)");
    ASSERT_TRUE(movie);
    EXPECT_EQ(movie->title, QStringLiteral("远星 & 来信"));
    EXPECT_EQ(movie->plot, QStringLiteral("观测站"));
    EXPECT_EQ(movie->year, 2026);
    EXPECT_EQ(movie->ids.at("tmdb"), "123");
    EXPECT_EQ(movie->ids.at("imdb"), "tt456");
    auto ep = media::parse_nfo("<episodedetails><showtitle>山野</showtitle><title>林海</title>"
                               "<season>0</season><episode>3</episode><year>?</year></episodedetails>");
    ASSERT_TRUE(ep);
    EXPECT_EQ(ep->show_title, QStringLiteral("山野"));
    EXPECT_EQ(ep->season, 0);
    EXPECT_EQ(ep->episode, 3);
    EXPECT_FALSE(ep->year);
}

TEST(MediaNfoTest, RejectsBadOrUntrustedDocuments) {
    EXPECT_FALSE(media::parse_nfo("<movie><title>Film</title>"));
    EXPECT_FALSE(media::parse_nfo("<movie><title>Film</title></movie><extra/>"));
    EXPECT_FALSE(media::parse_nfo("<movie><title> </title></movie>"));
    EXPECT_FALSE(media::parse_nfo("<movie><title>Film</title><plot><a/></plot></movie>"));
    EXPECT_FALSE(media::parse_nfo("<movie><title>" + QByteArray(513, 'x') + "</title></movie>"));
    EXPECT_FALSE(media::parse_nfo("<html><title>Not NFO</title></html>"));
    EXPECT_FALSE(media::parse_nfo(QByteArray(media::max_nfo_bytes + 1, ' ')));
    EXPECT_FALSE(media::parse_nfo(R"(<!DOCTYPE movie [<!ENTITY x SYSTEM "file:///missing">]>
        <movie><title>&x;</title></movie>)"));
}

TEST(MediaNfoTest, LocalSwitchControlsMultiDotSidecarAndKeepsFileName) {
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    QFile video(dir.filePath("Film.2026.mkv"));
    ASSERT_TRUE(video.open(QIODevice::WriteOnly));
    video.close();
    EXPECT_FALSE(media::read_sidecar(video.fileName()));
    QFile sidecar(dir.filePath("Film.2026.nfo"));
    ASSERT_TRUE(sidecar.open(QIODevice::WriteOnly));
    const QByteArray data("<movie><title>远星来信</title></movie>");
    ASSERT_EQ(sidecar.write(data), data.size());
    sidecar.close();
    ASSERT_TRUE(media::read_sidecar(video.fileName()));
    proto::MyLibraryPage page(nullptr, dir.filePath("storage"));
    page.show();
    page.update_tasks({completed_task(4, video.fileName().toStdString(), 100)});
    auto* local = page.findChild<QCheckBox*>("libraryReadNfo");
    ASSERT_NE(local, nullptr);
    EXPECT_TRUE(local->isHidden());
    for (auto* pill : page.findChildren<QPushButton*>("libraryCategoryButton"))
        if (pill->text().startsWith(QStringLiteral("片库"))) pill->click();
    ASSERT_FALSE(local->isHidden());
    const bool original = local->isChecked();
    local->setChecked(true);
    const auto has_title = [&] {
        for (auto* label : page.findChildren<QLabel*>("sectionTitle"))
            if (label->isVisible() && label->accessibleName().contains(QStringLiteral("远星来信"))
                && label->accessibleName().contains("Film.2026.mkv")) return true;
        return false;
    };
    QElapsedTimer timer;
    timer.start();
    while (!has_title() && timer.elapsed() < 3000) QApplication::processEvents();
    EXPECT_TRUE(has_title());
    local->setChecked(false);
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_FALSE(has_title());
    local->setChecked(original);
}

TEST(CompletedFilePageTest, MediaRowsEmitOriginalAudioAndVideoPathsOnly) {
    proto::MyLibraryPage page;
    QStringList paths;
    QObject::connect(&page, &proto::MyLibraryPage::play_requested, &page,
                     [&](const QString& path) { paths << path; });
    page.update_tasks({completed_task(100, "/downloads/Film.2026.mkv", 300),
                       completed_task(101, "/music/Concert.flac", 200),
                       completed_task(102, "/docs/File.pdf", 100)});
    for (auto* button : page.findChildren<QPushButton*>())
        if (button->text() == QStringLiteral("播放")) button->click();
    paths.sort();
    EXPECT_EQ(paths, QStringList({"/downloads/Film.2026.mkv", "/music/Concert.flac"}));
    EXPECT_EQ(page.findChildren<QPushButton*>("copyLibraryPathButton").size(), 3);
}

TEST(CompletedFilePageTest, MyLibraryClassifiesMultiSuffixDuplicatePathsAndCopiesFullPath) {
    proto::MyLibraryPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();

    const std::vector<falcon::daemon::rpc::TaskSnapshot> snapshots{
        completed_task(1u, "/home/Downloads/a.zip", 1000),
        completed_task(2u, "/home/Downloads/b.tar.gz", 2000),
        completed_task(3u, "/home/Downloads/c.iso", 3000),
        completed_task(4u, "/home/Downloads/d.unknown", 4000),
        completed_task(5u, "/mnt/nas/alpha/same.zip", 5000),
        completed_task(6u, "/archive/beta/same.zip", 6000, true),
    };
    page.update_tasks(snapshots);
    QApplication::processEvents();

    const auto pills = pill_texts(page);
    EXPECT_TRUE(pills.contains(QStringLiteral("全部 6"))) << pills.join(',').toStdString();
    EXPECT_TRUE(pills.contains(QStringLiteral("压缩包 4"))) << pills.join(',').toStdString();
    EXPECT_TRUE(pills.contains(QStringLiteral("镜像 1"))) << pills.join(',').toStdString();
    EXPECT_TRUE(pills.contains(QStringLiteral("资料 1"))) << pills.join(',').toStdString();

    // 按完成时间倒序，首条为最新完成记录且保留做种标识
    const auto rows = page.findChildren<QWidget*>("libraryRow");
    ASSERT_EQ(rows.size(), 6);
    const auto first_labels = rows.first()->findChildren<QLabel*>();
    bool saw_beta_name = false;
    bool saw_seed = false;
    for (auto* label : first_labels) {
        if (label->text().contains(QStringLiteral("beta/same.zip"))) {
            saw_beta_name = true;
            EXPECT_EQ(label->toolTip(), QStringLiteral("/archive/beta/same.zip"));
        }
        if (label->text().contains(QStringLiteral("做种中"))) saw_seed = true;
    }
    EXPECT_TRUE(saw_beta_name);
    EXPECT_TRUE(saw_seed);

    bool saw_alpha_name = false;
    for (auto* row : rows) {
        for (auto* label : row->findChildren<QLabel*>()) {
            if (label->text().contains(QStringLiteral("alpha/same.zip"))) {
                saw_alpha_name = true;
            }
        }
    }
    EXPECT_TRUE(saw_alpha_name);

    auto* locate = page.findChild<QPushButton*>("libraryGhostAction");
    ASSERT_NE(locate, nullptr);
    EXPECT_EQ(locate->text(), QStringLiteral("打开文件夹"));
    auto* copy_path = find_button(page, "copyLibraryPathButton");
    ASSERT_NE(copy_path, nullptr);
    EXPECT_EQ(copy_path->toolTip(), QStringLiteral("/archive/beta/same.zip"));
    copy_path->click();
    QApplication::processEvents();
    ASSERT_NE(QApplication::clipboard(), nullptr);
    EXPECT_EQ(QApplication::clipboard()->text(), QStringLiteral("/archive/beta/same.zip"));
}

TEST(CompletedFilePageTest, DownloadPageCompletedEmptyStateHasOnlyTwoActions) {
    DownloadPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();
    page.set_view_mode(DownloadViewMode::Completed);
    page.update_tasks({});
    QApplication::processEvents();

    auto* title = page.findChild<QLabel*>("emptyStateTitle");
    ASSERT_NE(title, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("暂无完成记录"));
    auto* filter = page.findChild<QLineEdit*>();
    ASSERT_NE(filter, nullptr);
    EXPECT_TRUE(filter->isHidden());
    auto* more = page.findChild<QPushButton*>("moreButton");
    if (more) EXPECT_TRUE(more->isHidden());
    auto* primary = find_button(page, "primaryButton");
    auto* secondary = find_button(page, "secondaryButton");
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(secondary, nullptr);
    EXPECT_EQ(primary->text(), QStringLiteral("新建下载"));
    EXPECT_EQ(secondary->text(), QStringLiteral("查看下载任务"));
    EXPECT_FALSE(secondary->isHidden());
    auto* table = page.findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    EXPECT_FALSE(table->isVisible());  // 内容栈切到空态页，表头与表格一并隐藏
    EXPECT_TRUE(title->isVisible());

    secondary->click();
    EXPECT_EQ(page.view_mode(), DownloadViewMode::Downloading);
}

TEST(CompletedFilePageTest, EmptyDownloadQueueOffersNewDownloadAndResourceSearch) {
    DownloadPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();
    page.set_view_mode(DownloadViewMode::Downloading);
    page.update_tasks({});
    QApplication::processEvents();

    auto* title = page.findChild<QLabel*>("emptyStateTitle");
    ASSERT_NE(title, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("还没有下载任务"));
    for (const char* name : {"downloadFilter", "downloadFilterBar", "downloadBatchButton",
                             "viewSegmented"}) {
        const auto* toolbar = page.findChild<QWidget*>(name);
        ASSERT_NE(toolbar, nullptr) << name;
        EXPECT_TRUE(toolbar->isHidden()) << name;
    }
    auto* primary = find_button(page, "primaryButton");
    auto* secondary = find_button(page, "secondaryButton");
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(secondary, nullptr);
    EXPECT_EQ(primary->text(), QStringLiteral("新建下载"));
    EXPECT_EQ(secondary->text(), QStringLiteral("资源搜索"));
    EXPECT_FALSE(secondary->isHidden());

    int new_task_count = 0;
    int discovery_count = 0;
    QObject::connect(&page, &DownloadPage::new_task_requested,
                     [&]() { ++new_task_count; });
    QObject::connect(&page, &DownloadPage::discovery_requested,
                     [&]() { ++discovery_count; });
    primary->click();
    secondary->click();
    EXPECT_EQ(new_task_count, 1);
    EXPECT_EQ(discovery_count, 1);

    // With a task present, a non-matching filter keeps the toolbar and offers
    // only "Clear Filter" to recover.
    auto downloading = completed_task(3u, "/home/Downloads/x.zip", 1000);
    downloading.status = falcon::TaskStatus::Downloading;
    page.update_tasks({downloading});
    QApplication::processEvents();
    page.set_text_filter(QStringLiteral("not-present"));
    QApplication::processEvents();
    EXPECT_FALSE(page.findChild<QLineEdit*>("downloadFilter")->isHidden());
    EXPECT_FALSE(page.findChild<QWidget*>("downloadFilterBar")->isHidden());
    EXPECT_EQ(title->text(), QStringLiteral("没有匹配的任务"));
    EXPECT_EQ(primary->text(), QStringLiteral("清除筛选"));
    EXPECT_TRUE(secondary->isHidden());
    primary->click();
    QApplication::processEvents();
    auto* table = page.findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    EXPECT_GE(table->rowCount(), 1);
}

TEST(CompletedFilePageTest, DownloadPageFilteredCompletedEmptyKeepsFilterAndClear) {
    DownloadPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();
    page.set_view_mode(DownloadViewMode::Completed);
    page.update_tasks({completed_task(9u, "/home/Downloads/mint.iso", 1234)});
    QApplication::processEvents();
    page.set_text_filter(QStringLiteral("not-present"));
    QApplication::processEvents();

    auto* filter = page.findChild<QLineEdit*>();
    ASSERT_NE(filter, nullptr);
    EXPECT_FALSE(filter->isHidden());
    auto* title = page.findChild<QLabel*>("emptyStateTitle");
    ASSERT_NE(title, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("没有匹配的任务"));
    auto* primary = find_button(page, "primaryButton");
    auto* secondary = find_button(page, "secondaryButton");
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(secondary, nullptr);
    EXPECT_EQ(primary->text(), QStringLiteral("清除筛选"));
    EXPECT_TRUE(secondary->isHidden());
    primary->click();
    QApplication::processEvents();
    auto* table = page.findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->rowCount(), 1);
}

TEST(CompletedFilePageTest, DownloadPageCompletedActionsSharePathAndFolderLabels) {
    DownloadPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();
    page.set_view_mode(DownloadViewMode::Completed);
    page.update_tasks({completed_task(10u, "/home/Downloads/mint.iso", 1234)});
    QApplication::processEvents();

    auto* table = page.findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 1);
    auto* name = table->item(0, 0);
    ASSERT_NE(name, nullptr);
    EXPECT_TRUE(name->toolTip().contains(QStringLiteral("/home/Downloads/mint.iso")));

    auto* folder = find_button(page, "openCompletedButton");
    ASSERT_NE(folder, nullptr);
    EXPECT_EQ(folder->text(), QStringLiteral("打开文件夹"));
    EXPECT_GE(folder->minimumWidth(), 105);
    EXPECT_TRUE(folder->toolTip().contains(QStringLiteral("/home/Downloads")));

    auto* more = page.findChild<QToolButton*>("completedMoreButton");
    ASSERT_NE(more, nullptr);
    ASSERT_NE(more->menu(), nullptr);
    auto* copy_path = page.findChild<QAction*>("copyCompletedPathAction");
    ASSERT_NE(copy_path, nullptr);
    EXPECT_EQ(copy_path->toolTip(), QStringLiteral("/home/Downloads/mint.iso"));
    auto* publish = page.findChild<QAction*>("publishCompletedAction");
    ASSERT_NE(publish, nullptr);
    EXPECT_EQ(publish->text(), QStringLiteral("发布"));
}

} // namespace
} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir config_root;
    if (!config_root.isValid()) return 1;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    qputenv("XDG_DATA_HOME", config_root.path().toUtf8());
#ifdef _WIN32
    qputenv("APPDATA", config_root.path().toUtf8());
#else
    qputenv("HOME", config_root.path().toUtf8());
#endif
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName("FalconTest");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config_root.path());
    QStandardPaths::setTestModeEnabled(true);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
