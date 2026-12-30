/**
 * @file cloud_page_test.cpp
 * @brief Regression tests for CloudPage external carried uploads and plugin market tabs
 *        (todo UI-CLOUD-004).
 *
 * Covers the "task menu / file details -> add to cloud" flow (begin_external_upload):
 * - While disconnected the file is pending; after connecting, the target is confirmed
 *   before upload, and the completion callback refreshes the directory so the remote
 *   object becomes visible in the file table.
 * - For a storage backend that does not support uploads (OSS), the file stays pending
 *   with zero PUT requests (status bar hint, no modal dialog).
 *
 * Service-layer upload semantics (byte/NUL-safe body, auth) are covered by
 * falcon_desktop_storage_tests and falcon_storage_tests. This suite pins only the
 * page wiring and timing (upload starts after confirmation, refresh makes the result
 * visible). Successful paths use the loopback MockHttpServer shared by the storage
 * package and never reach the network. The injected CloudPage(parent, service)
 * constructor isolates the QSettings surface.
 *
 * Uses a custom main (QApplication level, no gtest_main) with an offscreen fallback;
 * the application name is isolated from production so load_configs cannot read real
 * user settings.
 */

#include "pages/cloud_page.hpp"
#include "pages/plugin_market.hpp"
#include "services/storage_service.hpp"
#include "mock_http_server.hpp"
#include "utils/theme_manager.hpp"
#include "utils/theme_tokens.hpp"
#include "utils/format_utils.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QImage>
#include <QPixmap>
#include <QFile>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QTableWidget>
#include <QThread>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <system_error>
#include <vector>

namespace falcon::desktop {
namespace {

TEST(PluginMarketTest, OfficialExtensionsFilterByBrowserAndUseSeparatePackages)
{
    PluginMarket page([](const QString&) { ADD_FAILURE(); }, nullptr);
    page.show();
    auto* tabs = page.findChild<QButtonGroup*>();
    auto* search = page.findChild<QLineEdit*>();
    ASSERT_NE(tabs, nullptr);
    ASSERT_NE(search, nullptr);
    // Select the browser-extension tab by label: tab ids shift when new tabs are added.
    QAbstractButton* browser_tab = nullptr;
    for (auto* button : tabs->buttons()) {
        if (button->text() == QStringLiteral("官方浏览器扩展")) {
            browser_tab = button;
            break;
        }
    }
    ASSERT_NE(browser_tab, nullptr);
    browser_tab->click();
    auto downloads = [&] {
        QApplication::processEvents();
        QStringList urls;
        for (auto* button : page.findChildren<QPushButton*>()) {
            if (button->isVisible() && button->toolTip().endsWith(".zip"))
                urls.append(button->toolTip());
        }
        return urls;
    };
    EXPECT_EQ(downloads().size(), 2);
    const QString base = "https://github.com/cuihairu/falcon/releases/download/nightly/";
    search->setText("firefox");
    EXPECT_EQ(downloads(), QStringList{base + "falcon-nightly-extension-firefox.zip"});
    search->setText("EDGE");
    EXPECT_EQ(downloads(), QStringList{base + "falcon-nightly-extension.zip"});
    search->setText("unknown-browser");
    EXPECT_TRUE(downloads().isEmpty());
    search->clear();
    EXPECT_EQ(downloads().size(), 2);
}

// Source badges are soft capsule tags matching the prototype (UIP-011), not gray bracket text.
TEST(PluginMarketTest, InstalledRowsUseSoftCapsuleSourceTags)
{
    PluginMarket page([](const QString&) { ADD_FAILURE(); }, nullptr);
    page.show();
    QApplication::processEvents();

    const auto capsules = page.findChildren<QLabel*>(QStringLiteral("pluginTag"));
    ASSERT_FALSE(capsules.isEmpty()) << "已安装行应有来源胶囊徽标";
    EXPECT_EQ(capsules.first()->text(), QStringLiteral("内置"));
    EXPECT_EQ(capsules.first()->property("tagRole").toString(), QStringLiteral("info"));

    bool bracketed = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text().contains(QLatin1Char(0x3014)))
            bracketed = true;
    }
    EXPECT_FALSE(bracketed) << "Bracketed gray capsule badges should have been removed";
}

// Spin on the event loop until pred() holds (same approach as storage_service_test).
bool spin_until(const std::function<bool()>& pred, int timeout_ms = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!pred()) {
        if (timer.elapsed() >= timeout_ms) {
            return false;
        }
        QApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    return true;
}

CloudStorageConfig make_config(const QString& name, const QString& protocol,
                               const QString& endpoint)
{
    CloudStorageConfig config;
    config.name = name;
    config.protocol = protocol;
    config.endpoint = endpoint;
    config.access_key = QStringLiteral("AKIA_TEST");
    config.secret_key = QStringLiteral("secret");
    config.region = QStringLiteral("us-west-2");
    config.bucket = QStringLiteral("testbucket");
    return config;
}

/// Write a real local upload payload (may contain NUL). File names must be unique per
/// test: gtest_discover_tests runs each case in its own concurrent process, so a shared
/// fixed /tmp name caused in-flight uploads to overwrite each other and byte-exact body
/// assertions to fail intermittently (reproduced 8/12 in the 2026-12-03 stress run).
QString write_temp_file(const QString& file_name, const std::string& payload)
{
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec);
    if (ec) {
        return {};
    }
    const auto path = dir / file_name.toStdString();
    {
        std::ofstream out(path, std::ios::binary);
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }
    return QString::fromStdString(path.string());
}

/// Status text shown on the page (status_label_ is private, so scan all QLabel texts).
QStringList page_labels(const CloudPage& page)
{
    QStringList texts;
    const auto labels = page.findChildren<QLabel*>();
    for (const auto* label : labels) {
        texts << label->text();
    }
    return texts;
}

/// Name of the first table row (empty string when the table has no rows).
QString first_row_name(const CloudPage& page)
{
    const auto* table = page.findChild<QTableWidget*>();
    if (table == nullptr || table->rowCount() < 1) {
        return {};
    }
    const auto* item = table->item(0, 0);
    return item != nullptr ? item->text() : QString();
}

/// Per-row color classifier for card bands (UI-RD-002 diff 65 pixel verification).
///
/// Each row takes the token with the most matching pixels as its role (non-token pixels
/// such as text do not compete, so header text rows remain card_hover), then consecutive
/// rows with the same role are folded into bands.
/// Lesson from d31 (a header separator was mistaken for the card top border): do not
/// assign roles by assuming "the first full-width border row is the card top"; read the
/// start/end of each contiguous run first, then infer the meaning of the border.
struct CardBand {
    QRgb color = qRgba(0, 0, 0, 0);
    int first_row = -1;
    int last_row = -1;
};

std::vector<CardBand> card_row_bands(const QImage& image, const QRgb* tokens,
                                    size_t token_count)
{
    const int width = image.width();
    const int half = width / 2;
    std::vector<int> roles(image.height(), -1);
    for (int y = 0; y < image.height(); ++y) {
        int best = -1;
        int best_hits = 0;
        for (size_t i = 0; i < token_count; ++i) {
            int hits = 0;
            for (int x = 0; x < width; ++x) {
                const QRgb pixel = image.pixel(static_cast<uint>(x),
                                               static_cast<uint>(y));
                if (qRed(pixel) == qRed(tokens[i])
                    && qGreen(pixel) == qGreen(tokens[i])
                    && qBlue(pixel) == qBlue(tokens[i])) {
                    ++hits;
                }
            }
            if (hits > best_hits) {
                best = static_cast<int>(i);
                best_hits = hits;
            }
        }
        // Only accept a dominant token covering more than half the row; mixed
        // text/whitespace rows do not form a band.
        roles[y] = best_hits >= half ? best : -1;
    }
    std::vector<CardBand> bands;
    for (int y = 0; y < roles.size(); ++y) {
        const int role = roles[y];
        if (role < 0
            || bands.empty()
            || bands.back().color != tokens[role]) {
            bands.push_back(CardBand{});
            bands.back().color = role >= 0 ? tokens[role] : qRgba(0, 0, 0, 0);
            bands.back().first_row = y;
        }
        bands.back().last_row = y;
    }
    return bands;
}

class CloudPageExternalUploadTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        service_ = QSharedPointer<StorageService>::create();
        page_ = std::make_unique<CloudPage>(nullptr, service_);
        page_->resize(960, 640);
        error_count_ = 0;
        QObject::connect(service_.get(), &StorageService::error, service_.get(),
                [this](const QString&, const QString&) { ++error_count_; });
    }

    void confirm_upload()
    {
        const auto buttons = page_->findChildren<QPushButton*>();
        const auto upload = std::find_if(buttons.begin(), buttons.end(), [](QPushButton* button) {
            return button->text() == QStringLiteral("上传");
        });
        ASSERT_NE(upload, buttons.end());
        ASSERT_TRUE((*upload)->isEnabled());
        QTimer::singleShot(0, page_.get(), [] {
            if (auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                dialog->button(QMessageBox::Yes)->click();
            }
        });
        (*upload)->click();
    }

    QSharedPointer<StorageService> service_;
    std::unique_ptr<CloudPage> page_;
    int error_count_ = 0;
};

TEST_F(CloudPageExternalUploadTest, ExternalUploadWaitsForConfirmationAndShowsRemoteResult)
{
    static const std::string payload = std::string("bin\0ary!", 8);
    // The directory listing (on connect and on post-upload refresh) returns the
    // uploaded object, so the table content is the remote result.
    static const std::string kListBody =
        R"({"Contents":[{"Key":"falcon-cloud-page-up1.bin","Size":)" +
        std::to_string(payload.size()) +
        R"(,"LastModified":"2026-12-03T00:00:00Z","ETag":"\"c1\""}]})";
    MockHttpServer server([](const std::string& method, const std::string& path) {
        if (method == "PUT") {
            return MockHttpServer::Response{201, ""};
        }
        if (path.find("list-type=2") != std::string::npos) {
            return MockHttpServer::Response{200, kListBody};
        }
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());

    // While disconnected the upload is pending: show the "pending upload" hint with
    // zero network requests.
    const QString local = write_temp_file("falcon-cloud-page-up1.bin", payload);
    ASSERT_FALSE(local.isEmpty());
    page_->begin_external_upload(local);
    EXPECT_TRUE(page_labels(*page_).join(QChar(';')).contains(
        QStringLiteral("待上传")));
    EXPECT_TRUE(server.requests().empty());

    ASSERT_TRUE(service_->connect_storage(
        make_config("s3up", "s3", QString::fromStdString(server.base_url()))));
    ASSERT_TRUE(spin_until([&] { return !first_row_name(*page_).isEmpty(); }));
    for (const auto& [method, path] : server.requests()) {
        EXPECT_NE(method, "PUT") << path;
    }
    confirm_upload();

    // The "upload complete" status label is overwritten in the same frame by
    // refresh_directory ("loading..."), so the label is not observable. Pin stable
    // evidence instead: the PUT was issued and the table shows the remote object
    // after the completion callback refreshes the directory.
    ASSERT_TRUE(spin_until([&] {
        for (const auto& [method, path] : server.requests()) {
            if (method == "PUT"
                && path == "/testbucket/falcon-cloud-page-up1.bin") {
                return first_row_name(*page_) == "falcon-cloud-page-up1.bin";
            }
        }
        return false;
    })) << "确认目标后上传并刷新目录";

    // Pin the request path and byte-exact body (including NUL)
    const auto reqs = server.requests();
    const auto bodies = server.bodies();
    ASSERT_EQ(reqs.size(), bodies.size());
    bool saw_put = false;
    for (size_t i = 0; i < reqs.size(); ++i) {
        if (reqs[i].first == "PUT") {
            saw_put = true;
            EXPECT_EQ(reqs[i].second, "/testbucket/falcon-cloud-page-up1.bin")
                << reqs[i].second;
            EXPECT_EQ(bodies[i], payload) << "body size " << bodies[i].size();
        }
    }
    EXPECT_TRUE(saw_put);
    EXPECT_EQ(error_count_, 0);

    QFile::remove(local);
}

TEST_F(CloudPageExternalUploadTest, ExternalUploadOnUnsupportedStorageStaysPendingWithoutPut)
{
    // OSS has no upload capability: stays pending + zero PUT + status hint (no modal, no error signal)
    MockHttpServer server([](const std::string&, const std::string&) {
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(service_->connect_storage(
        make_config("ossbox", "oss", QString::fromStdString(server.base_url()))));
    ASSERT_TRUE(service_->is_connected(QStringLiteral("ossbox")));
    QApplication::processEvents(QEventLoop::AllEvents, 50);

    const QString local = write_temp_file("falcon-cloud-page-up2.bin", "payload");
    ASSERT_FALSE(local.isEmpty());
    page_->begin_external_upload(local);

    QApplication::processEvents(QEventLoop::AllEvents, 50);
    EXPECT_TRUE(page_labels(*page_).join(QChar(';')).contains(
        QStringLiteral("不支持上传")));
    for (const auto& [method, path] : server.requests()) {
        EXPECT_NE(method, "PUT") << path;
    }
    EXPECT_EQ(error_count_, 0);

    // Keep the pending source when switching from read-only storage to S3.
    MockHttpServer s3_server([](const std::string& method, const std::string& path) {
        if (method == "PUT") {
            return MockHttpServer::Response{201, ""};
        }
        if (path.find("list-type=2") != std::string::npos) {
            return MockHttpServer::Response{200,
                R"({"Contents":[{"Key":"falcon-cloud-page-up2.bin","Size":7,)"
                R"("LastModified":"2026-12-03T00:00:00Z","ETag":"\"c2\""}]})"};
        }
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(s3_server.start());
    ASSERT_TRUE(service_->connect_storage(
        make_config("s3up", "s3", QString::fromStdString(s3_server.base_url()))));
    ASSERT_TRUE(spin_until([&] { return first_row_name(*page_) == "falcon-cloud-page-up2.bin"; }));
    confirm_upload();

    EXPECT_TRUE(spin_until([&] {
        bool saw_put = false;
        for (const auto& [method, path] : s3_server.requests()) {
            if (method == "PUT"
                && path == "/testbucket/falcon-cloud-page-up2.bin") {
                saw_put = true;
            }
        }
        return saw_put && first_row_name(*page_) == "falcon-cloud-page-up2.bin";
    })) << "切换到可写连接并确认后，才上传待选文件";
    bool saw_put = false;
    for (const auto& [method, path] : s3_server.requests()) {
        if (method == "PUT") {
            saw_put = true;
            EXPECT_EQ(path, "/testbucket/falcon-cloud-page-up2.bin") << path;
        }
    }
    EXPECT_TRUE(saw_put);

    QFile::remove(local);
}

TEST_F(CloudPageExternalUploadTest, OpenStorageConfigConnectsAndListsRemoteDirectory)
{
    // todo NAS-008 acceptance: connect directly with a config derived from a node (open_storage_config)
    // -> the browser panel shows the remote root of that node; panel fields are filled from the config.
    MockHttpServer server([](const std::string& method, const std::string& path) {
        if (method == "PROPFIND" && path == "/") {
            const std::string body =
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                "<d:multistatus xmlns:d=\"DAV:\">"
                "<d:response><d:href>/</d:href><d:propstat><d:prop>"
                "<d:resourcetype><d:collection/></d:resourcetype>"
                "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
                "</d:response>"
                "<d:response><d:href>/falcon-nas-dav.bin</d:href>"
                "<d:propstat><d:prop><d:resourcetype/>"
                "<d:getcontentlength>1048576</d:getcontentlength></d:prop>"
                "<d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
                "</d:response></d:multistatus>";
            return MockHttpServer::Response{
                207, body, {{"Content-Type", "application/xml"}}};
        }
        return MockHttpServer::Response{204, ""};
    });
    ASSERT_TRUE(server.start());

    CloudStorageConfig config = make_config(
        "nasdav", "webdav", QString::fromStdString(server.base_url()));
    config.bucket.clear();
    page_->open_storage_config(config);

    // Remote root contents appear in the table (stable evidence the remote directory opened)
    EXPECT_TRUE(spin_until([&] {
        return first_row_name(*page_) == "falcon-nas-dav.bin";
    })) << "打开目录后云盘页必须列出该节点远端根目录内容";

    // Panel fields are filled from the config (what the user sees is what is used to connect)
    QString edits;
    for (const auto* edit : page_->findChildren<QLineEdit*>()) {
        edits += edit->text() + QChar(';');
    }
    EXPECT_TRUE(edits.contains(QString::fromStdString(server.base_url())))
        << edits.toStdString();
    EXPECT_EQ(error_count_, 0);
}

// UI-RD-002 diff 65: the file table uses the same #taskTable card surface as
// downloads / discovery / recycle bin. The prototype wraps it in .table-wrap
// (white card + border + 11px radius); without an objectName, file_table_ fell back
// to the generic transparent QTableWidget rule. The name is set at construction time,
TEST_F(CloudPageExternalUploadTest, FileTableUsesTaskTableCardSurface)
{
    const auto tables =
        page_->findChildren<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_EQ(tables.size(), 1)
        << "文件表应挂 #taskTable 卡面,与下载/发现/回收站同款";

    auto* table = tables.first();
    EXPECT_EQ(table->columnCount(), 5)
        << "原型 5 列:文件名/大小/存储位置/上传时间/操作";

    QAbstractItemModel* header_model = table->horizontalHeader()->model();
    ASSERT_NE(header_model, nullptr);
    const auto header_text = [&](int col) {
        return header_model->headerData(col, Qt::Horizontal, Qt::DisplayRole).toString();
    };
    EXPECT_EQ(header_text(0), QStringLiteral("文件名"));
    EXPECT_EQ(header_text(1), QStringLiteral("大小"));
    // independent of connection state.
    // Diff 66: prototype column order is Name / Size / Storage / Uploaded / Actions
    EXPECT_EQ(header_text(2), QStringLiteral("存储位置"));
    EXPECT_EQ(header_text(3), QStringLiteral("上传时间"));
    EXPECT_EQ(header_text(4), QStringLiteral("操作"));
    // The header is not explicitly hidden (the parent panel is hidden before connect;
    // isVisible inherits parent visibility, so isHidden checks only the local flag).
    // The prototype .tbl th has a card_hover header band, so the header must stay visible.
    EXPECT_FALSE(table->horizontalHeader()->isHidden())
        << "原型 .tbl th 有 card_hover 表头带,不能隐藏表头";
}

// UI-RD-002 diff 66: file table column order matches the prototype:
// Name / Size / Storage / Uploaded / Actions - Storage (current config name) precedes
// Uploaded (remote timestamp); folder markers live in item data so reordering cannot break them.
TEST_F(CloudPageExternalUploadTest, FileTableFollowsPrototypeColumnOrder)
{
    MockHttpServer server([](const std::string& method, const std::string& path) {
        if (method == "PROPFIND" && path == "/") {
            const std::string body =
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                "<d:multistatus xmlns:d=\"DAV:\">"
                "<d:response><d:href>/docs/</d:href><d:propstat><d:prop>"
                "<d:resourcetype><d:collection/></d:resourcetype>"
                "<d:getlastmodified>Sun, 22 Nov 2026 20:08:00 GMT</d:getlastmodified>"
                "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
                "</d:response></d:multistatus>";
            return MockHttpServer::Response{
                207, body, {{"Content-Type", "application/xml"}}};
        }
        return MockHttpServer::Response{204, ""};
    });
    ASSERT_TRUE(server.start());

    CloudStorageConfig config = make_config(
        "nas-order", "webdav", QString::fromStdString(server.base_url()));
    config.bucket.clear();
    page_->open_storage_config(config);
    ASSERT_TRUE(spin_until([&] { return first_row_name(*page_) == "docs"; }));

    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    const auto* name = table->item(0, CloudPage::kFileColumnName);
    ASSERT_NE(name, nullptr);
    EXPECT_EQ(name->text(), QStringLiteral("docs"));
    EXPECT_EQ(name->data(CloudPage::kFileTypeRole).toString(), QStringLiteral("directory"));

    const auto* location = table->item(0, CloudPage::kFileColumnLocation);
    ASSERT_NE(location, nullptr);
    EXPECT_EQ(location->text(), QStringLiteral("nas-order"))
        << "存储位置列（第 3 列）应是当前连接配置名";

    const auto* modified = table->item(0, CloudPage::kFileColumnModified);
    ASSERT_NE(modified, nullptr);
    EXPECT_FALSE(modified->text().isEmpty());
    EXPECT_NE(modified->text(), QStringLiteral("nas-order"))
        << "上传时间列（第 4 列）应是远端时间戳，而非配置名";
}

// UI-RD-002 diff 65 pixel check: the #taskTable card surface must appear in real
// rendering (white card + border + card_hover header band), matching downloads /
// discovery / recycle bin. The file table appears only after connecting, so the
// sandbox uses a loopback WebDAV empty root + QSS + QWidget::grab to capture real
TEST_F(CloudPageExternalUploadTest, FileTableCardSurfaceRendersAsTaskTable)
{
    // pixels and checks every band in both light and dark themes. An empty directory has
    // no row separators: exactly five bands (top border / header / separator / body / bottom),
    MockHttpServer server([](const std::string& method, const std::string&) {
        if (method == "PROPFIND") {
            return MockHttpServer::Response{
                207,
                R"(<?xml version="1.0" encoding="utf-8"?>"
                R"(<d:multistatus xmlns:d="DAV:"></d:multistatus>)",
                {{"Content-Type", "application/xml"}}};
        }
        return MockHttpServer::Response{204, ""};
    });
    ASSERT_TRUE(server.start());

    CloudStorageConfig config = make_config(
        "nasdav-card", "webdav", QString::fromStdString(server.base_url()));
    config.bucket.clear();
    page_->open_storage_config(config);
    ASSERT_TRUE(spin_until([&] {
        return page_->findChild<QTableWidget*>() != nullptr;
    })) << "连接后应出现文件表";

    // which the probe verifies without position assumptions.
    // Tokens come from tokens_for, never hand-copied hex.
    const auto light = tokens_for(ThemeType::Light);
    const auto dark = tokens_for(ThemeType::Dark);
    struct Case {
        const char* name;
        QRgb border;
        QRgb header;
        QRgb surface;
    };
    const Case cases[] = {
        {"light",
         light.card_border.rgb(),
         light.card_hover.rgb(),
         light.card.rgb()},
        {"dark",
         dark.card_border.rgb(),
         dark.card_hover.rgb(),
         dark.card.rgb()},
    };
    for (const auto& c : cases) {
        ThemeManager theme;
        theme.set_theme(c.name[0] == 'l' ? ThemeType::Light : ThemeType::Dark);
        qApp->setStyleSheet(theme.stylesheet(
            c.name[0] == 'l' ? ThemeType::Light : ThemeType::Dark));
        page_->resize(1120, 720);
        page_->show();
        QApplication::processEvents(QEventLoop::AllEvents, 50);

        auto* table = page_->findChild<QTableWidget*>(
            QStringLiteral("taskTable"));
        ASSERT_NE(table, nullptr) << "文件表应挂 #taskTable 卡面";

        const QImage image = table->grab().toImage().convertToFormat(
            QImage::Format_RGB32);
        ASSERT_FALSE(image.isNull());

        const QRgb tokens[3] = {c.border, c.header, c.surface};
        const auto bands = card_row_bands(image, tokens, 3);
        ASSERT_GE(bands.size(), 5u) << "卡带结构: 顶边/表头带/分隔线/白体/底边";

        EXPECT_EQ(bands.front().color, c.border) << "卡顶边应为描边色";
        EXPECT_EQ(bands[1].color, c.header) << "表头带应为 card_hover";
        EXPECT_GE(bands[1].last_row - bands[1].first_row, 19)
            << "表头带厚度合理（8px 内边距 + 行高）";
        EXPECT_EQ(bands[2].color, c.border) << "表头下应为分隔线";
        EXPECT_EQ(bands[3].color, c.surface) << "卡体应为表面白";
        EXPECT_EQ(bands.back().color, c.border) << "卡底边应为描边色";
    }
}

TEST_F(CloudPageExternalUploadTest, FileTableFormatsSizeAndDownloadActionColumn)
{
    const QString config_name = QStringLiteral("测试云盘");
    page_->on_storage_connected(config_name);

    RemoteResourceInfo dir;
    dir.name = QStringLiteral("文件夹A");
    dir.type = QStringLiteral("directory");
    dir.size = 4096;
    dir.modified_time = QStringLiteral("2026-12-25 10:00:00");

    RemoteResourceInfo file;
    file.name = QStringLiteral("movie.bin");
    file.type = QStringLiteral("file");
    file.size = 2048;
    file.modified_time = QStringLiteral("2026-12-25 11:00:00");

    page_->on_directory_loaded(config_name, QStringLiteral("/"), {dir, file});

    auto* table = page_->findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    EXPECT_GE(table->columnWidth(CloudPage::kFileColumnModified), 140);

    ASSERT_NE(table->item(0, CloudPage::kFileColumnSize), nullptr);
    EXPECT_EQ(table->item(0, CloudPage::kFileColumnSize)->text(), QStringLiteral("-"));
    EXPECT_EQ(table->cellWidget(0, CloudPage::kFileColumnAction), nullptr);

    ASSERT_NE(table->item(1, CloudPage::kFileColumnSize), nullptr);
    EXPECT_EQ(table->item(1, CloudPage::kFileColumnSize)->text(), fmt::bytes(2048));
    EXPECT_EQ(table->item(1, CloudPage::kFileColumnSize)->text(), QStringLiteral("2.0 KB"));

    auto* action_cell = table->cellWidget(1, CloudPage::kFileColumnAction);
    ASSERT_NE(action_cell, nullptr);
    auto* btn = action_cell->findChild<QPushButton*>();
    ASSERT_NE(btn, nullptr);
    EXPECT_EQ(btn->text(), QStringLiteral("下载回本地"));
    EXPECT_EQ(btn->objectName(), QStringLiteral("smButton"));

    // preselect row 0: clicking row 1 button should switch selection to row 1 and enter download_file() save dialog
    table->selectRow(0);
    bool dialog_seen = false;
    QTimer timer;
    timer.setInterval(20);
    QObject::connect(&timer, &QTimer::timeout, page_.get(), [&]() {
        if (auto* modal = QApplication::activeModalWidget()) {
            dialog_seen = true;
            if (auto* dlg = qobject_cast<QDialog*>(modal)) {
                dlg->reject();
            } else {
                modal->close();
            }
        }
    });
    timer.start();
    btn->click();
    timer.stop();
    EXPECT_TRUE(dialog_seen);
    ASSERT_NE(table->item(table->currentRow(), CloudPage::kFileColumnName), nullptr);
    EXPECT_EQ(table->item(table->currentRow(), CloudPage::kFileColumnName)->text(),
              QStringLiteral("movie.bin"));
}

TEST_F(CloudPageExternalUploadTest, BrowseScopeLabelTracksStoragePathAndNodeReturn)
{
    // prototype cloudScope: the file table is headed by the current scope.
    // The heading reuses the app's section title objectName, so it is looked up
    // inside the file browser panel (the table's own parent).
    auto* table_panel = page_->findChild<QTableWidget*>()->parentWidget();
    auto* scope = table_panel->findChild<QLabel*>(QStringLiteral("sectionTitle"));
    ASSERT_NE(scope, nullptr) << "file table should be headed by a scope title";
    EXPECT_EQ(scope->text(), QStringLiteral("全部存储"))
        << "before entering a storage the scope reads 全部存储";

    MockHttpServer server([](const std::string& method, const std::string&) {
        if (method == "PROPFIND") {
            return MockHttpServer::Response{
                207,
                R"(<?xml version="1.0" encoding="utf-8"?>"
                R"(<d:multistatus xmlns:d="DAV:"></d:multistatus>)",
                {{"Content-Type", "application/xml"}}};
        }
        return MockHttpServer::Response{204, ""};
    });
    ASSERT_TRUE(server.start());

    CloudStorageConfig config = make_config(
        "scope-card", "webdav", QString::fromStdString(server.base_url()));
    config.bucket.clear();
    page_->open_storage_config(config);
    ASSERT_TRUE(spin_until([&] {
        return page_->findChild<QTableWidget*>() != nullptr;
    })) << "文件表应在进入存储后出现";
    EXPECT_EQ(scope->text(), QStringLiteral("scope-card · /"))
        << "进入存储后显示「存储名 · 当前路径」";

    // Double-clicking a directory row navigates; the scope title follows it.
    RemoteResourceInfo dir;
    dir.name = QStringLiteral("docs");
    dir.type = QStringLiteral("directory");
    dir.modified_time = QStringLiteral("2026-12-25 10:00:00");
    page_->on_directory_loaded(QStringLiteral("scope-card"), QStringLiteral("/"), {dir});
    auto* table = page_->findChild<QTableWidget*>();
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 1);
    ASSERT_TRUE(QMetaObject::invokeMethod(table, "cellDoubleClicked",
        Qt::DirectConnection, Q_ARG(int, 0), Q_ARG(int, 0)));
    EXPECT_EQ(scope->text(), QStringLiteral("scope-card · /docs"))
        << "路径变化同步范围标题";

    // "Back to nodes" restores the node list and with it the whole-storage scope
    const auto buttons = page_->findChildren<QPushButton*>();
    const auto back = std::find_if(buttons.begin(), buttons.end(),
        [](QPushButton* button) { return button->text() == QStringLiteral("返回节点"); });
    ASSERT_NE(back, buttons.end()) << "存储面板应有「返回节点」入口";
    (*back)->click();
    EXPECT_EQ(scope->text(), QStringLiteral("全部存储"))
        << "返回存储列表后范围标题复位";

    // Let the pending directory refresh drain and close the mock listener before
    // the fixture tears the service down, so no async work outlives this test.
    service_->disconnect_storage(QStringLiteral("scope-card"));
    spin_until([] { return true; }, 200);
    server.stop();
}

} // namespace
} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    // Isolate the application name from production so load_configs cannot read real user settings
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-cloud-page-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
