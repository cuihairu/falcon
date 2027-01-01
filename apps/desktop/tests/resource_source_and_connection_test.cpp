// Verify prototype parity for the resource source card and connection detail chips.
#include "dialogs/connection_detail_dialog.hpp"
#include "pages/my_library_page.hpp"
#include "widgets/proto_widgets.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <gtest/gtest.h>

namespace {

QPushButton* find_button(QWidget* root, const QString& object_name)
{
    return root->findChild<QPushButton*>(object_name);
}

} // namespace

TEST(ResourceSourceCardTest, DefaultsAndConnectSignalsMatchPrototype)
{
    QTemporaryDir config;
    ASSERT_TRUE(config.isValid());
    falcon::desktop::proto::MyLibraryPage page(nullptr, config.path());
    page.show();
    QApplication::processEvents();

    EXPECT_TRUE(page.source_enabled(QStringLiteral("local")));
    EXPECT_TRUE(page.source_enabled(QStringLiteral("cinema")));
    EXPECT_FALSE(page.source_enabled(QStringLiteral("cloud")));
    EXPECT_FALSE(page.source_enabled(QStringLiteral("devices")));
    EXPECT_NE(find_button(&page, QStringLiteral("librarySourceConnect_cloud")), nullptr);
    EXPECT_NE(find_button(&page, QStringLiteral("librarySourceConnect_devices")), nullptr);

    QStringList routes;
    QObject::connect(&page, &falcon::desktop::proto::MyLibraryPage::source_connect_requested,
                     &page, [&](const QString& route) { routes.append(route); });
    find_button(&page, QStringLiteral("librarySourceConnect_cloud"))->click();
    find_button(&page, QStringLiteral("librarySourceConnect_devices"))->click();
    ASSERT_EQ(routes.size(), 2);
    EXPECT_EQ(routes.at(0), QStringLiteral("cloud"));
    EXPECT_EQ(routes.at(1), QStringLiteral("nas-nodes"));
}

TEST(ResourceSourceCardTest, TogglingSourcesUpdatesEmptyState)
{
    QTemporaryDir config;
    ASSERT_TRUE(config.isValid());
    falcon::desktop::proto::MyLibraryPage page(nullptr, config.path());
    page.show();
    QApplication::processEvents();

    page.set_source_enabled(QStringLiteral("local"), false);
    page.set_source_enabled(QStringLiteral("cinema"), false);
    EXPECT_FALSE(page.source_enabled(QStringLiteral("local")));
    EXPECT_FALSE(page.source_enabled(QStringLiteral("cinema")));
    bool empty_shown = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("请至少开启一个资源来源")) && label->isVisibleTo(&page)) {
            empty_shown = true;
            break;
        }
    }
    EXPECT_TRUE(empty_shown);
}

TEST(ConnectionDetailDialogTest, RealRowsDriveMirrorPeerAndDhtTables)
{
    using falcon::desktop::ConnectionDetailDialog;
    falcon::desktop::ConnectionDetail detail;
    detail.rows = {
        {"https://mirrors.ustc.edu.cn/ubuntu.iso", "HTTP", "mirror", "active",
         4096, 0, 1048576, 0, 0.5},
        {"udp://tracker.ubuntu.com:6969", "Tracker", "tracker", "active", 0, 0, 0, 0, 0.0},
        {"203.0.113.24:51413", "qBittorrent/4.6", "dht", "downloading",
         2048, 512, 65536, 1024, 0.75},
        {"198.51.100.8:6881", "libtorrent/2.0", "pex", "seed",
         0, 1024, 0, 8192, 1.0},
    };
    detail.mirror_count = 2;
    detail.peer_count = 2;
    detail.dht_count = 2;

    {
        ConnectionDetailDialog dialog(ConnectionDetailDialog::Kind::Mirror,
                                      QStringLiteral("ubuntu.iso"), detail);
        dialog.show();
        QApplication::processEvents();
        ASSERT_NE(dialog.table(), nullptr);
        EXPECT_EQ(dialog.table()->rowCount(), 2);
        EXPECT_EQ(dialog.table()->item(0, 0)->text(),
                  QStringLiteral("https://mirrors.ustc.edu.cn/ubuntu.iso"));
        EXPECT_FALSE(dialog.empty_label()->isVisible());
        EXPECT_NE(dialog.findChild<QPushButton*>(QStringLiteral("connectionDetailBack")), nullptr);
    }
    {
        ConnectionDetailDialog dialog(ConnectionDetailDialog::Kind::Peer,
                                      QStringLiteral("ubuntu.iso"), detail);
        dialog.show();
        QApplication::processEvents();
        ASSERT_NE(dialog.table(), nullptr);
        EXPECT_EQ(dialog.table()->rowCount(), 2);
        EXPECT_EQ(dialog.table()->item(0, 1)->text(), QStringLiteral("qBittorrent/4.6"));
    }
    {
        ConnectionDetailDialog dialog(ConnectionDetailDialog::Kind::Dht,
                                      QStringLiteral("ubuntu.iso"), detail);
        dialog.show();
        QApplication::processEvents();
        ASSERT_NE(dialog.table(), nullptr);
        EXPECT_EQ(dialog.table()->rowCount(), 2);
    }
}

TEST(ConnectionDetailDialogTest, EmptyRowsShowHonestEmptyState)
{
    using falcon::desktop::ConnectionDetailDialog;
    falcon::desktop::ConnectionDetail detail;
    detail.peer_count = 3;
    ConnectionDetailDialog dialog(ConnectionDetailDialog::Kind::Peer,
                                  QStringLiteral("ubuntu.iso"), detail);
    dialog.show();
    QApplication::processEvents();
    ASSERT_NE(dialog.table(), nullptr);
    EXPECT_EQ(dialog.table()->rowCount(), 0);
    EXPECT_FALSE(dialog.table()->isVisible());
    ASSERT_NE(dialog.empty_label(), nullptr);
    EXPECT_TRUE(dialog.empty_label()->isVisible());
}

TEST(ConnectionDetailDialogTest, SnapshotDerivesCountsAndRows)
{
    falcon::daemon::rpc::TaskSnapshot snap;
    snap.status = falcon::TaskStatus::Downloading;
    snap.num_tracker = 0;
    snap.num_connections = 5;
    snap.num_dht = 1;
    snap.connection_rows = {
        {"203.0.113.1:6881", "libtorrent/2.0", "dht", "downloading", 0, 0, 0, 0, 0.0},
        {"203.0.113.2:6881", "qBittorrent/4.6", "pex", "seed", 0, 0, 0, 0, 0.0},
    };
    const auto detail = falcon::desktop::connection_detail_from_snapshot(snap, true);
    EXPECT_EQ(detail.mirror_count, 0);
    EXPECT_EQ(detail.peer_count, 5);
    EXPECT_EQ(detail.dht_count, 1);
    EXPECT_EQ(detail.rows.size(), 2u);

    // An HTTP task publishes its real source URL as a mirror row.
    falcon::daemon::rpc::TaskSnapshot http;
    http.status = falcon::TaskStatus::Downloading;
    http.url = "https://mirrors.ustc.edu.cn/ubuntu.iso";
    http.downloaded_bytes = 1024;
    http.total_bytes = 4096;
    const auto core = falcon::daemon::rpc::snapshot_from_core_task([&http] {
        falcon::TaskSnapshot t;
        t.status = falcon::TaskStatus::Downloading;
        t.url = http.url;
        t.downloaded_bytes = http.downloaded_bytes;
        t.total_bytes = http.total_bytes;
        return t;
    }());
    ASSERT_EQ(core.connection_rows.size(), 1u);
    EXPECT_EQ(core.connection_rows[0].endpoint, http.url);
    EXPECT_EQ(core.connection_rows[0].source, "mirror");
    const auto http_detail = falcon::desktop::connection_detail_from_snapshot(core, true);
    EXPECT_EQ(http_detail.mirror_count, 1);
}

TEST(ConnectionDetailDialogTest, LongUrlsWrapWithoutWideningDialog)
{
    using falcon::desktop::ConnectionDetailDialog;
    EXPECT_EQ(falcon::desktop::proto::wrap_long_value(QStringLiteral("short")),
              QStringLiteral("short"));
    const QString long_url = QStringLiteral(
        "https://mirrors.ustc.edu.cn/ubuntu-releases/24.04.3/"
        "ubuntu-24.04.3-desktop-amd64.iso?token=abcdef0123456789");
    const QString wrapped = falcon::desktop::proto::wrap_long_value(long_url);
    EXPECT_TRUE(wrapped.contains(QLatin1Char('\n')));
    EXPECT_LT(wrapped.indexOf(QLatin1Char('\n')), 60);

    falcon::desktop::ConnectionDetail detail;
    detail.rows = {{long_url.toStdString(), "HTTP", "mirror", "active", 0, 0, 0, 0, 0.0}};
    detail.mirror_count = 1;
    ConnectionDetailDialog dialog(ConnectionDetailDialog::Kind::Mirror,
                                  QStringLiteral("ubuntu.iso"), detail);
    dialog.show();
    QApplication::processEvents();
    ASSERT_EQ(dialog.table()->rowCount(), 1);
    EXPECT_TRUE(dialog.table()->item(0, 0)->text().contains(QLatin1Char('\n')));
    EXPECT_LE(dialog.sizeHint().width(), 900);
}

TEST(ConnectionDetailDialogTest, ChipsExposeMirrorPeerAndDht)
{
    using falcon::desktop::ConnectionDetailDialog;
    int opened = 0;
    QWidget host;
    falcon::desktop::ConnectionDetail detail;
    detail.mirror_count = 2;
    detail.peer_count = 3;
    detail.dht_count = 4;
    auto* chips = falcon::desktop::make_connection_chips(
        detail, &host, [&](ConnectionDetailDialog::Kind) { ++opened; });
    ASSERT_NE(chips, nullptr);
    auto* mirror = chips->findChild<QPushButton*>(QStringLiteral("connChipMirror"));
    auto* peer = chips->findChild<QPushButton*>(QStringLiteral("connChipPeer"));
    auto* dht = chips->findChild<QPushButton*>(QStringLiteral("connChipDht"));
    ASSERT_NE(mirror, nullptr);
    ASSERT_NE(peer, nullptr);
    ASSERT_NE(dht, nullptr);
    EXPECT_TRUE(mirror->isEnabled());
    EXPECT_TRUE(peer->isEnabled());
    EXPECT_TRUE(dht->isEnabled());
    mirror->click();
    peer->click();
    dht->click();
    EXPECT_EQ(opened, 3);

    auto* disabled = falcon::desktop::make_connection_chips(
        falcon::desktop::ConnectionDetail{}, &host,
        [&](ConnectionDetailDialog::Kind) { ++opened; });
    EXPECT_FALSE(disabled->findChild<QPushButton*>(QStringLiteral("connChipMirror"))->isEnabled());
    EXPECT_FALSE(disabled->findChild<QPushButton*>(QStringLiteral("connChipPeer"))->isEnabled());
    EXPECT_FALSE(disabled->findChild<QPushButton*>(QStringLiteral("connChipDht"))->isEnabled());
    EXPECT_EQ(opened, 3);
}
