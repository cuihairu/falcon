// Verify the collapsible sections, login boundary, workspace and persistent feature flags.
#include "services/nearby_browser.hpp"
#include "widgets/toast_host.hpp"
#include "widgets/ui_components.hpp"
#include "widgets/top_bar.hpp"
#include "pages/download_page.hpp"
#include "pages/upload_page.hpp"
#include "services/device_transfer_types.hpp"
#include "pages/social_pages.hpp"
#include "dialogs/flow_dialogs.hpp"
#include "utils/format_utils.hpp"
#include <QComboBox>
#include <QListWidget>
#include <QClipboard>
#include <QDateEdit>
#include <QProgressBar>
#include <QHeaderView>
#include <QStatusBar>
#include <QEnterEvent>
#include <QColor>
#include <QMouseEvent>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <QGroupBox>
#include "services/localsend_transfer_service.hpp"
#include <QUdpSocket>
#include "pages/library_page.hpp"
#include "pages/my_library_page.hpp"
#include "pages/communication_pages.hpp"
#include "pages/lan_resources_page.hpp"
#include "pages/device_pages.hpp"
#include <QPlainTextEdit>
#include <gtest/gtest.h>

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QFile>
#include <QFrame>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QRect>
#include <QDialog>
#include <QDialogButtonBox>
#include <QKeyEvent>
#include <QScopedPointer>
#include <QMenu>
#include <QSettings>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QSystemTrayIcon>
#include <QStringList>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include <memory>

#include "main_window.hpp"
#include "services/local_store.hpp"
#include "navigation/sidebar.hpp"
#include "pages/settings_page.hpp"
#include "services/search_engine_catalog.hpp"
#include "widgets/tray_menu.hpp"

namespace {

falcon::desktop::SideBar* find_sidebar_child(QWidget* root)
{
    return root->findChild<falcon::desktop::SideBar*>();
}

/// Push a widget through the event loop so visibility/layout settles.
void settle(QWidget& widget)
{
    widget.resize(1120, 760);
    widget.show();
    for (int i = 0; i < 6; ++i) {
        QApplication::processEvents();
        QApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    }
}

QPushButton* nav_button(QWidget& root, const QString& text)
{
    const auto buttons = root.findChildren<QPushButton*>();
    for (auto* button : buttons) {
        if (button->text() == text && button->isVisibleTo(&root)) {
            return button;
        }
    }
    return nullptr;
}

int visible_button_count(QWidget& root, const QStringList& texts)
{
    int count = 0;
    const auto buttons = root.findChildren<QPushButton*>();
    for (auto* button : buttons) {
        if (texts.contains(button->text()) && button->isVisibleTo(&root)) {
            ++count;
        }
    }
    return count;
}

} // namespace

TEST(SidebarFeatureFlags, SectionsExpandAndSocialRequiresLogin)
{
    falcon::desktop::SideBar sidebar;
    settle(sidebar);
    EXPECT_EQ(nav_button(sidebar, "账号与社交"), nullptr);
    sidebar.select_page("nearby");
    for (const auto& name : {"附近设备", "配对与同步", "存储节点"}) EXPECT_NE(nav_button(sidebar, name), nullptr);
    sidebar.set_signed_in(true);
    sidebar.select_page("messages");
    auto* header = nav_button(sidebar, "账号与社交");
    ASSERT_NE(header, nullptr);
    for (const auto& name : {"我的主页", "我的账号", "消息", "我的好友"}) {
        auto* item = nav_button(sidebar, name);
        ASSERT_NE(item, nullptr);
        EXPECT_GE(item->mapTo(&sidebar, QPoint()).y(), header->mapTo(&sidebar, QPoint()).y() + header->height());
    }
    header->click();
    EXPECT_EQ(nav_button(sidebar, "消息"), nullptr);
    sidebar.activate_page("messages");
    EXPECT_NE(nav_button(sidebar, "消息"), nullptr);
    sidebar.set_signed_in(false);
    EXPECT_EQ(nav_button(sidebar, "消息"), nullptr);
    EXPECT_EQ(nav_button(sidebar, "账号与社交"), nullptr);
}

TEST(SidebarFeatureFlags, LanResourcesEntryIsAvailable)
{
    falcon::desktop::SideBar sidebar;
    settle(sidebar);
    sidebar.select_page(QStringLiteral("lan-resources"));
    EXPECT_NE(nav_button(sidebar, QStringLiteral("局域网资源")), nullptr);

    falcon::desktop::LanResourcesPage page;
    EXPECT_EQ(page.property("route").toString(), QStringLiteral("lan-resources"));
}

TEST(SidebarFeatureFlags, GroupsHideIndependently)
{
    falcon::desktop::SideBar sidebar;
    settle(sidebar);
    sidebar.set_signed_in(true);
    sidebar.select_page("share-records");
    sidebar.select_page("messages");
    sidebar.select_page("nearby");
    sidebar.set_account_features_visible(false);
    // UIP-002: prototype featAccount hides only airdrop/share-groups/share-records; My Shares group and Share Management stay
    EXPECT_EQ(visible_button_count(sidebar, {"分享记录", "消息", "账号与社交",
                                             "我的关注", "我的收藏", "隔空传送", "分享组"}), 0);
    EXPECT_NE(nav_button(sidebar, "分享管理"), nullptr);
    EXPECT_EQ(visible_button_count(sidebar, {"我的分享"}), 1);
    EXPECT_NE(nav_button(sidebar, "附近设备"), nullptr);
    sidebar.set_cross_device_visible(false);
    // UIP-001: prototype featDevices hides only cross-device / nas-nodes; nearby devices and group header stay
    EXPECT_EQ(visible_button_count(sidebar, {"配对与同步", "存储节点"}), 0);
    EXPECT_NE(nav_button(sidebar, "附近设备"), nullptr);
    EXPECT_EQ(visible_button_count(sidebar, {"设备与节点"}), 1);
    sidebar.select_page("lan-resources");
    EXPECT_NE(nav_button(sidebar, "局域网资源"), nullptr);
    sidebar.set_account_features_visible(true);
    EXPECT_NE(nav_button(sidebar, "消息"), nullptr);
    EXPECT_NE(nav_button(sidebar, "设置"), nullptr);
}

namespace {
using namespace std::chrono_literals;

QByteArray dns_name(const QByteArray& text)
{
    QByteArray name;
    for (const auto& part : text.split('.')) name += char(part.size()) + part;
    return name + char(0);
}

QByteArray dns_record(QByteArray owner, int type, QByteArray body, int ttl = 8)
{
    QByteArray result = owner;
    result.append(char(0)).append(char(type)).append(char(0)).append(char(1));
    result.append(3, char(0)).append(char(ttl));
    result.append(char(body.size() >> 8)).append(char(body.size()));
    return result + body;
}

QByteArray reply(const QList<QByteArray>& records)
{
    QByteArray data = QByteArray::fromHex("000084000000000000000000");
    data[7] = char(records.size());
    for (const auto& record : records) data += record;
    return data;
}

const auto service_name = dns_name("_falcon._tcp.local");
const auto host_name = dns_name("test-pc.local");
const auto instance_name = dns_name("desk._falcon._tcp.local");

QByteArray lan_fixture(const QByteArray& label = "desk", int ttl = 8)
{
    // First record starts at offset 12; compress subsequent owner suffixes.
    const auto instance = char(label.size()) + label + QByteArray::fromHex("c00c");
    return reply({dns_record(service_name, 12, instance, ttl),
                  dns_record(instance, 33, QByteArray::fromHex("000000001f90") + host_name, ttl),
                  dns_record(instance, 16, QByteArray::fromHex("036f3d31076e616d653d504303763d31"), ttl),
                  dns_record(host_name, 1, QByteArray::fromHex("c0a8010a"), ttl)});
}

QByteArray storage_fixture(const QByteArray& service, const QByteArray& label, quint16 port)
{
    const auto service_wire = dns_name(service);
    const auto instance = char(label.size()) + label + QByteArray::fromHex("c00c");
    const auto host = dns_name("nas.local");
    QByteArray srv(4, char(0));
    srv.append(char(port >> 8)).append(char(port & 0xff)).append(host);
    QByteArray txt(1, char(8));
    txt += "name=NAS";
    return reply({dns_record(service_wire, 12, instance),
                  dns_record(instance, 33, srv),
                  dns_record(instance, 16, txt),
                  dns_record(host, 1, QByteArray::fromHex("c0a80114"))});
}
} // namespace

TEST(Nearby, BrowseOnlyAndExpireOffline)
{
    falcon::desktop::NearbyCache cache;
    const falcon::desktop::NearbyCache::Time now{};
    cache.reset(4);
    const auto questions = cache.questions(now);
    // Falcon plus the four announced storage service types.
    ASSERT_EQ(questions.size(), 5);
    EXPECT_EQ(questions.front(), QByteArray::fromHex("000000000001000000000000") +
                                  service_name + QByteArray::fromHex("000c0001"));
    EXPECT_FALSE(cache.ingest(questions.front(), 4, now));
    EXPECT_FALSE(cache.ingest(lan_fixture(), 5, now));
    ASSERT_TRUE(cache.ingest(lan_fixture(), 4, now));
    ASSERT_TRUE(cache.ingest(lan_fixture(), 4, now + 4s));
    auto devices = cache.devices(now + 9s);
    ASSERT_EQ(devices.size(), 1);
    EXPECT_EQ(devices.first().name, "PC");
    EXPECT_EQ(devices.first().addresses, QStringList{"192.168.1.10:8080"});
    EXPECT_TRUE(cache.devices(now + 12s).isEmpty());
}

TEST(Nearby, StorageServicesKeepTypeAndMapToSafeStorageProtocol)
{
    struct Case {
        QByteArray service;
        QString protocol;
        QString scheme;
    };
    const QList<Case> cases{
        {QByteArray("_smb._tcp.local"), QStringLiteral("SMB"), QStringLiteral("smb://")},
        {QByteArray("_webdav._tcp.local"), QStringLiteral("WebDAV"), QStringLiteral("http://")},
        {QByteArray("_sftp-ssh._tcp.local"), QStringLiteral("SFTP"), QStringLiteral("sftp://")},
        {QByteArray("_afpovertcp._tcp.local"), QStringLiteral("AFP"), QStringLiteral("afp://")},
    };

    for (int i = 0; i < cases.size(); ++i) {
        falcon::desktop::NearbyCache cache;
        const int interface_index = 20 + i;
        const auto now = falcon::desktop::NearbyCache::Time{} + std::chrono::seconds(i);
        cache.reset(interface_index);
        ASSERT_TRUE(cache.ingest(storage_fixture(cases[i].service, "nas", 8080),
                                 interface_index, now));
        const auto devices = cache.devices(now);
        ASSERT_EQ(devices.size(), 1) << cases[i].service.constData();
        EXPECT_EQ(devices.first().channel, QStringLiteral("网络存储"));
        EXPECT_TRUE(devices.first().service_types.contains(QString::fromUtf8(cases[i].service)));

        const auto draft = falcon::desktop::discovered_storage_draft(devices.first());
        EXPECT_EQ(draft.name, QStringLiteral("NAS"));
        EXPECT_EQ(draft.protocol, cases[i].protocol);
        EXPECT_TRUE(draft.endpoint.startsWith(cases[i].scheme));
        EXPECT_EQ(draft.endpoint, cases[i].scheme + QStringLiteral("192.168.1.20:8080"));
        EXPECT_TRUE(falcon::desktop::is_discovered_storage_protocol(cases[i].protocol));
    }
    EXPECT_FALSE(falcon::desktop::is_discovered_storage_protocol(QStringLiteral("FalconDaemon")));
}

TEST(Nearby, OfflineUdpExchangeDoesNotPairOrAdvertise)
{
    // Keep the responder and the browser confined to local ephemeral ports.
    // No external DNS server, multicast privileges or physical LAN is required.
    QUdpSocket responder, browser;
    ASSERT_TRUE(responder.bind(QHostAddress(QHostAddress::LocalHost), 0));
    ASSERT_TRUE(browser.bind(QHostAddress(QHostAddress::LocalHost), 0));
    auto& store = falcon::desktop::LocalStore::instance();
    const auto paired = store.paired_devices().size();
    falcon::desktop::NearbyCache cache;
    cache.reset(1);
    const falcon::desktop::NearbyCache::Time now{};
    const auto request = cache.questions(now).front();
    ASSERT_EQ(browser.writeDatagram(request, QHostAddress::LocalHost, responder.localPort()), request.size());
    ASSERT_TRUE(responder.waitForReadyRead(1000));
    QByteArray incoming(1500, char(0));
    const auto received = responder.readDatagram(incoming.data(), incoming.size());
    ASSERT_EQ(incoming.left(received), request);
    const auto answer = lan_fixture();
    ASSERT_EQ(responder.writeDatagram(answer, QHostAddress::LocalHost, browser.localPort()), answer.size());
    ASSERT_TRUE(browser.waitForReadyRead(1000));
    const auto size = browser.readDatagram(incoming.data(), incoming.size());
    ASSERT_TRUE(cache.ingest(incoming.left(size), 1, now));
    ASSERT_EQ(cache.devices(now).size(), 1);
    EXPECT_EQ(store.paired_devices().size(), paired);
    const auto followups = cache.questions(now);
    // No follow-up records beyond the five service-type queries.
    ASSERT_EQ(followups.size(), 5);
    EXPECT_EQ(followups.front(), request);
}

TEST(Nearby, GoodbyesAndNetworkChangesClearOnlyCandidates)
{
    falcon::desktop::NearbyCache cache;
    const falcon::desktop::NearbyCache::Time now{};
    cache.reset(4);
    ASSERT_TRUE(cache.ingest(lan_fixture(), 4, now));
    ASSERT_TRUE(cache.ingest(lan_fixture("second"), 4, now));
    EXPECT_EQ(cache.devices(now).size(), 2);
    ASSERT_TRUE(cache.ingest(reply({dns_record(service_name, 12, instance_name, 0)}), 4, now));
    EXPECT_EQ(cache.devices(now).size(), 1);
    cache.reset(5);
    EXPECT_TRUE(cache.devices(now).isEmpty());
    EXPECT_FALSE(cache.ingest(lan_fixture(), 4, now));
    EXPECT_TRUE(cache.devices(now).isEmpty());
}

TEST(Nearby, FollowUpResolutionAndScopedIpv6)
{
    falcon::desktop::NearbyCache cache;
    const falcon::desktop::NearbyCache::Time now{};
    cache.reset(7);
    ASSERT_TRUE(cache.ingest(reply({dns_record(service_name, 12, instance_name)}), 7, now));
    EXPECT_EQ(cache.questions(now).size(), 7);
    ASSERT_TRUE(cache.ingest(reply({
        dns_record(instance_name, 33, QByteArray::fromHex("000000001f90") + host_name),
        dns_record(instance_name, 16, QByteArray::fromHex("03763d32"))}), 7, now));
    EXPECT_EQ(cache.questions(now).size(), 7);
    EXPECT_TRUE(cache.devices(now).isEmpty());
    ASSERT_TRUE(cache.ingest(reply({dns_record(host_name, 28,
        QByteArray::fromHex("fe800000000000000000000000000001"), 3)}), 7, now));
    const auto devices = cache.devices(now);
    ASSERT_EQ(devices.size(), 1);
    EXPECT_EQ(devices.first().addresses, QStringList{"[fe80::1%7]:8080"});
    EXPECT_FALSE(devices.first().compatible);
    EXPECT_TRUE(cache.devices(now + 3s).isEmpty());
}

TEST(Nearby, RejectTruncatedAnswersAndCyclicNamesAtomically)
{
    falcon::desktop::NearbyCache cache;
    const falcon::desktop::NearbyCache::Time now{};
    cache.reset(1);
    const auto packet = lan_fixture();
    for (int n = 0; n < packet.size(); ++n) EXPECT_FALSE(cache.ingest(packet.left(n), 1, now));
    EXPECT_FALSE(cache.ingest(reply({dns_record(QByteArray::fromHex("c00c"), 12, instance_name)}), 1, now));
    EXPECT_TRUE(cache.devices(now).isEmpty());
    EXPECT_EQ(cache.questions(now).size(), 5);
}

TEST(Nearby, NoDiscoveryOrAdvertisingByDefault)
{
    falcon::desktop::NearbyPage page;
    settle(page);
    auto* option = page.findChild<QCheckBox*>("browseNearby");
    ASSERT_NE(option, nullptr);
    EXPECT_FALSE(option->isChecked());
    auto* browser = page.findChild<falcon::desktop::NearbyBrowser*>();
    ASSERT_NE(browser, nullptr);
    EXPECT_FALSE(browser->active());
    EXPECT_TRUE(browser->devices().isEmpty());
    EXPECT_TRUE(browser->findChildren<QUdpSocket*>().isEmpty());
}

TEST(Workspace, MessagesKeepDraftsAndUnreadSeparate)
{
    falcon::desktop::MessagesPage page;
    int count = 0;
    QObject::connect(&page, &falcon::desktop::MessagesPage::unread_changed,
                     [&count](int n) { count = n; });
    page.set_contacts({{"first", "Alice", true}, {"second", "Bob", true}});
    settle(page);
    auto* editor = page.findChild<QPlainTextEdit*>();
    ASSERT_NE(editor, nullptr);
    editor->setPlainText("draft");
    page.receive("second", "incoming");
    EXPECT_EQ(count, 1);
    page.select_contact("second");
    EXPECT_EQ(count, 0);
    EXPECT_TRUE(editor->toPlainText().isEmpty());
    page.select_contact("first");
    EXPECT_EQ(editor->toPlainText(), "draft");
    page.reset();
    EXPECT_TRUE(editor->toPlainText().isEmpty());
    EXPECT_FALSE(editor->isEnabled());
}

TEST(Workspace, FavoritesRouteAndLegacyDownload)
{
    const QString url = "https://example.invalid/one.zip";
    QSettings().setValue("favorites/links", QStringList{url});
    falcon::desktop::LibraryPage page;
    QString selected;
    QObject::connect(&page, &falcon::desktop::LibraryPage::download_requested,
                     [&selected](const QString& value) { selected = value; });
    page.open("favorites");
    settle(page);
    auto* download = nav_button(page, "下载");
    ASSERT_NE(download, nullptr);
    download->click();
    EXPECT_EQ(selected, url);
    auto* remove = nav_button(page, "★ 取消收藏");
    ASSERT_NE(remove, nullptr);
    remove->click();
    EXPECT_TRUE(QSettings().value("favorites/links").toStringList().isEmpty());
}

TEST(Workspace, LibraryDetailPreservesBackContextAndStarInPlace)
{
    QVariantMap item;
    item.insert(QStringLiteral("id"), QStringLiteral("item-1"));
    item.insert(QStringLiteral("title"), QStringLiteral("测试电影包.zip"));
    item.insert(QStringLiteral("description"), QStringLiteral("详情描述文本"));
    item.insert(QStringLiteral("state"), QStringLiteral("published"));
    item.insert(QStringLiteral("listed"), true);
    item.insert(QStringLiteral("url"), QStringLiteral("https://example.invalid/movie.zip"));
    item.insert(QStringLiteral("category"), QStringLiteral("软件"));
    QSettings().setValue(QStringLiteral("library/guest/items"), QVariantList{item});
    QSettings().remove(QStringLiteral("library/guest/stars"));

    falcon::desktop::LibraryPage page;
    QString last_route;
    QObject::connect(&page, &falcon::desktop::LibraryPage::route_changed,
                     [&last_route](const QString& r) { last_route = r; });

    page.open(QStringLiteral("catalog"), {}, 0);
    settle(page);
    auto* search = page.findChild<QLineEdit*>();
    ASSERT_NE(search, nullptr);
    search->setText(QStringLiteral("测试电影"));
    QApplication::processEvents();

    auto* detail_btn = nav_button(page, QStringLiteral("详情"));
    ASSERT_NE(detail_btn, nullptr);
    detail_btn->click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    EXPECT_EQ(page.property("route").toString(), QStringLiteral("resource"));
    EXPECT_EQ(last_route, QStringLiteral("resource"));
    EXPECT_EQ(nav_button(page, QStringLiteral("详情")), nullptr) << "详情页不应残留列表卡片的详情按钮";

    // star inside detail: toggle storage and text in place, do not kick back to list
    auto* star = nav_button(page, QStringLiteral("☆ 收藏"));
    ASSERT_NE(star, nullptr);
    star->click();
    EXPECT_EQ(page.property("route").toString(), QStringLiteral("resource"));
    EXPECT_NE(nav_button(page, QStringLiteral("★ 取消收藏")), nullptr);
    EXPECT_TRUE(QSettings().value(QStringLiteral("library/guest/stars")).toStringList()
                    .contains(QStringLiteral("item-1")));

    // Back: restore original route and search query, and emit route_changed
    auto* back = nav_button(page, QStringLiteral("返回"));
    ASSERT_NE(back, nullptr);
    back->click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QApplication::processEvents();
    EXPECT_EQ(page.property("route").toString(), QStringLiteral("catalog"));
    EXPECT_EQ(last_route, QStringLiteral("catalog"));
    search = page.findChild<QLineEdit*>();
    ASSERT_NE(search, nullptr);
    EXPECT_EQ(search->text(), QStringLiteral("测试电影"));
    EXPECT_NE(nav_button(page, QStringLiteral("详情")), nullptr);

    QSettings().remove(QStringLiteral("library/guest/items"));
    QSettings().remove(QStringLiteral("library/guest/stars"));
}

TEST(Workspace, ShareManagementWithdrawConfirmAndFavoritesCleanup)
{
    const QString items_key = QStringLiteral("library/guest/items");
    const QString stars_key = QStringLiteral("library/guest/stars");
    QSettings().remove(QStringLiteral("favorites/links"));
    QSettings().remove(QStringLiteral("favorites/paths"));

    const auto make_item = [](const QString& id, const QString& title, const QString& state) {
        QVariantMap m;
        m.insert(QStringLiteral("id"), id);
        m.insert(QStringLiteral("title"), title);
        m.insert(QStringLiteral("state"), state);
        m.insert(QStringLiteral("listed"), state == QStringLiteral("published"));
        m.insert(QStringLiteral("url"), QStringLiteral("https://example.invalid/") + id + QStringLiteral(".zip"));
        return m;
    };
    QSettings().setValue(items_key, QVariantList{
        make_item(QStringLiteral("it-a"), QStringLiteral("链接包甲.zip"), QStringLiteral("published")),
        make_item(QStringLiteral("it-b"), QStringLiteral("链接包乙.zip"), QStringLiteral("published")),
        make_item(QStringLiteral("it-c"), QStringLiteral("已撤丙.zip"), QStringLiteral("withdrawn"))
    });
    QSettings().setValue(stars_key, QStringList{
        QStringLiteral("it-a"), QStringLiteral("it-b"), QStringLiteral("it-c")});

    bool allow = false;
    QString last_prompt;
    falcon::desktop::LibraryPage page;
    page.set_confirm_withdraw_for_test([&](const QString& prompt) {
        last_prompt = prompt;
        return allow;
    });
    page.open(QStringLiteral("share-management"), {}, 0);
    settle(page);

    // compact card adds Detail entry to open detail view
    auto* detail_btn = nav_button(page, QStringLiteral("详情"));
    ASSERT_NE(detail_btn, nullptr);
    detail_btn->click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(page.property("route").toString(), QStringLiteral("resource"));
    auto* back = nav_button(page, QStringLiteral("返回"));
    ASSERT_NE(back, nullptr);
    back->click();
    QApplication::processEvents();

    QList<QPushButton*> withdraw_buttons;
    for (auto* b : page.findChildren<QPushButton*>()) {
        if (b->text() == QStringLiteral("撤销") && b->isVisibleTo(&page)) withdraw_buttons.append(b);
    }
    ASSERT_FALSE(withdraw_buttons.isEmpty());

    // No: state and favorites unchanged
    allow = false;
    withdraw_buttons.first()->click();
    EXPECT_FALSE(last_prompt.isEmpty());
    EXPECT_TRUE(last_prompt.contains(QStringLiteral("失效")));
    auto items = QSettings().value(items_key).toList();
    bool still_published_a = false;
    for (const auto& v : items) {
        const auto m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() == QStringLiteral("it-a")) {
            still_published_a = m.value(QStringLiteral("state")).toString() == QStringLiteral("published");
        }
    }
    EXPECT_TRUE(still_published_a);
    EXPECT_TRUE(QSettings().value(stars_key).toStringList().contains(QStringLiteral("it-a")));

    // click Withdraw on the card for it-a (find button in row/card containing title or iterate by entry:
    // allow only matching prompt containing target title
    allow = true;
    bool withdraw_done = false;
    page.set_confirm_withdraw_for_test([&](const QString& prompt) {
        last_prompt = prompt;
        return prompt.contains(QStringLiteral("链接包甲"));
    });
    for (auto* btn : withdraw_buttons) {
        btn->click();
        QApplication::processEvents();
        for (const auto& v : QSettings().value(items_key).toList()) {
            const auto m = v.toMap();
            if (m.value(QStringLiteral("id")).toString() == QStringLiteral("it-a")
                && m.value(QStringLiteral("state")).toString() == QStringLiteral("withdrawn")) {
                withdraw_done = true;
            }
        }
        if (withdraw_done) break;
    }
    EXPECT_TRUE(withdraw_done);
    EXPECT_FALSE(QSettings().value(stars_key).toStringList().contains(QStringLiteral("it-a")));

    // favorites only show published items still in stars: it-c is in stars but withdrawn and must not appear
    page.open(QStringLiteral("favorites"));
    settle(page);
    bool withdrawn_visible = false;
    bool published_visible = false;
    for (const auto* label : page.findChildren<QLabel*>()) {
        if (!label->isVisibleTo(&page)) continue;
        if (label->text() == QStringLiteral("已撤丙.zip")) withdrawn_visible = true;
        if (label->text() == QStringLiteral("链接包乙.zip")) published_visible = true;
    }
    EXPECT_FALSE(withdrawn_visible) << "已撤销项不得在「我的收藏」残留";
    EXPECT_TRUE(published_visible);

    QSettings().remove(items_key);
    QSettings().remove(stars_key);
}

TEST(Workspace, ShareManagementScopeUntilAndTabs)
{
    const QString items_key = QStringLiteral("library/guest/items");
    QSettings().setValue(items_key, QVariantList{});
    const QString today = QDate::currentDate().toString(Qt::ISODate);
    const QString past = QStringLiteral("2020-01-01");
    const QString future = QDate::currentDate().addDays(15).toString(Qt::ISODate);

    const auto item = [](const QString& id, const QString& title, const QString& state,
                         const QVariant& scope = QVariant(), const QString& until = {},
                         bool listed = true) {
        QVariantMap m;
        m.insert(QStringLiteral("id"), id);
        m.insert(QStringLiteral("title"), title);
        m.insert(QStringLiteral("state"), state);
        m.insert(QStringLiteral("listed"), listed);
        m.insert(QStringLiteral("url"), QStringLiteral("https://example.invalid/") + id + QStringLiteral(".zip"));
        if (scope.isValid()) m.insert(QStringLiteral("scope"), scope);
        if (!until.isEmpty()) m.insert(QStringLiteral("until"), until);
        return m;
    };
    QSettings().setValue(items_key, QVariantList{
        item(QStringLiteral("s-pub"), QStringLiteral("公开样本"), QStringLiteral("published"), QStringLiteral("public")),
        item(QStringLiteral("s-link"), QStringLiteral("仅链接样本"), QStringLiteral("published"), QStringLiteral("link"), future),
        item(QStringLiteral("s-priv"), QStringLiteral("仅自己样本"), QStringLiteral("published"), QStringLiteral("private")),
        item(QStringLiteral("s-exp"), QStringLiteral("过期样本"), QStringLiteral("published"), QStringLiteral("public"), past),
        item(QStringLiteral("s-wd"), QStringLiteral("已撤样本"), QStringLiteral("withdrawn"), QStringLiteral("public")),
        item(QStringLiteral("s-draft"), QStringLiteral("草稿样本"), QStringLiteral("draft"), QStringLiteral("private"), {}, false),
        item(QStringLiteral("s-legacy"), QStringLiteral("旧无scope样本"), QStringLiteral("published"), QVariant(), {}, true)
    });

    falcon::desktop::LibraryPage page;
    const auto label_visible = [&page](const QString& text) {
        for (const auto* l : page.findChildren<QLabel*>()) {
            if (l->text() == text && l->isVisibleTo(&page)) return true;
        }
        return false;
    };

    struct TabExpect { int section; QStringList present; QStringList absent; };
    const QList<TabExpect> expectations = {
        {0, {QStringLiteral("公开样本"), QStringLiteral("仅自己样本"), QStringLiteral("旧无scope样本")},
            {QStringLiteral("仅链接样本"), QStringLiteral("过期样本"), QStringLiteral("已撤样本"), QStringLiteral("草稿样本")}},
        {1, {QStringLiteral("仅链接样本")},
            {QStringLiteral("公开样本"), QStringLiteral("过期样本")}},
        {3, {QStringLiteral("草稿样本")},
            {QStringLiteral("公开样本"), QStringLiteral("仅自己样本")}},
        {4, {QStringLiteral("过期样本"), QStringLiteral("已撤样本")},
            {QStringLiteral("公开样本"), QStringLiteral("仅链接样本"), QStringLiteral("草稿样本")}}
    };
    for (const auto& exp : expectations) {
        page.open(QStringLiteral("share-management"), {}, exp.section);
        settle(page);
        for (const auto& t : exp.present) EXPECT_TRUE(label_visible(t)) << "section " << exp.section << " 应有 " << t.toStdString();
        for (const auto& t : exp.absent) EXPECT_FALSE(label_visible(t)) << "section " << exp.section << " 不应有 " << t.toStdString();
    }
    page.open(QStringLiteral("share-management"), {}, 4);
    settle(page);
    EXPECT_NE(nav_button(page, QStringLiteral("已撤销或过期")), nullptr);

    // edit form: visibility scope + expiry date persisted and jumps to matching tab
    QVariantMap form_item = item(QStringLiteral("f-1"), QStringLiteral("表单源.bin"), QStringLiteral("published"),
                                 QStringLiteral("private"), {}, false);
    form_item.insert(QStringLiteral("path"), QStringLiteral("/tmp/form-src.bin"));
    form_item.remove(QStringLiteral("url"));
    form_item.insert(QStringLiteral("url"), QString());
    QSettings().setValue(items_key, QVariantList{form_item});
    page.open(QStringLiteral("share-management"), {}, 0);
    settle(page);
    auto* edit_btn = nav_button(page, QStringLiteral("编辑"));
    ASSERT_NE(edit_btn, nullptr);

    bool saved_clicked = false;
    QTimer timer;
    timer.setInterval(20);
    QObject::connect(&timer, &QTimer::timeout, &page, [&]() {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* scope = dialog->findChild<QComboBox*>(QStringLiteral("editScopeCombo"));
        auto* perm = dialog->findChild<QCheckBox*>(QStringLiteral("editUntilPermanent"));
        auto* date = dialog->findChild<QDateEdit*>(QStringLiteral("editUntilDate"));
        if (!scope || !perm || !date) return;
        scope->setCurrentIndex(scope->findData(QStringLiteral("link")));
        perm->setChecked(false);
        date->setDate(QDate::currentDate().addDays(15));
        for (auto* b : dialog->findChildren<QPushButton*>()) {
            if (b->text() == QStringLiteral("发布预览") && b->isEnabled()) {
                saved_clicked = true;
                b->click();
                return;
            }
        }
    });
    timer.start();
    edit_btn->click();
    timer.stop();
    ASSERT_TRUE(saved_clicked);

    bool found = false;
    for (const auto& v : QSettings().value(items_key).toList()) {
        const auto m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() == QStringLiteral("f-1")) {
            found = true;
            EXPECT_EQ(m.value(QStringLiteral("scope")).toString(), QStringLiteral("link"));
            EXPECT_EQ(m.value(QStringLiteral("until")).toString(), future);
            EXPECT_EQ(m.value(QStringLiteral("listed")).toBool(), false);
        }
    }
    EXPECT_TRUE(found);
    EXPECT_EQ(page.property("route").toString(), QStringLiteral("share-management"));
    bool link_tab_checked = false;
    for (const auto* b : page.findChildren<QPushButton*>()) {
        if (b->text() == QStringLiteral("分享链接") && b->isChecked()) link_tab_checked = true;
    }
    EXPECT_TRUE(link_tab_checked) << "scope=link 发布预览后应跳到「分享链接」页签";

    // also cover permanent case (empty until): re-checking permanent clears until string
    QSettings().remove(items_key);
}

TEST(SettingsNavigation, ShowConnectionSettingsChecksConnectionCategory)
{
    falcon::desktop::SettingsPage page;
    settle(page);
    page.show_connection_settings();
    QPushButton* connection = nullptr;
    for (auto* b : page.findChildren<QPushButton*>("settingsCategory")) {
        if (b->text() == QStringLiteral("网络连接")) connection = b;
    }
    ASSERT_NE(connection, nullptr);
    EXPECT_TRUE(connection->isChecked());
}

TEST(Workspace, SettingsSearchAndDirectNavigation)
{
    falcon::desktop::SettingsPage page;
    settle(page);
    auto* search = page.findChild<QLineEdit*>("downloadFilter");
    ASSERT_NE(search, nullptr);
    search->setText("上传与做种");
    EXPECT_NE(nav_button(page, "上传与做种"), nullptr);
    EXPECT_EQ(nav_button(page, "外观"), nullptr);
    page.show_search_engines();
    ASSERT_NE(nav_button(page, "资源站"), nullptr);
    EXPECT_TRUE(nav_button(page, "资源站")->isChecked());
    EXPECT_TRUE(search->text().isEmpty());
}

// A settings row is a QVBoxLayout nested in its card's layout, so membership is
// recovered by walking the card layout for the row title (UIC-019).
static QBoxLayout* find_settings_row(QBoxLayout* card_layout, const QString& row_title)
{
    if (!card_layout) return nullptr;
    for (int i = 0; i < card_layout->count(); ++i) {
        auto* row = qobject_cast<QBoxLayout*>(card_layout->itemAt(i)->layout());
        if (!row) continue;
        for (int j = 0; j < row->count(); ++j) {
            auto* cell = qobject_cast<QBoxLayout*>(row->itemAt(j)->layout());
            if (!cell) continue;
            for (int k = 0; k < cell->count(); ++k) {
                const auto* label = qobject_cast<const QLabel*>(cell->itemAt(k)->widget());
                if (label && label->text() == row_title) return row;
            }
        }
    }
    return nullptr;
}

static QGroupBox* find_settings_card(const falcon::desktop::SettingsPage& page,
                                    const QString& row_title)
{
    for (auto* group : page.findChildren<QGroupBox*>()) {
        if (find_settings_row(qobject_cast<QBoxLayout*>(group->layout()), row_title))
            return group;
    }
    return nullptr;
}

static QSpinBox* find_settings_spin(const falcon::desktop::SettingsPage& page,
                                   const QString& row_title)
{
    for (auto* group : page.findChildren<QGroupBox*>()) {
        auto* row = find_settings_row(qobject_cast<QBoxLayout*>(group->layout()), row_title);
        if (!row) continue;
        for (int j = 0; j < row->count(); ++j) {
            if (auto* spin = qobject_cast<QSpinBox*>(row->itemAt(j)->widget()))
                return spin;
        }
    }
    return nullptr;
}

TEST(SettingsFeatureFlags, StorageCardOwnsDownloadDirAndNodeEntry)
{
    falcon::desktop::SettingsPage page;
    settle(page);

    // The download directory and the storage node entry live on the storage
    // screen; the trash retention stays a Qt extension next to them.
    ASSERT_NE(find_settings_card(page, QStringLiteral("默认下载目录")), nullptr);
    EXPECT_EQ(find_settings_card(page, QStringLiteral("默认下载目录"))->title(),
              QStringLiteral("存储位置"));
    ASSERT_NE(find_settings_card(page, QStringLiteral("管理存储节点")), nullptr);
    EXPECT_EQ(find_settings_card(page, QStringLiteral("管理存储节点"))->title(),
              QStringLiteral("存储位置"));
    ASSERT_NE(find_settings_card(page, QStringLiteral("文件保留")), nullptr);
    EXPECT_EQ(find_settings_card(page, QStringLiteral("文件保留"))->title(),
              QStringLiteral("回收站"));

    // The download limits sit on the download card, the upload limit on the
    // upload & seeding screen.
    ASSERT_NE(find_settings_card(page, QStringLiteral("单任务限速")), nullptr);
    EXPECT_EQ(find_settings_card(page, QStringLiteral("单任务限速"))->title(),
              QStringLiteral("下载"));
    ASSERT_NE(find_settings_card(page, QStringLiteral("全局下载限速")), nullptr);
    EXPECT_EQ(find_settings_card(page, QStringLiteral("全局下载限速"))->title(),
              QStringLiteral("下载"));
    ASSERT_NE(find_settings_card(page, QStringLiteral("全局上传限速")), nullptr);
    EXPECT_EQ(find_settings_card(page, QStringLiteral("全局上传限速"))->title(),
              QStringLiteral("限速"));

    // Concurrency goes to 99 instead of the hardcoded ten.
    auto* concurrency = find_settings_spin(page, QStringLiteral("最大并发下载数"));
    ASSERT_NE(concurrency, nullptr);
    EXPECT_EQ(concurrency->maximum(), 99);
    concurrency->setValue(40);
    EXPECT_EQ(page.get_max_concurrent_downloads(), 40);

    // The storage node entry asks for the device & node screen.
    int node_emits = 0;
    QObject::connect(&page, &falcon::desktop::SettingsPage::storage_nodes_requested,
                     [&node_emits] { ++node_emits; });
    int entries = 0;
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->accessibleName() == QStringLiteral("管理存储节点")) {
            ++entries;
            button->click();
        }
    }
    EXPECT_EQ(entries, 1) << "存储页应有一枚「设备与节点」入口";
    EXPECT_EQ(node_emits, 1) << "入口点击应发出 storage_nodes_requested";
}

// 分段文案回归（差异 67 已修后又被 93f68ce3 回退）：任务列表视图分段保留后缀
TEST(SettingsFeatureFlags, ViewSegmentedKeepsPrototypeLabels)
{
    falcon::desktop::SettingsPage page;
    settle(page);

    const auto groups = page.findChildren<QGroupBox*>();
    const auto view_it = std::find_if(groups.begin(), groups.end(), [](QGroupBox* group) {
        return group->title() == QStringLiteral("外观");
    });
    ASSERT_NE(view_it, groups.end());
    const auto view_buttons = (*view_it)->findChildren<QPushButton*>();
    const auto labels = std::find_if(view_buttons.begin(), view_buttons.end(),
        [](QPushButton* button) { return button->text() == QStringLiteral("卡片视图（默认）"); });
    ASSERT_NE(labels, view_buttons.end()) << "卡片视图分段应保留（默认）后缀";
    const auto alt = std::find_if(view_buttons.begin(), view_buttons.end(),
        [](QPushButton* button) { return button->text() == QStringLiteral("列表视图"); });
    ASSERT_NE(alt, view_buttons.end());
}

// 全局代理改三态分段（隐藏 combo 作模型），手动地址并到一行（UIP-022）
// 剪贴板页文案统一与检测间隔说明/下限（UIP-024）
TEST(SettingsFeatureFlags, ClipboardCopyAndDetectionInterval)
{
    falcon::desktop::SettingsPage page;
    settle(page);

    ASSERT_NE(find_settings_card(page, QStringLiteral("检测间隔")), nullptr);
    EXPECT_EQ(find_settings_card(page, QStringLiteral("检测间隔"))->title(),
              QStringLiteral("剪贴板监听"));
    EXPECT_EQ(find_settings_card(page, QStringLiteral("剪切板监听")), nullptr)
        << "不应再出现「剪切板」错字";

    // Interval: reason printed as a suffix, floor relaxed to 100 ms.
    auto* card = find_settings_card(page, QStringLiteral("检测间隔"));
    auto* row = find_settings_row(qobject_cast<QBoxLayout*>(card->layout()),
                                  QStringLiteral("检测间隔"));
    ASSERT_NE(row, nullptr);
    QSpinBox* spin = nullptr;
    for (int i = 0; i < row->count(); ++i) {
        if (auto* candidate = qobject_cast<QSpinBox*>(row->itemAt(i)->widget()))
            spin = candidate;
    }
    ASSERT_NE(spin, nullptr);
    EXPECT_EQ(spin->suffix(), QStringLiteral(" ms（避免重复触发）"));
    EXPECT_EQ(spin->minimum(), 100);
    EXPECT_EQ(page.get_clipboard_detection_delay(), 1000);
    page.set_clipboard_detection_delay(100);
    EXPECT_EQ(page.get_clipboard_detection_delay(), 100) << "下限应放开到 100ms";
}

TEST(SettingsFeatureFlags, ProxyModeSegmentedDrivesHiddenCombo)
{
    falcon::desktop::SettingsPage page;
    settle(page);

    QPushButton* manual = nullptr;
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("手动配置")) {
            manual = button;
            break;
        }
    }
    ASSERT_NE(manual, nullptr) << "全局代理应有三态分段按钮";
    EXPECT_EQ(manual->objectName(), QStringLiteral("viewSegmentButton"));

    // The prototype keeps type/host/port on one row, not three.
    ASSERT_NE(find_settings_card(page, QStringLiteral("手动代理地址")), nullptr);
    EXPECT_EQ(find_settings_card(page, QStringLiteral("手动代理地址"))->title(),
              QStringLiteral("连接"));
    EXPECT_EQ(find_settings_card(page, QStringLiteral("代理类型")), nullptr)
        << "代理类型行应已并入手动代理地址行";

    EXPECT_EQ(page.proxy_mode(), 0);
    manual->click();
    QApplication::processEvents();
    EXPECT_EQ(page.proxy_mode(), 2) << "点分段应驱动隐藏 combo";
    EXPECT_EQ(QSettings().value(QStringLiteral("proxy/mode")).toInt(), 2)
        << "选择应即时落盘 proxy/mode";
}

TEST(SettingsFeatureFlags, CheckboxesRoundTripAndEmit)
{
    falcon::desktop::SettingsPage page;
    settle(page);

    // Signal emission is exercised through the checkbox toggle below;
    // QSignalSpy would require the Qt Test linkage this target avoids.
    int cross_emits = 0;
    int account_emits = 0;
    QObject::connect(&page,
                     &falcon::desktop::SettingsPage::cross_device_feature_toggled,
                     [&cross_emits](bool) { ++cross_emits; });
    QObject::connect(&page,
                     &falcon::desktop::SettingsPage::account_feature_toggled,
                     [&account_emits](bool) { ++account_emits; });

    EXPECT_TRUE(page.is_cross_device_feature_enabled());
    EXPECT_TRUE(page.is_account_feature_enabled());

    page.set_cross_device_feature_enabled(false);
    EXPECT_FALSE(page.is_cross_device_feature_enabled());
    page.set_account_feature_enabled(false);
    EXPECT_FALSE(page.is_account_feature_enabled());
    // Setter path must not recurse into signals (silent programmatic set).
    EXPECT_EQ(cross_emits, 0);
    EXPECT_EQ(account_emits, 0);

    // User-facing toggle emits the signal for MainWindow to act on, and the
    // two flag checkboxes exist with their accessible names.
    int toggled = 0;
    const auto checkboxes = page.findChildren<QCheckBox*>();
    for (auto* check : checkboxes) {
        if (check->accessibleName() == QStringLiteral("跨设备与节点")) {
            ++toggled;
            check->setChecked(true);
        }
        if (check->accessibleName() == QStringLiteral("账号与分享")) {
            check->setChecked(true);
        }
    }
    EXPECT_EQ(toggled, 1) << "跨设备旗标复选框必须存在且带 accessibleName";
    EXPECT_EQ(cross_emits, 1) << "用户侧勾选必须发出 cross_device_feature_toggled";
    EXPECT_EQ(account_emits, 1) << "用户侧勾选必须发出 account_feature_toggled";
    EXPECT_TRUE(page.is_cross_device_feature_enabled());
    EXPECT_TRUE(page.is_account_feature_enabled());
}

TEST(SettingsFeatureFlags, UploadLimitHasIndependentControl)
{
    falcon::desktop::SettingsPage page;
    settle(page);
    auto* upload = page.findChild<QSpinBox*>("globalUploadSpeedLimitSpin");
    ASSERT_NE(upload, nullptr);
    EXPECT_EQ(page.get_global_upload_speed_limit(), 0);
    upload->setValue(4096);
    EXPECT_EQ(page.get_global_upload_speed_limit(), 4096);
    EXPECT_EQ(page.get_global_speed_limit(), 0);
    page.set_global_upload_speed_limit(8192);
    EXPECT_EQ(upload->value(), 8192);
}

// 资源搜索组的全局参数行（todo UI-RD-002 差异 69）：并发请求数 / 超时时间 /
// 出站代理直接写 engines.json global_settings，SearchService 每次搜索读取。
TEST(SettingsFeatureFlags, SearchEngineGlobalSettingsControlsPersist)
{
    falcon::desktop::SettingsPage page;
    settle(page);

    auto* concurrency = page.findChild<QSpinBox*>("searchConcurrencySpin");
    auto* timeout = page.findChild<QSpinBox*>("searchTimeoutSpin");
    auto* proxy_check = page.findChild<QCheckBox*>("searchProxyCheck");
    auto* proxy_host = page.findChild<QLineEdit*>("searchProxyHostEdit");
    auto* proxy_port = page.findChild<QSpinBox*>("searchProxyPortSpin");
    ASSERT_NE(concurrency, nullptr);
    ASSERT_NE(timeout, nullptr);
    ASSERT_NE(proxy_check, nullptr);

    // UIP-023: card renamed and its rows use the left title/sub-description
    // shape; the proxy switch carries no inline text.
    auto* engines_card = find_settings_card(page, QStringLiteral("并发请求数"));
    ASSERT_NE(engines_card, nullptr);
    EXPECT_EQ(engines_card->title(), QStringLiteral("资源站（发现引擎）"));
    EXPECT_NE(find_settings_card(page, QStringLiteral("出站代理")), nullptr);
    EXPECT_EQ(proxy_check->text(), QString());
    EXPECT_EQ(proxy_check->accessibleName(), QStringLiteral("启用出站代理"));
    ASSERT_NE(proxy_host, nullptr);
    ASSERT_NE(proxy_port, nullptr);

    // 控件默认值与模板一致；代理地址在未启用时不可编辑
    EXPECT_EQ(concurrency->value(), 3);
    EXPECT_EQ(timeout->value(), 30);
    EXPECT_FALSE(proxy_check->isChecked());
    EXPECT_FALSE(proxy_host->isEnabled());
    EXPECT_FALSE(proxy_port->isEnabled());

    // 用户改值即落盘（最后改端口，顺带把主机文本一起持久化）
    concurrency->setValue(5);
    timeout->setValue(45);
    proxy_check->setChecked(true);
    EXPECT_TRUE(proxy_host->isEnabled());
    proxy_host->setText(QStringLiteral("127.0.0.1"));
    proxy_port->setValue(7890);

    falcon::desktop::SearchEngineCatalog catalog(
        falcon::desktop::SearchEngineCatalog::default_path());
    ASSERT_TRUE(catalog.load());
    const auto& settings = catalog.global_settings();
    EXPECT_EQ(settings.parallel_requests, 5);
    EXPECT_EQ(settings.timeout_seconds, 45);
    EXPECT_TRUE(settings.proxy_enabled);
    EXPECT_EQ(settings.proxy_host, "127.0.0.1");
    EXPECT_EQ(settings.proxy_port, 7890);
}

TEST(SidebarHierarchy, ResourcesGroupAndPinnedToolsMatchPrototype)
{
    falcon::desktop::SideBar sidebar;
    settle(sidebar);

    auto* resources_header = nav_button(sidebar, QStringLiteral("我的资源"));
    auto* all_assets = nav_button(sidebar, QStringLiteral("全部资源"));
    auto* cinema = nav_button(sidebar, QStringLiteral("片库海报墙"));
    auto* downloads = nav_button(sidebar, QStringLiteral("下载任务"));
    auto* completed = nav_button(sidebar, QStringLiteral("已完成"));
    ASSERT_NE(resources_header, nullptr);
    ASSERT_NE(all_assets, nullptr);
    ASSERT_NE(cinema, nullptr);
    ASSERT_NE(downloads, nullptr);
    ASSERT_NE(completed, nullptr);
    EXPECT_EQ(all_assets->parentWidget(), cinema->parentWidget());
    EXPECT_NE(all_assets->parentWidget(), downloads->parentWidget());
    EXPECT_GT(all_assets->mapTo(&sidebar, QPoint()).y(),
              resources_header->mapTo(&sidebar, QPoint()).y());

    auto* pinned = sidebar.findChild<QWidget*>(QStringLiteral("sideBarPinned"));
    auto* row = sidebar.findChild<QWidget*>(QStringLiteral("sideBarPinnedRow"));
    auto* divider = sidebar.findChild<QFrame*>(QStringLiteral("sideBarPinnedDivider"));
    ASSERT_NE(pinned, nullptr);
    ASSERT_NE(row, nullptr);
    ASSERT_NE(divider, nullptr);
    auto* recycle = nav_button(sidebar, QStringLiteral("回收站"));
    auto* settings = nav_button(sidebar, QStringLiteral("设置"));
    ASSERT_NE(recycle, nullptr);
    ASSERT_NE(settings, nullptr);
    EXPECT_EQ(recycle->parentWidget(), row);
    EXPECT_EQ(settings->parentWidget(), row);
    ASSERT_NE(row->layout(), nullptr);
    EXPECT_EQ(row->layout()->indexOf(divider), 1);
    EXPECT_GT(recycle->mapTo(&sidebar, QPoint()).y(),
              all_assets->mapTo(&sidebar, QPoint()).y());

    // All primary prototype groups are expanded by default.
    for (const auto& group : {"我的下载", "我的资源", "我的上传", "我的分享",
                              "发现与空间", "设备与节点"}) {
        auto* header = nav_button(sidebar, QString::fromUtf8(group));
        ASSERT_NE(header, nullptr) << group;
        EXPECT_TRUE(header->isChecked()) << group;
    }
    EXPECT_NE(nav_button(sidebar, QStringLiteral("配对与同步")), nullptr);
    EXPECT_NE(nav_button(sidebar, QStringLiteral("存储节点")), nullptr);
    EXPECT_EQ(nav_button(sidebar, QStringLiteral("跨设备")), nullptr);
    EXPECT_EQ(nav_button(sidebar, QStringLiteral("我的设备")), nullptr);
    EXPECT_EQ(nav_button(sidebar, QStringLiteral("偏好设置")), nullptr);

    int trash_count = 0;
    int settings_count = 0;
    QString last_route;
    QObject::connect(&sidebar, &falcon::desktop::SideBar::trashClicked,
                     &sidebar, [&] { ++trash_count; });
    QObject::connect(&sidebar, &falcon::desktop::SideBar::settingsClicked,
                     &sidebar, [&] { ++settings_count; });
    QObject::connect(&sidebar, &falcon::desktop::SideBar::pageRequested,
                     &sidebar, [&](const QString& key) { last_route = key; });
    recycle->click();
    settings->click();
    cinema->click();
    EXPECT_EQ(trash_count, 1);
    EXPECT_EQ(settings_count, 1);
    EXPECT_EQ(last_route, QStringLiteral("cinema"));
}

TEST(SidebarHierarchy, TopBarPrimaryActionUsesCompactSizing)
{
    falcon::desktop::TopBar bar;
    settle(bar);
    QPushButton* primary = nullptr;
    for (auto* button : bar.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("新建下载")) {
            primary = button;
            break;
        }
    }
    ASSERT_NE(primary, nullptr);
    EXPECT_EQ(primary->objectName(), QStringLiteral("primaryButton"));
    EXPECT_EQ(primary->property("topBar").toBool(), true);
    EXPECT_EQ(primary->iconSize(), QSize(14, 14));
}

#include "feature_flags_window_tests.inc"
#include "feature_flags_device_tests.inc"
#include "ui_rd003_window_tests.inc"
int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QApplication app(argc, argv);
    if (!config_root.isValid()) return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config_root.path());
    falcon::desktop::LocalStore::instance(config_root.path());
    // 与生产 main() 同身份（QSettings 落在隔离的 XDG_CONFIG_HOME 内）
    QApplication::setOrganizationName(QStringLiteral("FalconTeam"));
    QApplication::setApplicationName(QStringLiteral("Falcon"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
