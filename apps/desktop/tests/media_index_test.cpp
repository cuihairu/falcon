#include "services/media_catalog.hpp"
#include "dialogs/media_details_dialog.hpp"
#include "pages/cinema_page.hpp"
#include "pages/my_library_page.hpp"
#include <QComboBox>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>

#include <gtest/gtest.h>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSettings>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>

namespace falcon::desktop::media {
namespace {

class MediaIndexTest : public ::testing::Test {
protected:
    QTemporaryDir dir;
    ScanRequest request;

    void SetUp() override
    {
        ASSERT_TRUE(dir.isValid());
        request.storage = dir.filePath("data");
        request.roots = {dir.filePath("Videos")};
        ASSERT_TRUE(QDir().mkpath(request.roots.front()));
    }

    QString write(QString name, const QByteArray& data = "test media")
    {
        const auto path = dir.filePath("Videos/" + name);
        EXPECT_TRUE(QDir().mkpath(QFileInfo(path).absolutePath()));
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly));
        EXPECT_EQ(file.write(data), data.size());
        return path;
    }
};

TEST_F(MediaIndexTest, KeepsNamesTasksAndOfflineVolumesIndependent)
{
    const auto a = write("A/Clip.mkv");
    const auto b = write("B/Clip.mkv");
    write("B/Clip.mkv.part");
    write("B/unfinished.mp4.falcon");
    write(".falcon-trash/deleted.mkv");
    write("B/Clip.nfo", "<movie><title>Remarkable</title></movie>");
    request.roots << dir.filePath("Videos/B");
    request.completed = {a, a};
    auto initial = scan(request);
    ASSERT_TRUE(initial.error.isEmpty()) << initial.error.toStdString();
    ASSERT_EQ(initial.files.size(), 2);
    EXPECT_EQ(initial.updated, 2);
    for (const auto& item : initial.files) {
        EXPECT_TRUE(item.available);
        EXPECT_EQ(item.downloaded, item.path == a);
        EXPECT_EQ(item.identified, item.path == b);
        EXPECT_EQ(item.matches("remark"), item.path == b);
        EXPECT_TRUE(item.matches("clip"));
    }
    EXPECT_NE(initial.files[0].group_key(), initial.files[1].group_key());
    request.completed.clear();
    const auto next = scan(request);
    EXPECT_EQ(next.updated, 0);
    ASSERT_EQ(next.files.size(), 2);
    ASSERT_TRUE(QDir(dir.path()).rename("Videos", "disconnected"));
    auto offline = scan(request);
    ASSERT_EQ(offline.files.size(), 2);
    EXPECT_EQ(offline.offline_roots.size(), 2);
    for (const auto& item : offline.files) {
        EXPECT_FALSE(item.available);
        EXPECT_EQ(item.matches("Remarkable"), item.path == b);
    }
    ASSERT_TRUE(QDir(dir.path()).rename("disconnected", "Videos"));
    const auto online = scan(request);
    ASSERT_EQ(online.files.size(), 2);
    EXPECT_TRUE(online.files[0].available && online.files[1].available);
    request.roots.clear();
    const auto retained = scan(request);
    ASSERT_EQ(retained.files.size(), 1);
    EXPECT_EQ(retained.files.first().path, a);
    QFile original(b);
    ASSERT_TRUE(original.open(QIODevice::ReadOnly));
    EXPECT_EQ(original.readAll(), "test media");
}

TEST_F(MediaIndexTest, CachesBoundedPosterAndOnlyUsesFolderMetadataForSingleMovie)
{
    write("Feature.mkv");
    write("movie.nfo", "<movie><title>Title</title><year>2025</year></movie>");
    const auto poster = dir.filePath("Videos/poster.png");
    QImage source(800, 1200, QImage::Format_RGB32);
    source.fill(Qt::darkCyan);
    ASSERT_TRUE(source.save(poster));
    const auto initial = scan(request);
    ASSERT_EQ(initial.files.size(), 1);
    const auto movie = initial.files.front();
    EXPECT_EQ(movie.title(), "Title");
    EXPECT_EQ(movie.caption(), "2025");
    ASSERT_FALSE(movie.poster_key.isEmpty());
    auto image = load_poster(request.storage, movie.poster_key);
    EXPECT_EQ(image.size(), QSize(360, 540));
    EXPECT_TRUE(load_poster(request.storage, "../index").isNull());
    QFile unrelated(QDir(request.storage).filePath("art/local.png"));
    ASSERT_TRUE(unrelated.open(QIODevice::WriteOnly));
    unrelated.close();
    request.clear_art = true;
    EXPECT_TRUE(scan(request).error.isEmpty());
    EXPECT_TRUE(load_poster(request.storage, movie.poster_key).isNull());
    EXPECT_TRUE(unrelated.exists());
    EXPECT_TRUE(QFile::exists(poster));
    request.clear_art = false;
    EXPECT_EQ(scan(request).files.front().poster_key, movie.poster_key);
    write("Another.mkv");
    const auto split = scan(request);
    ASSERT_EQ(split.files.size(), 2);
    for (const auto& item : split.files) {
        EXPECT_TRUE(item.poster_key.isEmpty());
        if (item.path.endsWith("Another.mkv")) EXPECT_FALSE(item.identified);
    }
    EXPECT_TRUE(QFile::exists(poster));
}

TEST_F(MediaIndexTest, SeasonsRemainDistinctFromOtherShowsAndGroupMovieVersionsById)
{
    write("SciFi/Season 01/Strange.World.S01E02.mkv");
    write("SciFi/S2/Strange.World.S02E01.mp4");
    write("Other/Strange.World.S02E01.mp4");
    for (const auto& format : {QString("DVD"), QString("4K")}) {
        write(format + "/Cinema.mkv");
        write(format + "/Cinema.nfo", "<movie><title>Cinema</title><uniqueid type=\"tmdb\">9</uniqueid></movie>");
    }
    const auto initial = scan(request);
    ASSERT_EQ(initial.files.size(), 5);
    QSet<QString> shows, movies;
    for (const auto& file : initial.files) {
        if (file.identified) movies.insert(file.group_key());
        else {
            EXPECT_EQ(file.title(), "Strange World");
            EXPECT_TRUE(file.matches("S02E01") || file.matches("S01E02"));
            shows.insert(file.group_key());
        }
    }
    EXPECT_EQ(shows.size(), 2);
    EXPECT_EQ(movies.size(), 1);
    request.local = false;
    const auto raw = scan(request);
    for (const auto& file : raw.files) {
        EXPECT_TRUE(file.info.show_title.isEmpty());
        EXPECT_FALSE(file.identified);
        EXPECT_TRUE(file.info.ids.empty());
    }
}

TEST_F(MediaIndexTest, CancelAndUnknownSchemaKeepPriorIndexIntact)
{
    write("First.mkv");
    ASSERT_EQ(scan(request).files.size(), 1);
    write("Second.mp4");
    request.cancelled->store(true);
    EXPECT_TRUE(scan(request).cancelled);
    QFile data(dir.filePath("data/index.json"));
    ASSERT_TRUE(data.open(QIODevice::ReadOnly));
    EXPECT_FALSE(data.readAll().contains("Second.mp4"));
    data.close();
    request.cancelled->store(false);
    ASSERT_EQ(scan(request).files.size(), 2);
    ASSERT_TRUE(data.open(QIODevice::WriteOnly));
    const QByteArray unknown = R"({"schema":999,"files":[]})";
    ASSERT_EQ(data.write(unknown), unknown.size());
    data.close();
    EXPECT_FALSE(scan(request).error.isEmpty());
    ASSERT_TRUE(data.open(QIODevice::ReadOnly));
    EXPECT_EQ(data.readAll(), unknown);
}

bool wait_for_index(Catalog& catalog)
{
    QElapsedTimer timeout;
    timeout.start();
    while (catalog.busy() && timeout.elapsed() < 5000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    return !catalog.busy() && catalog.snapshot().error.isEmpty();
}

TEST_F(MediaIndexTest, BackgroundCatalogCoalescesPollsAndDropsRevokedResults)
{
    QSettings config;
    const auto old = config.value("library/roots");
    const auto local = config.value("library/readNfo");
    const auto path = write("Video.mkv");
    write("Video.nfo", "<movie><title>Local</title></movie>");
    Catalog catalog(nullptr, request.storage);
    catalog.set_roots(request.roots);
    catalog.set_local(true);
    catalog.cancel();
    EXPECT_TRUE(catalog.snapshot().cancelled);
    catalog.rescan();
    EXPECT_TRUE(wait_for_index(catalog));
    if (const auto* item = catalog.find(path)) EXPECT_EQ(item->title(), "Local");
    else ADD_FAILURE();
    catalog.set_completed({path, path});
    EXPECT_TRUE(wait_for_index(catalog));
    catalog.set_completed({path});
    EXPECT_FALSE(catalog.busy());
    catalog.rescan(true);
    catalog.set_local(false);
    EXPECT_EQ(catalog.find(path), nullptr);
    EXPECT_TRUE(wait_for_index(catalog));
    if (const auto* item = catalog.find(path)) EXPECT_FALSE(item->identified);
    else ADD_FAILURE();
    config.setValue("library/roots", old);
    config.setValue("library/readNfo", local);
}


void process_ui()
{
    QApplication::processEvents();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
}

QPushButton* action(QWidget& parent, const QString& text)
{
    for (auto* b : parent.findChildren<QPushButton*>())
        if (b->text() == text && !b->isHidden()) return b;
    return nullptr;
}

TEST_F(MediaIndexTest, WallSupportsEmptyStateFiltersLibrarySearchAndBackNavigation)
{
    QSettings().remove("library");
    proto::MyLibraryPage page(nullptr, request.storage);
    page.resize(752, 540);
    page.show();
    auto* wall = action(page, "片库海报墙");
    ASSERT_TRUE(wall);
    wall->click();
    auto* catalog = page.findChild<Catalog*>();
    ASSERT_TRUE(catalog);
    ASSERT_TRUE(wait_for_index(*catalog));
    process_ui();
    ASSERT_NE(action(page, "管理片库目录"), nullptr);
    write("Films/Film.mp4");
    write("Films/Film.nfo", "<movie><title>Other</title><year>2021</year></movie>");
    write("Films/Unknown.mp4");
    write("Shows/First.S01E01.mp4");
    write("Shows/First.S02E01.mp4");
    catalog->set_roots({dir.filePath("Videos/Films"), dir.filePath("Videos/Shows")});
    ASSERT_TRUE(wait_for_index(*catalog));
    auto* cinema = page.findChild<proto::CinemaPage*>();
    ASSERT_TRUE(cinema && cinema->isVisible());
    auto count = [&] {
        process_ui();
        int visible = 0;
        for (auto* b : cinema->findChildren<QAbstractButton*>("cinemaTile"))
            if (b->isVisible()) ++visible;
        return visible;
    };
    EXPECT_EQ(count(), 3);
    auto* libraries = cinema->findChild<QComboBox*>("cinemaLibraries");
    auto* search = cinema->findChild<QLineEdit*>();
    ASSERT_TRUE(search && libraries);
    libraries->setCurrentIndex(libraries->findText("Films"));
    EXPECT_EQ(count(), 2);
    search->setText("2021");
    EXPECT_EQ(count(), 1);
    search->setText("first");
    EXPECT_EQ(count(), 0);
    auto* clear = action(page, "清除筛选");
    ASSERT_TRUE(clear);
    clear->click();
    EXPECT_EQ(count(), 3);
    for (const auto& filter : {QString("电视剧"), QString("电影"), QString("待识别")}) {
        auto* button = action(*cinema, filter);
        ASSERT_TRUE(button);
        button->click();
        EXPECT_EQ(count(), filter == "电视剧" ? 1 : 2);
    }
    auto* back = action(page, "‹ 我的资源");
    ASSERT_TRUE(back);
    back->click();
    EXPECT_FALSE(cinema->isVisible());
    EXPECT_TRUE(wall->isVisible());
    QSettings().remove("library");
}

TEST_F(MediaIndexTest, DetailPlaysExactSelectedVersionAndOrdersSeasons)
{
    const auto first = write("Series.S01E01.mp4");
    const auto next = write("Series.S02E01.mp4");
    const auto last = write("Series.S02E02.mp4");
    auto result = scan(request);
    ASSERT_EQ(result.files.size(), 3);
    Catalog catalog(nullptr, request.storage);
    MediaDetailsDialog dialog(result.files, &catalog);
    dialog.show();
    QString played;
    QObject::connect(&dialog, &MediaDetailsDialog::play_requested, &dialog,
                     [&](const QString& path) { played = path; });
    auto* seasons = dialog.findChild<QComboBox*>("mediaSeasons");
    auto* versions = dialog.findChild<QListWidget*>("mediaVersions");
    ASSERT_TRUE(seasons && versions);
    ASSERT_EQ(seasons->count(), 2);
    EXPECT_EQ(versions->count(), 1);
    seasons->setCurrentIndex(1);
    ASSERT_EQ(versions->count(), 2);
    versions->setCurrentRow(1);
    auto* play = action(dialog, "播放");
    ASSERT_TRUE(play);
    play->click();
    EXPECT_EQ(played, last);
    EXPECT_TRUE(QFile::exists(first) && QFile::exists(next));

    QList<Entry> versions_list;
    for (const auto& file : {first, next}) {
        Entry item;
        item.path = file;
        item.available = file != first;
        item.info.title = "Best movie";
        versions_list.append(item);
    }
    MediaDetailsDialog movie(versions_list, &catalog);
    movie.show();
    QObject::connect(&movie, &MediaDetailsDialog::play_requested, &movie,
                     [&](const QString& path) { played = path; });
    auto* choices = movie.findChild<QListWidget*>("mediaVersions");
    auto* watch = action(movie, "播放");
    ASSERT_TRUE(choices && watch);
    EXPECT_EQ(choices->currentRow(), 1);
    choices->setCurrentRow(0);
    EXPECT_FALSE(watch->isEnabled());
    choices->setCurrentRow(1);
    watch->click();
    EXPECT_EQ(played, next);
}

TEST_F(MediaIndexTest, RemoteTaskPathsAreNeverScannedLocally)
{
    QSettings().remove("library");
    const auto path = write("local.mp4");
    write("local.nfo", "<movie><title>Confidential film</title></movie>");
    proto::MyLibraryPage page(nullptr, request.storage);
    page.set_local_downloads(false);
    daemon::rpc::TaskSnapshot remote;
    remote.id = 1;
    remote.status = TaskStatus::Completed;
    remote.output_path = path.toStdString();
    page.update_tasks({remote});
    auto* catalog = page.findChild<Catalog*>();
    ASSERT_TRUE(catalog);
    catalog->activate();
    ASSERT_TRUE(wait_for_index(*catalog));
    EXPECT_TRUE(catalog->snapshot().files.isEmpty());
    page.set_local_downloads(true);
    page.update_tasks({remote});
    ASSERT_TRUE(wait_for_index(*catalog));
    EXPECT_NE(catalog->find(path), nullptr);
}

} // namespace
} // namespace falcon::desktop::media
