/**
 * @file upload_empty_page_test.cpp
 * @brief UI-UX-008 Qt integration for upload/history empty states
 */
#include "pages/upload_page.hpp"
#include "utils/icon_utils.hpp"
#include "utils/theme_manager.hpp"
#include "utils/theme_tokens.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QPalette>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialog>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTableWidget>
#include <QTimer>
#include <QWidget>

namespace {

using Snapshot = falcon::desktop::UploadPage::Snapshot;

Snapshot make_task(falcon::TaskId id, const std::string& url,
                   falcon::TaskStatus status, bool upload_active = false,
                   std::uint64_t seed_total_size = 0u)
{
    Snapshot snap;
    snap.id = id;
    snap.url = url;
    snap.output_path = "/downloads/seed-" + std::to_string(id) + ".iso";
    snap.status = status;
    snap.upload_active = upload_active;
    snap.seed_total_size = seed_total_size;
    return snap;
}

QPushButton* button(falcon::desktop::UploadPage& page, const char* name)
{
    return page.findChild<QPushButton*>(QString::fromLatin1(name));
}

} // namespace

TEST(UploadEmptyPageTest, EmptyUploadQueueOffersSeedAndHistoryActions)
{
    falcon::desktop::UploadPage page(false);
    page.show();
    page.set_tasks({});
    auto* title = page.findChild<QLabel*>("uploadEmptyTitle");
    auto* primary = button(page, "uploadEmptyPrimary");
    auto* secondary = button(page, "uploadEmptySecondary");
    auto* filter_bar = page.findChild<QWidget*>("uploadFilterBar");
    ASSERT_NE(title, nullptr);
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(secondary, nullptr);
    ASSERT_NE(filter_bar, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("还没有上传任务"));
    EXPECT_EQ(primary->text(), QStringLiteral("选择文件做种"));
    EXPECT_EQ(secondary->text(), QStringLiteral("查看上传历史"));
    EXPECT_TRUE(primary->isVisible());
    EXPECT_TRUE(secondary->isVisible());
    EXPECT_FALSE(filter_bar->isVisible());

    int history_navigations = 0;
    QObject::connect(&page, &falcon::desktop::UploadPage::show_history_requested,
                     &page, [&] { ++history_navigations; });
    secondary->click();
    EXPECT_EQ(history_navigations, 1);
}

TEST(UploadEmptyPageTest, EmptyUploadStateShowsGlyphAndPrimaryActionIcons)
{
    using namespace falcon::desktop;
    ThemeManager manager;
    manager.set_theme(ThemeType::Light);
    manager.apply_stylesheet();
    UploadPage page(false);
    page.show();
    page.set_tasks({});
    QApplication::processEvents();

    auto* glyph = page.findChild<QLabel*>("uploadEmptyGlyph");
    auto* primary = button(page, "uploadEmptyPrimary");
    auto* secondary = button(page, "uploadEmptySecondary");
    ASSERT_NE(glyph, nullptr);
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(secondary, nullptr);
    EXPECT_EQ(glyph->pixmap().toImage(),
              icons::themed(icons::Id::Upload, icons::ColorRole::Accent)
                  .pixmap(26, 26)
                  .toImage());
    EXPECT_EQ(primary->icon().pixmap(14, 14).toImage(),
              icons::themed(icons::Id::Upload, icons::ColorRole::AccentText)
                  .pixmap(14, 14)
                  .toImage());
    EXPECT_EQ(secondary->icon().pixmap(14, 14).toImage(),
              icons::themed(icons::Id::History, icons::ColorRole::Text)
                  .pixmap(14, 14)
                  .toImage());

    for (const auto theme : {ThemeType::Light, ThemeType::Dark}) {
        manager.set_theme(theme);
        manager.apply_stylesheet();
        const auto sheet = manager.stylesheet(theme);
        EXPECT_TRUE(sheet.contains(QStringLiteral("QPushButton#uploadEmptyPrimary {")));
        EXPECT_TRUE(sheet.contains(QStringLiteral("#emptyStateGlyph, #uploadEmptyGlyph {")));
        EXPECT_EQ(primary->palette().color(QPalette::Button),
                  tokens_for(ThemeFamily::Warm, theme).accent);
    }
    qApp->setStyleSheet(QString());
}

TEST(UploadEmptyPageTest, HistoryEmptyPointsBackToUploads)
{
    falcon::desktop::UploadPage page(true);
    page.show();
    page.set_tasks({});
    auto* title = page.findChild<QLabel*>("uploadEmptyTitle");
    auto* primary = button(page, "uploadEmptyPrimary");
    auto* secondary = button(page, "uploadEmptySecondary");
    ASSERT_NE(title, nullptr);
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(secondary, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("还没有上传记录"));
    EXPECT_EQ(primary->text(), QStringLiteral("查看上传任务"));
    EXPECT_FALSE(secondary->isVisible());

    int upload_navigations = 0;
    QObject::connect(&page, &falcon::desktop::UploadPage::show_uploads_requested,
                     &page, [&] { ++upload_navigations; });
    primary->click();
    EXPECT_EQ(upload_navigations, 1);
}

TEST(UploadEmptyPageTest, FilteredEmptyKeepsFiltersAndHidesSeedAction)
{
    falcon::desktop::UploadPage page(false);
    page.show();
    page.set_tasks({make_task(1u, "http://example/a.zip",
                              falcon::TaskStatus::Downloading, true)});
    auto* query = page.findChild<QLineEdit*>("downloadFilter");
    ASSERT_NE(query, nullptr);
    query->setText(QStringLiteral("不存在的名称"));
    auto* title = page.findChild<QLabel*>("uploadEmptyTitle");
    auto* primary = button(page, "uploadEmptyPrimary");
    auto* filter_bar = page.findChild<QWidget*>("uploadFilterBar");
    ASSERT_NE(title, nullptr);
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(filter_bar, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("没有匹配的资源"));
    EXPECT_TRUE(filter_bar->isVisible());
    EXPECT_FALSE(primary->isVisible());
}

TEST(UploadEmptyPageTest, StoppingLastTaskShowsEmptyState)
{
    falcon::desktop::UploadPage page(false);
    page.show();
    page.set_tasks({make_task(1u, "magnet:?xt=urn:btih:abc",
                              falcon::TaskStatus::Downloading, true, 1024u)});
    auto* table = page.findChild<QWidget*>("taskTable");
    ASSERT_NE(table, nullptr);
    EXPECT_TRUE(table->isVisible());
    page.set_tasks({});
    EXPECT_FALSE(table->isVisible());
    auto* primary = button(page, "uploadEmptyPrimary");
    ASSERT_NE(primary, nullptr);
    EXPECT_TRUE(primary->isVisible());
}

TEST(UploadEmptyPageTest, SeedChooserListsCompletedBtAndEmitsSelection)
{
    falcon::desktop::UploadPage page(false);
    page.show();
    page.set_tasks({});
    page.set_seed_candidates({
        make_task(7u, "magnet:?xt=urn:btih:abc", falcon::TaskStatus::Completed),
        make_task(8u, "http://example/plain.zip", falcon::TaskStatus::Completed),
        make_task(9u, "magnet:?xt=urn:btih:def", falcon::TaskStatus::Downloading),
    });

    falcon::TaskId chosen = 0u;
    QObject::connect(&page, &falcon::desktop::UploadPage::seed_requested,
                     &page, [&](falcon::TaskId id) { chosen = id; });
    auto* primary = button(page, "uploadEmptyPrimary");
    ASSERT_NE(primary, nullptr);
    bool dialog_seen = false;
    QTimer::singleShot(10, &page, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(dialog, nullptr);
        dialog_seen = true;
        auto* list = dialog->findChild<QListWidget*>("seedCandidateList");
        ASSERT_NE(list, nullptr);
        EXPECT_EQ(list->count(), 1);
        EXPECT_EQ(list->item(0)->text(), QStringLiteral("seed-7.iso"));
        EXPECT_EQ(list->item(0)->data(Qt::UserRole).toULongLong(), 7u);
        emit list->itemActivated(list->item(0));
    });
    primary->click();
    EXPECT_TRUE(dialog_seen);
    EXPECT_EQ(chosen, 7u);
}

TEST(UploadEmptyPageTest, SeedChooserWithoutCandidatesStatesLimitationHonestly)
{
    falcon::desktop::UploadPage page(false);
    page.show();
    page.set_tasks({});
    falcon::TaskId chosen = 0u;
    QObject::connect(&page, &falcon::desktop::UploadPage::seed_requested,
                     &page, [&](falcon::TaskId id) { chosen = id; });
    auto* primary = button(page, "uploadEmptyPrimary");
    ASSERT_NE(primary, nullptr);
    bool dialog_seen = false;
    QTimer::singleShot(10, &page, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(dialog, nullptr);
        dialog_seen = true;
        auto* list = dialog->findChild<QListWidget*>("seedCandidateList");
        auto* hint = dialog->findChild<QLabel*>("seedCandidateHint");
        ASSERT_NE(list, nullptr);
        ASSERT_NE(hint, nullptr);
        EXPECT_EQ(list->count(), 0);
        EXPECT_TRUE(hint->text().contains(QStringLiteral("没有可重新做种")));
        dialog->reject();
    });
    primary->click();
    EXPECT_TRUE(dialog_seen);
    EXPECT_EQ(chosen, 0u);
}

TEST(UploadEmptyPageTest, RecordsKeepFilterBarAndExecutableActionsVisible)
{
    falcon::desktop::UploadPage page(false);
    page.show();
    auto seed = make_task(3u, "magnet:?xt=urn:btih:abc",
                          falcon::TaskStatus::Downloading, true, 2048u);
    seed.seeding_active = true;
    page.set_tasks({seed});

    auto* filter_bar = page.findChild<QWidget*>("uploadFilterBar");
    auto* query = page.findChild<QLineEdit*>("downloadFilter");
    auto* table = page.findChild<QTableWidget*>("taskTable");
    auto* clear = page.findChild<QPushButton*>("uploadClearFilters");
    ASSERT_NE(filter_bar, nullptr);
    ASSERT_NE(query, nullptr);
    ASSERT_NE(table, nullptr);
    ASSERT_NE(clear, nullptr);
    EXPECT_TRUE(filter_bar->isVisible());
    EXPECT_TRUE(query->isVisible());
    EXPECT_FALSE(clear->isVisible());
    EXPECT_EQ(table->rowCount(), 1);
    ASSERT_NE(table->cellWidget(0, 5), nullptr);
    EXPECT_NE(table->cellWidget(0, 5)->findChild<QPushButton*>("uploadInlinePause"),
              nullptr);

    auto* header = table->horizontalHeader();
    int visible_columns = 0;
    for (int col = 0; col < table->columnCount(); ++col) {
        if (!table->isColumnHidden(col)) ++visible_columns;
    }
    EXPECT_EQ(visible_columns, 6);
    EXPECT_EQ(header->count(), table->columnCount());
    EXPECT_EQ(header->model()->headerData(0, Qt::Horizontal).toString(),
              QStringLiteral("资源名称"));
}

TEST(UploadEmptyPageTest, HistoryWithRecordsKeepsSearchAndClearFilter)
{
    falcon::desktop::UploadPage page(true);
    page.show();
    auto done = make_task(4u, "magnet:?xt=urn:btih:def",
                          falcon::TaskStatus::Completed, false, 4096u);
    done.seed_uploaded_bytes = 1024u;
    done.seed_stop_reason = "limit_reached";
    done.completed_at = 1700000000u;
    page.set_tasks({done});

    auto* filter_bar = page.findChild<QWidget*>("uploadFilterBar");
    auto* query = page.findChild<QLineEdit*>("downloadFilter");
    auto* clear = page.findChild<QPushButton*>("uploadClearFilters");
    auto* table = page.findChild<QTableWidget*>("taskTable");
    ASSERT_NE(filter_bar, nullptr);
    ASSERT_NE(query, nullptr);
    ASSERT_NE(clear, nullptr);
    ASSERT_NE(table, nullptr);
    EXPECT_TRUE(filter_bar->isVisible());
    EXPECT_TRUE(query->isVisible());
    EXPECT_FALSE(clear->isVisible());
    EXPECT_EQ(table->rowCount(), 1);
    EXPECT_FALSE(table->item(0, 4)->text().isEmpty());
    EXPECT_NE(table->item(0, 4)->text(), QStringLiteral("—"));

    query->setText(QStringLiteral("找不到的名称"));
    EXPECT_TRUE(clear->isVisible());
    EXPECT_EQ(table->rowCount(), 0);
    EXPECT_EQ(page.findChild<QLabel*>("uploadEmptyTitle")->text(),
              QStringLiteral("没有匹配的资源"));

    clear->click();
    EXPECT_TRUE(query->text().isEmpty());
    EXPECT_TRUE(filter_bar->isVisible());
    EXPECT_EQ(table->rowCount(), 1);
    EXPECT_FALSE(clear->isVisible());
}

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
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config_root.path());
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("FalconTeam"));
    QCoreApplication::setApplicationName(QStringLiteral("Falcon"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
