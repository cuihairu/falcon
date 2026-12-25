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
    for (const auto& name : {"附近设备", "跨设备", "我的设备"}) EXPECT_NE(nav_button(sidebar, name), nullptr);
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
    EXPECT_EQ(visible_button_count(sidebar, {"跨设备", "我的设备"}), 0);
    EXPECT_NE(nav_button(sidebar, "附近设备"), nullptr);
    EXPECT_EQ(visible_button_count(sidebar, {"设备与节点"}), 1);
    sidebar.select_page("lan-resources");
    EXPECT_NE(nav_button(sidebar, "局域网资源"), nullptr);
    sidebar.set_account_features_visible(true);
    EXPECT_NE(nav_button(sidebar, "消息"), nullptr);
    EXPECT_NE(nav_button(sidebar, "偏好设置"), nullptr);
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

// Test-only door into MainWindow's private quit/save (MainWindow names this
// class a friend). Quit runs the same code the tray 「退出 Falcon」 action is
// wired to, for platforms without a system tray (offscreen).
class MainWindowTestPeer
{
public:
    static void save(falcon::desktop::MainWindow& window) { window.save_settings(); }
    static void notify(falcon::desktop::MainWindow& window, const QString& title,
                       const QString& message, bool error)
    {
        window.notify_user(title, message, error);
    }
    static QPushButton* topbar_messages(falcon::desktop::MainWindow& window)
    {
        if (!window.top_bar_) return nullptr;
        for (auto* b : window.top_bar_->findChildren<QPushButton*>()) {
            if (b->toolTip() == QStringLiteral("消息中心")) return b;
        }
        return nullptr;
    }
    static void inject_account_store(falcon::desktop::MainWindow& window, const QString& path)
    {
        window.account_client_->set_store_path(path);
        window.account_client_->restore_local_session();
        window.sync_account_navigation();
    }
    static bool account_signed_in(falcon::desktop::MainWindow& window)
    {
        return window.account_client_ && window.account_client_->is_signed_in();
    }
    static void sign_out_account(falcon::desktop::MainWindow& window)
    {
        window.account_client_->sign_out_local();
        window.sync_account_navigation();
    }
    static QWidget* current_stack_widget(falcon::desktop::MainWindow& window)
    {
        return window.content_stack_->currentWidget();
    }
    static QWidget* messages_page(falcon::desktop::MainWindow& window)
    {
        return window.messages_;
    }
    static void open_ws(falcon::desktop::MainWindow& window, const QString& key,
                        const QString& author, int section)
    {
        window.open_workspace_page(key, author, section);
    }
    static QWidget* library_page(falcon::desktop::MainWindow& window) { return window.library_; }
    static QWidget* download_page(falcon::desktop::MainWindow& window) { return window.download_page_; }
    static void switch_stack_to(falcon::desktop::MainWindow& window, QWidget* w)
    {
        window.content_stack_->setCurrentWidget(w);
    }
    static void set_account_feature(falcon::desktop::MainWindow& window, bool enabled)
    {
        window.settings_page_->set_account_feature_enabled(enabled);
        window.sync_account_navigation();
    }
    static QString resolve_target(const QVector<falcon::desktop::DevicePickRow>& rows, const QString& pref)
    {
        return falcon::desktop::MainWindow::resolve_preferred_transfer_target(rows, pref);
    }
    static void open_pair_dialog(falcon::desktop::MainWindow& window, const QString& ep)
    {
        window.open_pair_code_dialog(ep);
    }
    static void flush_completions(falcon::desktop::MainWindow& window)
    {
        window.flush_completion_toasts();
    }
    static int toast_cards(falcon::desktop::MainWindow& window)
    {
        return window.toast_host_ ? window.toast_host_->card_count() : 0;
    }
    static QWidget* toast_card_at(falcon::desktop::MainWindow& window, int index)
    {
        return window.toast_host_ ? window.toast_host_->card_at(index) : nullptr;
    }
    static void seed_snapshots(falcon::desktop::MainWindow& window,
                               const std::vector<falcon::daemon::rpc::TaskSnapshot>& s)
    {
        window.latest_task_snapshots_ = s;
    }
    static void fail_task(falcon::desktop::MainWindow& window, falcon::TaskId id, const QString& err)
    {
        window.on_task_failed(id, err);
    }
    static void complete_task(falcon::desktop::MainWindow& window, falcon::TaskId id,
                              const QString& path, int action_code)
    {
        window.settings_page_->set_action_when_completed(action_code);
        window.on_task_completed(id, path);
    }
    static void set_sound_hook(std::function<void()> hook)
    {
        falcon::desktop::MainWindow::notification_sound_hook_ = std::move(hook);
    }
    static QString current_toast_title(falcon::desktop::MainWindow& window)
    {
        if (!window.toast_host_ || !window.toast_host_->isVisible()) return QString();
        QString last;
        for (auto* l : window.toast_host_->findChildren<QLabel*>(QStringLiteral("toastTitleLabel"))) {
            if (!l->isHidden()) last = l->text();
        }
        return last;
    }
    static void quit(falcon::desktop::MainWindow& window) { window.on_tray_quit_clicked(); }
    static void dispatch_close_event(falcon::desktop::MainWindow& window, QCloseEvent& ev)
    {
        window.closeEvent(&ev);
    }
    static bool tray_is_visible(falcon::desktop::MainWindow& window)
    {
        return window.system_tray_ && window.system_tray_->isVisible();
    }
    static void set_tray_visible(falcon::desktop::MainWindow& window, bool on)
    {
        if (window.system_tray_) {
            window.system_tray_->setVisible(on);
        }
    }
};

// F-FLAG-001 cross-process acceptance ("relaunch keeps the group hidden"):
// the real MainWindow ctor runs setup_ui() -> load_settings(), so a persisted
// "off" flag must leave both groups hidden after construction. Quitting goes
// through the real tray-menu action (the same path a user takes); the quit
// path (save_settings) MUST keep them off — a full save that writes the form
// default back turns the group visible on the next launch.
//
// Key names follow the production QSettings identity set in main(): the test
// main uses the same org/app names over an isolated XDG_CONFIG_HOME.
namespace {
constexpr const char* kCrossKey = "desktop/cross_device_feature_enabled";
constexpr const char* kAccountKey = "desktop/account_feature_enabled";

bool persisted_flag(const char* key)
{
    return QSettings().value(QString::fromLatin1(key), true).toBool();
}

// Quit via the real tray-menu action when a tray exists (user path); without
// a system tray (offscreen platform) fall back to the slot the menu is wired
// to — the same save-then-quit body either way.
void quit_window(falcon::desktop::MainWindow& window)
{
    for (auto* action : window.findChildren<QAction*>()) {
        if (action->text() == QString::fromUtf8(falcon::desktop::kTrayQuitActionText)) {
            action->trigger();
            return;
        }
    }
    MainWindowTestPeer::quit(window);
}

// UI-RD-002 差异 50: the prototype marks 「新建任务」 with Ctrl N (toolbar and
// tray). The window action carries QKeySequence::New and opens the add-task
// dialog; the tray item shows the same combination as its hint text.
TEST(MainWindowFeatureFlags, NewTaskShortcutOpensAddDialogAndTrayShowsHint)
{
    falcon::desktop::MainWindow window;
    settle(window);

    QAction* new_task = nullptr;
    for (auto* action : window.findChildren<QAction*>()) {
        if (action->shortcut() == QKeySequence(QKeySequence::New)
            && action->text() == QStringLiteral("新建任务")) {
            new_task = action;
            break;
        }
    }
    ASSERT_NE(new_task, nullptr) << "主窗须挂「新建任务」Ctrl+N 动作";
    EXPECT_EQ(new_task->shortcut(), QKeySequence(QStringLiteral("Ctrl+N")));
    EXPECT_TRUE(new_task->isEnabled());

    // Trigger the shortcut key on the real window; the modal dialog opened by
    // on_new_task_requested is polled for and rejected (cancel).
    int opened = 0;
    bool done = false;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&]() {
        if (done) {
            return;
        }
        QWidget* modal = QApplication::activeModalWidget();
        if (!modal) {
            return;
        }
        done = true;
        ++opened;
        if (auto* dialog = qobject_cast<QDialog*>(modal)) {
            dialog->reject();
        }
        poll.stop();
    });
    poll.start(5);
    // QTest lives in Qt6::Test; tests only need Qt6::Gui, so feed the key
    // events straight to the window (same path a real key press takes)
    const int key = Qt::Key_N;
    QKeyEvent press(QEvent::KeyPress, key, Qt::ControlModifier);
    QApplication::sendEvent(&window, &press);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::ControlModifier);
    QApplication::sendEvent(&window, &release);
    // local QTimer with context (no contextless singleShot capturing stack refs -
    // if test exits early, the 3s timeout timer fires inside a later test with dangling stack references)
    QTimer safety;
    QObject::connect(&safety, &QTimer::timeout, &safety, [&]() {
        done = true;
        poll.stop();
    });
    safety.start(3000);
    while (!done) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    EXPECT_EQ(opened, 1) << "Ctrl+N 触发须打开添加下载对话框";

    // Menu text is checked on a stand-alone build (no system tray under the
    // offscreen platform, so the window does not own one). The hint must stay
    // in sync with the shortcut above.
    bool hint = false;
    QScopedPointer<QMenu> tray_menu(
        falcon::desktop::build_tray_menu(nullptr, falcon::desktop::TrayMenuHooks{}));
    for (auto* action : tray_menu->actions()) {
        if (action->text().startsWith(QStringLiteral("新建任务"))
            && action->text().endsWith(QStringLiteral("Ctrl+N"))) {
            hint = true;
        }
    }
    EXPECT_TRUE(hint) << "托盘「新建任务」须展示 Ctrl+N 提示";

    quit_window(window);
}

} // namespace

TEST(MainWindowFeatureFlags, RelaunchKeepsGroupsHiddenAndQuitSaveIsStable)
{
    const QStringList flagged = {
        QStringLiteral("跨设备"), QStringLiteral("我的设备"),
        QStringLiteral("附近设备"), QStringLiteral("我的账号"),
        QStringLiteral("我的好友"), QStringLiteral("隔空传送"),
        QStringLiteral("分享组"), QStringLiteral("分享记录")};
    QSettings().remove(QString::fromLatin1(kCrossKey));
    QSettings().remove(QString::fromLatin1(kAccountKey));

    // 首启：用户在设置页关掉两开关（与用户勾选同一条 toggled 路径），
    // 随即托盘退出。窗口析构后再看落盘——同一进程内第二个 MainWindow
    // 活着时 QSettings 后端重读的可见性不是用户场景（每次启动一个进程）。
    {
        falcon::desktop::MainWindow window;
        settle(window);
        falcon::desktop::SideBar* sidebar = find_sidebar_child(&window);
        ASSERT_NE(sidebar, nullptr);
        falcon::desktop::SettingsPage* page =
            window.findChild<falcon::desktop::SettingsPage*>();
        ASSERT_NE(page, nullptr);
        QCheckBox* cross_box = nullptr;
        QCheckBox* account_box = nullptr;
        for (auto* box : page->findChildren<QCheckBox*>()) {
            if (box->accessibleName() == QStringLiteral("跨设备与节点")) {
                cross_box = box;
            } else if (box->accessibleName() == QStringLiteral("账号与分享")) {
                account_box = box;
            }
        }
        ASSERT_NE(cross_box, nullptr);
        ASSERT_NE(account_box, nullptr);
        cross_box->setChecked(false);
        account_box->setChecked(false);
        EXPECT_EQ(visible_button_count(*sidebar, flagged), 0);
        MainWindowTestPeer::quit(window);
    }
    EXPECT_FALSE(persisted_flag(kCrossKey)) << "退出保存必须写下关闭态";
    EXPECT_FALSE(persisted_flag(kAccountKey)) << "退出保存必须写下关闭态";

    // 第二次启动（与用户跨进程重启同构）：持久化的关闭态整组隐藏
    {
        falcon::desktop::MainWindow window;
        settle(window);
        falcon::desktop::SideBar* sidebar = find_sidebar_child(&window);
        ASSERT_NE(sidebar, nullptr);
        EXPECT_EQ(visible_button_count(*sidebar, flagged), 0)
            << "重启后持久化的关闭态必须整组隐藏";
        EXPECT_NE(nav_button(*sidebar, QStringLiteral("偏好设置")), nullptr);
        MainWindowTestPeer::quit(window);
    }
}

// Control row: off flags persisted before launch must hide both groups, so the
// relaunch assertion above is not vacuous for a window that hides anything.
TEST(MainWindowFeatureFlags, PersistedFlagsOffHideGroups)
{
    QSettings().setValue(QString::fromLatin1(kCrossKey), false);
    QSettings().setValue(QString::fromLatin1(kAccountKey), false);
    falcon::desktop::MainWindow window;
    settle(window);
    falcon::desktop::SideBar* sidebar = find_sidebar_child(&window);
    ASSERT_NE(sidebar, nullptr);
    EXPECT_EQ(nav_button(*sidebar, QStringLiteral("跨设备")), nullptr);
    EXPECT_EQ(nav_button(*sidebar, QStringLiteral("我的账号")), nullptr);
    MainWindowTestPeer::quit(window);
}

TEST(NearbyTransfer, CandidateStaysUnpairedUntilExplicitPairing)
{
    falcon::desktop::proto::AirdropPage page;
    bool requested = false;
    QString endpoint;
    QObject::connect(&page, &falcon::desktop::proto::AirdropPage::pair_candidate_requested,
                     [&requested, &endpoint](const QString&, const QString& value) {
                         requested = true;
                         endpoint = value;
                     });
    page.set_nearby_candidates({falcon::desktop::NearbyDevice{
        QStringLiteral("desk-instance"), QStringLiteral("书房电脑"), QStringLiteral("windows"),
        {QStringLiteral("192.168.1.10:6800")}, true}});
    settle(page);
    QPushButton* pair = nullptr;
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("发起配对")) {
            pair = button;
            break;
        }
    }
    ASSERT_NE(pair, nullptr);
    pair->click();
    EXPECT_TRUE(requested);
    EXPECT_EQ(endpoint, QStringLiteral("192.168.1.10:6800"));
    const auto paired = falcon::desktop::LocalStore::instance().paired_devices();
    EXPECT_EQ(paired.size(), 0);
}

TEST(LocalSendTransfer, SupportsHttpAndHttpsAnnouncements) {
    falcon::desktop::NearbyDevice device;
    device.channel = QStringLiteral("LocalSend");
    device.compatible = true;
    device.addresses = {QStringLiteral("127.0.0.1:53317")};
    device.localsend_protocol = QStringLiteral("https");
    EXPECT_TRUE(falcon::desktop::LocalSendTransferService::supported(device));
    device.localsend_protocol = QStringLiteral("http");
    EXPECT_TRUE(falcon::desktop::LocalSendTransferService::supported(device));
}

TEST(LocalSendTransfer, HttpPrepareAndUploadFlow) {
    QTcpServer server;
    ASSERT_TRUE(server.listen(QHostAddress::LocalHost, 0));
    QStringList paths;
    QList<QByteArray> bodies;

    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket* socket = server.nextPendingConnection();
            auto* buffer = new QByteArray();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket, buffer] {
                *buffer += socket->readAll();
                const int header_end = buffer->indexOf("\r\n\r\n");
                if (header_end < 0) return;
                const QList<QByteArray> lines = buffer->left(header_end).split('\n');
                int content_length = 0;
                for (const QByteArray& line : lines) {
                    if (line.startsWith("Content-Length:")) {
                        content_length = line.mid(15).trimmed().toInt();
                    }
                }
                const int body_start = header_end + 4;
                if (buffer->size() < body_start + content_length) return;

                const QByteArray request_line = lines.value(0).trimmed();
                const QByteArray path = request_line.split(' ').value(1);
                const QByteArray body = buffer->mid(body_start, content_length);
                paths.append(QString::fromLatin1(path));
                bodies.append(body);

                QByteArray response;
                if (path.startsWith("/api/localsend/v2/prepare-upload")) {
                    const auto prepare = QJsonDocument::fromJson(body).object();
                    const auto files = prepare.value(QStringLiteral("files")).toObject();
                    if (files.isEmpty()) {
                        response = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    } else {
                        const QString file_id = files.keys().first();
                        const QJsonObject prepared{
                            {QStringLiteral("sessionId"), QStringLiteral("session-1")},
                            {QStringLiteral("files"), QJsonObject{{file_id, QStringLiteral("token-1")}}},
                        };
                        const auto payload = QJsonDocument(prepared).toJson(QJsonDocument::Compact);
                        response = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                                   + QByteArray::number(payload.size())
                                   + "\r\nConnection: close\r\n\r\n" + payload;
                    }
                } else {
                    response = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                }
                socket->write(response);
                socket->flush();
                socket->disconnectFromHost();
                QTimer::singleShot(0, socket, &QObject::deleteLater);
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, [socket, buffer] {
                delete buffer;
                socket->deleteLater();
            });
        }
    });

    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString file_path = dir.filePath(QStringLiteral("localsend.bin"));
    const QByteArray payload("falcon-localsend-payload");
    QFile file(file_path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(file.write(payload), payload.size());
    file.close();

    falcon::desktop::NearbyDevice device;
    device.channel = QStringLiteral("LocalSend");
    device.compatible = true;
    device.name = QStringLiteral("Phone");
    device.addresses = {QStringLiteral("127.0.0.1:%1").arg(server.serverPort())};
    device.localsend_protocol = QStringLiteral("http");

    falcon::desktop::LocalSendTransferService service;
    bool finished = false;
    falcon::desktop::LocalSendSendResult result;
    service.send_file(device, file_path,
                      [&](const falcon::desktop::LocalSendSendResult& value) {
                          result = value;
                          finished = true;
                      });

    QElapsedTimer timer;
    timer.start();
    while (!finished && timer.elapsed() < 5000) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    ASSERT_TRUE(finished);
    EXPECT_TRUE(result.ok) << result.error.toStdString();
    EXPECT_EQ(result.session_id, QStringLiteral("session-1"));
    ASSERT_EQ(paths.size(), 2);
    EXPECT_TRUE(paths.value(0).startsWith("/api/localsend/v2/prepare-upload"));
    EXPECT_TRUE(paths.value(1).startsWith("/api/localsend/v2/upload"));

    const QUrlQuery query(QUrl(paths.value(1)).query());
    EXPECT_EQ(query.queryItemValue(QStringLiteral("sessionId")), QStringLiteral("session-1"));
    EXPECT_EQ(query.queryItemValue(QStringLiteral("token")), QStringLiteral("token-1"));
    const auto prepare = QJsonDocument::fromJson(bodies.value(0)).object();
    const auto info = prepare.value(QStringLiteral("info")).toObject();
    EXPECT_EQ(info.value(QStringLiteral("version")).toString(), QStringLiteral("2.0"));
    EXPECT_EQ(info.value(QStringLiteral("protocol")).toString(), QStringLiteral("http"));
    EXPECT_EQ(bodies.value(1), payload);
}

TEST(MainWindowFeatureFlags, CloseEventRespectsCloseToTrayAndSavesOnRealClose)
{
    QSettings().setValue(QStringLiteral("general/close_to_tray"), true);
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    MainWindowTestPeer::set_tray_visible(window, true);
    if (MainWindowTestPeer::tray_is_visible(window)) {
        QCloseEvent to_tray;
        MainWindowTestPeer::dispatch_close_event(window, to_tray);
        EXPECT_FALSE(to_tray.isAccepted()) << "close_to_tray=true 且托盘可见时关闭事件须 ignore";
        EXPECT_FALSE(window.isVisible()) << "应隐藏到托盘而非退出";

        window.show();
        QCloseEvent real_close;
        QSettings().setValue(QStringLiteral("general/close_to_tray"), false);
        MainWindowTestPeer::dispatch_close_event(window, real_close);
        EXPECT_TRUE(real_close.isAccepted()) << "close_to_tray=false 时关闭事件须 accept";
    }
    QSettings().setValue(QStringLiteral("general/close_to_tray"), true);
    MainWindowTestPeer::quit(window);
}

TEST(MainWindowFeatureFlags, CompletionAndErrorNotificationsAreIndependentAndPersisted)
{
    QSettings().setValue(QStringLiteral("desktop/notifications_enabled"), true);
    QSettings().setValue(QStringLiteral("desktop/sound_notifications_enabled"), false);
    QSettings().setValue(QStringLiteral("desktop/notify_error_enabled"), true);
    QSettings().setValue(QStringLiteral("notify_foreground_inapp"), true);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        QSettings().setValue(QStringLiteral("notify_foreground_inapp"), true);
        for (auto* box : window.findChildren<QCheckBox*>()) {
            if (box->accessibleName() == QStringLiteral("前台时仅应用内提醒")) {
                box->setChecked(true);
            }
        }

        QCheckBox* complete_box = nullptr;
        QCheckBox* error_box = nullptr;
        QCheckBox* sound_box = nullptr;
        for (auto* box : window.findChildren<QCheckBox*>()) {
            const QString name = box->accessibleName();
            if (name == QStringLiteral("下载完成提醒")) complete_box = box;
            else if (name == QStringLiteral("错误提醒")) error_box = box;
            else if (name == QStringLiteral("提示音")) sound_box = box;
        }
        ASSERT_NE(complete_box, nullptr);
        ASSERT_NE(error_box, nullptr);
        ASSERT_NE(sound_box, nullptr);
        EXPECT_EQ(complete_box->text(), QString());

        // turning off Download complete reminder writes desktop/notifications_enabled, completion notifications not sent
        complete_box->setChecked(false);
        EXPECT_FALSE(QSettings().value(QStringLiteral("desktop/notifications_enabled")).toBool());
        MainWindowTestPeer::notify(window, QStringLiteral("完成不应出现"), QStringLiteral("m"), false);
        EXPECT_TRUE(MainWindowTestPeer::current_toast_title(window).isEmpty());

        // error notifications are unaffected by Download complete reminder being off and still fire
        MainWindowTestPeer::notify(window, QStringLiteral("错误仍提醒"), QStringLiteral("e"), true);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("错误仍提醒"));

        // turning off Error reminder also writes desktop/notify_error_enabled immediately and suppresses error notifications
        error_box->setChecked(false);
        EXPECT_FALSE(QSettings().value(QStringLiteral("desktop/notify_error_enabled")).toBool());
        MainWindowTestPeer::notify(window, QStringLiteral("错误被关"), QStringLiteral("e"), true);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("错误仍提醒"));

        // sound switch writes desktop/sound_notifications_enabled immediately
        sound_box->setChecked(true);
        EXPECT_TRUE(QSettings().value(QStringLiteral("desktop/sound_notifications_enabled")).toBool());

        error_box->setChecked(true);
        complete_box->setChecked(true);
        sound_box->setChecked(false);
        MainWindowTestPeer::quit(window);
    }
}

TEST(MainWindowFeatureFlags, NotificationSoundToggleAndKindGating)
{
    QSettings().setValue(QStringLiteral("desktop/notifications_enabled"), true);
    QSettings().setValue(QStringLiteral("desktop/sound_notifications_enabled"), false);
    QSettings().setValue(QStringLiteral("desktop/notify_error_enabled"), true);
    int beeps = 0;
    MainWindowTestPeer::set_sound_hook([&]() { ++beeps; });
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        QCheckBox* complete_box = nullptr;
        QCheckBox* error_box = nullptr;
        QCheckBox* sound_box = nullptr;
        for (auto* box : window.findChildren<QCheckBox*>()) {
            const QString name = box->accessibleName();
            if (name == QStringLiteral("下载完成提醒")) complete_box = box;
            else if (name == QStringLiteral("错误提醒")) error_box = box;
            else if (name == QStringLiteral("提示音")) sound_box = box;
        }
        ASSERT_NE(complete_box, nullptr);
        ASSERT_NE(error_box, nullptr);
        ASSERT_NE(sound_box, nullptr);

        // sound off: completion/error notifications that pass gates emit no sound
        sound_box->setChecked(false);
        complete_box->setChecked(true);
        error_box->setChecked(true);
        MainWindowTestPeer::notify(window, QStringLiteral("c"), QStringLiteral("m"), false);
        MainWindowTestPeer::notify(window, QStringLiteral("e"), QStringLiteral("m"), true);
        EXPECT_EQ(beeps, 0);

        // sound on: completion and error sound independently per their own switches
        sound_box->setChecked(true);
        MainWindowTestPeer::notify(window, QStringLiteral("c"), QStringLiteral("m"), false);
        EXPECT_EQ(beeps, 1);
        error_box->setChecked(false);
        MainWindowTestPeer::notify(window, QStringLiteral("e"), QStringLiteral("m"), true);
        EXPECT_EQ(beeps, 1) << "错误提醒关闭时不应发声";
        complete_box->setChecked(false);
        MainWindowTestPeer::notify(window, QStringLiteral("c"), QStringLiteral("m"), false);
        EXPECT_EQ(beeps, 1) << "完成提醒关闭时不应发声";
        error_box->setChecked(true);
        MainWindowTestPeer::notify(window, QStringLiteral("e"), QStringLiteral("m"), true);
        EXPECT_EQ(beeps, 2);

        complete_box->setChecked(true);
        sound_box->setChecked(false);
        MainWindowTestPeer::quit(window);
    }
    MainWindowTestPeer::set_sound_hook(nullptr);
}

TEST(MainWindowFeatureFlags, CompletionActionLivesInNotificationAndNotifiesByDefault)
{
    {
        falcon::desktop::SettingsPage page;
        auto* combo = page.findChild<QComboBox*>(QStringLiteral("actionWhenCompletedCombo"));
        ASSERT_NE(combo, nullptr);
        QWidget* w = combo;
        QGroupBox* group = nullptr;
        while (w && !(group = qobject_cast<QGroupBox*>(w))) w = w->parentWidget();
        ASSERT_NE(group, nullptr);
        EXPECT_EQ(group->title(), QStringLiteral("通知")) << "完成后动作行须移入「通知」组";

        EXPECT_EQ(combo->itemText(0), QStringLiteral("仅显示通知"));
        EXPECT_EQ(combo->itemData(0).toInt(), 3);
        EXPECT_EQ(combo->itemText(combo->count() - 1), QStringLiteral("无操作"));
        EXPECT_EQ(combo->itemData(combo->count() - 1).toInt(), 0);
        EXPECT_NE(combo->findText(QStringLiteral("打开所在文件夹")), -1);
        EXPECT_EQ(page.get_action_when_completed(), 3) << "默认应为仅显示通知(3)";

        for (int code : {0, 1, 2, 3}) {
            page.set_action_when_completed(code);
            EXPECT_EQ(page.get_action_when_completed(), code);
        }
        // invalid value falls back to default 3
        page.set_action_when_completed(99);
        EXPECT_EQ(page.get_action_when_completed(), 3);
    }

    QSettings().setValue(QStringLiteral("desktop/notifications_enabled"), true);
    QSettings().setValue(QStringLiteral("notify_foreground_inapp"), true);
    QSettings().setValue(QStringLiteral("desktop/action_when_completed"), 3);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        for (auto* box : window.findChildren<QCheckBox*>()) {
            if (box->accessibleName() == QStringLiteral("前台时仅应用内提醒")) box->setChecked(true);
            if (box->accessibleName() == QStringLiteral("下载完成提醒")) box->setChecked(true);
        }
        // data=3 (new default) and legacy data=0 both emit completion notification after batch flush
        MainWindowTestPeer::complete_task(window, 777001, QStringLiteral("/tmp/a.bin"), 3);
        MainWindowTestPeer::flush_completions(window);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("下载完成"));
        MainWindowTestPeer::notify(window, QStringLiteral("其他标题"), QStringLiteral("x"), true);
        MainWindowTestPeer::complete_task(window, 777002, QStringLiteral("/tmp/b.bin"), 0);
        MainWindowTestPeer::flush_completions(window);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("下载完成"));

        // turning off Download complete reminder suppresses completion notifications
        MainWindowTestPeer::notify(window, QStringLiteral("哨兵"), QStringLiteral("x"), true);
        for (auto* box : window.findChildren<QCheckBox*>()) {
            if (box->accessibleName() == QStringLiteral("下载完成提醒")) box->setChecked(false);
        }
        MainWindowTestPeer::complete_task(window, 777003, QStringLiteral("/tmp/c.bin"), 3);
        MainWindowTestPeer::flush_completions(window);
        EXPECT_EQ(MainWindowTestPeer::current_toast_title(window), QStringLiteral("哨兵"));

        MainWindowTestPeer::quit(window);
    }
}

// UIP-077：磁力来源文案、单卡行与星标收藏态切换
TEST(MyLibraryPageHeader, MagnetSourceSharedCardAndStarToggle)
{
    QSettings().remove(QStringLiteral("favorites/paths"));
    falcon::desktop::proto::MyLibraryPage page;
    page.resize(960, 640);
    falcon::daemon::rpc::TaskSnapshot magnet;
    magnet.id = 3001;
    magnet.url = "magnet:?xt=urn:btih:abc";
    magnet.output_path = "/downloads/movie.mp4";
    magnet.status = falcon::TaskStatus::Completed;
    magnet.total_bytes = 4096;
    falcon::daemon::rpc::TaskSnapshot exe = magnet;
    exe.id = 3002;
    exe.url = "https://example.com/setup.exe";
    exe.output_path = "/downloads/setup.exe";
    page.update_tasks({magnet, exe});
    settle(page);

    bool saw_magnet = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("磁力链接"))) saw_magnet = true;
    }
    EXPECT_TRUE(saw_magnet) << "磁力来源应显示「磁力链接」";
    EXPECT_EQ(page.findChildren<QFrame*>(QStringLiteral("searchFilterCard")).size(), 1)
        << "所有行应同包一张卡";
    EXPECT_EQ(page.findChildren<QFrame*>(QStringLiteral("settingsRowSeparator")).size(), 1)
        << "两行之间一条分隔线，末行不加";

    auto* star = page.findChild<QPushButton*>(QStringLiteral("libraryStarButton"));
    ASSERT_NE(star, nullptr);
    EXPECT_FALSE(star->property("favorited").toBool());
    EXPECT_EQ(star->toolTip(), QStringLiteral("收藏"));
    star->click();
    QApplication::processEvents();
    EXPECT_TRUE(star->property("favorited").toBool());
    EXPECT_EQ(star->toolTip(), QStringLiteral("取消收藏"));
    QSettings().remove(QStringLiteral("favorites/paths"));
}

// UIP-076：我的资源页头搜索 + 无刷新钮 + 带计数分类药丸
TEST(MyLibraryPageHeader, HeaderSearchAndCountedCategoryPills)
{
    falcon::desktop::proto::MyLibraryPage page;
    page.resize(960, 640);
    falcon::daemon::rpc::TaskSnapshot video;
    video.id = 2001;
    video.url = "https://example.com/movie.mp4";
    video.output_path = "/downloads/movie.mp4";
    video.status = falcon::TaskStatus::Completed;
    video.total_bytes = 4096;
    falcon::daemon::rpc::TaskSnapshot exe = video;
    exe.id = 2002;
    exe.url = "https://example.com/setup.exe";
    exe.output_path = "/downloads/setup.exe";
    page.update_tasks({video, exe});
    settle(page);

    auto* search = page.findChild<QLineEdit*>();
    ASSERT_NE(search, nullptr);
    EXPECT_EQ(search->placeholderText(), QStringLiteral("搜索资源"));
    EXPECT_EQ(search->width(), 240) << "搜索框宽约 240";
    EXPECT_EQ(page.findChildren<QPushButton*>().isEmpty(), false);
    for (auto* button : page.findChildren<QPushButton*>()) {
        EXPECT_NE(button->text(), QStringLiteral("刷新")) << "页头不再有刷新钮";
    }
    const auto pills =
        page.findChildren<QPushButton*>(QStringLiteral("libraryCategoryButton"));
    ASSERT_GE(pills.size(), 6);
    QStringList texts;
    for (auto* pill : pills) texts << pill->text();
    EXPECT_TRUE(texts.contains(QStringLiteral("全部 2"))) << texts.join(",").toStdString();
    EXPECT_TRUE(texts.contains(QStringLiteral("片库 1"))) << texts.join(",").toStdString();
    EXPECT_TRUE(texts.contains(QStringLiteral("软件库 1"))) << texts.join(",").toStdString();

    // Counts follow the unfiltered set: searching keeps 全部 2.
    search->setText(QStringLiteral("movie"));
    QApplication::processEvents();
    texts.clear();
    for (auto* pill : page.findChildren<QPushButton*>(QStringLiteral("libraryCategoryButton")))
        texts << pill->text();
    EXPECT_TRUE(texts.contains(QStringLiteral("全部 2"))) << texts.join(",").toStdString();
}

TEST(MyLibraryPageFingerprint, IdenticalSnapshotsDoNotRebuildRowWidgets)
{
    QSettings().remove(QStringLiteral("favorites/paths"));
    falcon::desktop::proto::MyLibraryPage page;
    page.resize(960, 640);

    falcon::daemon::rpc::TaskSnapshot t1;
    t1.id = 1001;
    t1.url = "https://example.com/movie.mp4";
    t1.output_path = "/downloads/movie.mp4";
    t1.status = falcon::TaskStatus::Completed;
    t1.total_bytes = 4096;
    t1.completed_at = 1766600000;

    auto t2 = t1;
    t2.id = 1002;
    t2.output_path = "/downloads/setup.exe";

    page.update_tasks({t1, t2});
    const auto rows_of = [&]() {
        QList<QWidget*> out;
        for (auto* row : page.findChildren<QWidget*>(QStringLiteral("libraryRow"))) {
            out.append(row);
        }
        return out;
    };
    const QList<QWidget*> before = rows_of();
    ASSERT_EQ(before.size(), 2);

    int destroyed_count = 0;
    for (auto* row : before) {
        QObject::connect(row, &QObject::destroyed, &page, [&destroyed_count]() { ++destroyed_count; });
    }

    // second snapshot only changes speed/downloaded progress (non-fingerprint fields) -> row widget pointers unchanged and not destroyed
    auto t1_poll = t1;
    t1_poll.speed = 999999;
    t1_poll.downloaded_bytes = 1024;
    t1_poll.progress = 0.25;
    page.update_tasks({t1_poll, t2});
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_EQ(destroyed_count, 0);
    EXPECT_EQ(rows_of(), before);

    // third snapshot changes visible item size -> triggers one rebuild
    auto t1_resized = t1;
    t1_resized.total_bytes = 8192;
    page.update_tasks({t1_resized, t2});
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    EXPECT_GT(destroyed_count, 0);
    EXPECT_NE(rows_of(), before);

    // clear rows and flush DeferredDelete so stack-ref lambda above is disconnected before stack var is destroyed
    page.update_tasks({});
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

TEST(MainWindowFeatureFlags, TopBarMessagesVisibilityAndGuardFollowSignIn)
{
    QSettings().setValue(QStringLiteral("desktop/account_feature_enabled"), true);
    QTemporaryDir store_dir;
    ASSERT_TRUE(store_dir.isValid());
    const QString store_path = store_dir.filePath(QStringLiteral("account.json"));

    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    MainWindowTestPeer::set_account_feature(window, true);
    MainWindowTestPeer::sign_out_account(window);

    auto* msg_btn = MainWindowTestPeer::topbar_messages(window);
    ASSERT_NE(msg_btn, nullptr);
    EXPECT_TRUE(msg_btn->isHidden()) << "未登录时顶栏消息钮须隐藏";
    EXPECT_NE(MainWindowTestPeer::current_stack_widget(window),
              MainWindowTestPeer::messages_page(window));

    // force button click when signed out (e.g. shortcut/programmatic): opens login dialog without entering messages page or fake login
    bool login_dialog_shown = false;
    QTimer closer;
    closer.setInterval(20);
    QObject::connect(&closer, &QTimer::timeout, &window, [&]() {
        if (auto* modal = QApplication::activeModalWidget()) {
            login_dialog_shown = true;
            if (auto* dlg = qobject_cast<QDialog*>(modal)) dlg->reject();
            else modal->close();
        }
    });
    closer.start();
    msg_btn->click();
    closer.stop();
    EXPECT_TRUE(login_dialog_shown) << "未登录触发消息入口须弹登录框";
    EXPECT_NE(MainWindowTestPeer::current_stack_widget(window),
              MainWindowTestPeer::messages_page(window));

    // write test login store and restore session: messages button visible when signed in
    QJsonObject obj;
    obj.insert(QStringLiteral("falcon_id"), QStringLiteral("fid-uip046"));
    obj.insert(QStringLiteral("refresh_token"), QStringLiteral("rt-uip046"));
    obj.insert(QStringLiteral("access_token"), QStringLiteral("at-uip046"));
    {
        QFile f(store_path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(obj).toJson());
    }
    MainWindowTestPeer::inject_account_store(window, store_path);
    ASSERT_TRUE(MainWindowTestPeer::account_signed_in(window));
    EXPECT_FALSE(msg_btn->isHidden()) << "已登录且账号开关开启时消息钮须可见";

    // even when signed in, account feature off hides button and click guard shows login dialog
    MainWindowTestPeer::set_account_feature(window, false);
    EXPECT_TRUE(msg_btn->isHidden());

    // re-enable account feature (signed in): clicking messages button goes straight to messages page without login dialog
    MainWindowTestPeer::set_account_feature(window, true);
    EXPECT_FALSE(msg_btn->isHidden());
    login_dialog_shown = false;
    closer.start();
    msg_btn->click();
    closer.stop();
    EXPECT_FALSE(login_dialog_shown);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window),
              MainWindowTestPeer::messages_page(window));

    MainWindowTestPeer::sign_out_account(window);
    EXPECT_TRUE(msg_btn->isHidden());
    MainWindowTestPeer::quit(window);
}

TEST(MainWindowFeatureFlags, PrivateLibraryRoutesGuardedAndLogoutReturnsToDownload)
{
    // standalone LibraryPage: header cross-route buttons emit navigate_requested instead of local page switch
    {
        falcon::desktop::LibraryPage lp;
        QString sig_route, sig_author;
        int sig_section = -1;
        QObject::connect(&lp, &falcon::desktop::LibraryPage::navigate_requested,
                         [&sig_route, &sig_author, &sig_section](const QString& r, const QString& a, int s) {
                             sig_route = r; sig_author = a; sig_section = s;
                         });
        lp.open(QStringLiteral("catalog"));
        settle(lp);
        auto* fav = nav_button(lp, QStringLiteral("我的收藏"));
        ASSERT_NE(fav, nullptr);
        fav->click();
        EXPECT_EQ(sig_route, QStringLiteral("favorites"));
        EXPECT_EQ(sig_section, 0);
        EXPECT_EQ(lp.property("route").toString(), QStringLiteral("catalog")) << "页头按钮不再本地绕守卫切页";
    }

    QSettings().setValue(QStringLiteral("desktop/account_feature_enabled"), true);
    QTemporaryDir store_dir;
    ASSERT_TRUE(store_dir.isValid());
    const QString store_path = store_dir.filePath(QStringLiteral("account.json"));
    {
        QJsonObject obj;
        obj.insert(QStringLiteral("falcon_id"), QStringLiteral("fid-uip047"));
        obj.insert(QStringLiteral("refresh_token"), QStringLiteral("rt-uip047"));
        QJsonObject pub = obj;
        QFile f(store_path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(pub).toJson());
    }

    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    MainWindowTestPeer::set_account_feature(window, true);
    MainWindowTestPeer::sign_out_account(window);

    auto run_with_login_watch = [&window](const std::function<void()>& fn, bool* login_shown) {
        *login_shown = false;
        QTimer timer;
        timer.setInterval(15);
        QObject::connect(&timer, &QTimer::timeout, &window, [&, login_shown]() {
            if (auto* modal = QApplication::activeModalWidget()) {
                *login_shown = true;
                if (auto* dlg = qobject_cast<QDialog*>(modal)) dlg->reject();
                else modal->close();
            }
        });
        timer.start();
        fn();
        timer.stop();
    };

    // signed out: all own private routes rejected with login dialog and stack page unchanged
    for (const auto& route : {QStringLiteral("favorites"), QStringLiteral("following"), QStringLiteral("profile")}) {
        QWidget* before = MainWindowTestPeer::current_stack_widget(window);
        bool login_shown = false;
        run_with_login_watch([&]() { MainWindowTestPeer::open_ws(window, route, QString(), 0); }, &login_shown);
        EXPECT_TRUE(login_shown) << route.toStdString() << " 未登录须弹登录框";
        EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), before);
    }

    // signed out: other-author public profile allowed
    bool login_shown = false;
    run_with_login_watch([&]() {
        MainWindowTestPeer::open_ws(window, QStringLiteral("profile"), QStringLiteral("other-id"), 0);
    }, &login_shown);
    EXPECT_FALSE(login_shown) << "他人公开主页不弹登录框";
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::library_page(window));

    // after login open private favorites page, then sign out -> automatically return to download page
    MainWindowTestPeer::inject_account_store(window, store_path);
    ASSERT_TRUE(MainWindowTestPeer::account_signed_in(window));
    run_with_login_watch([&]() {
        MainWindowTestPeer::open_ws(window, QStringLiteral("favorites"), QString(), 0);
    }, &login_shown);
    EXPECT_FALSE(login_shown);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::library_page(window));

    MainWindowTestPeer::sign_out_account(window);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::download_page(window));

    // after login enter messages page, turn off account feature -> return to download page
    MainWindowTestPeer::inject_account_store(window, store_path);
    MainWindowTestPeer::switch_stack_to(window, MainWindowTestPeer::messages_page(window));
    MainWindowTestPeer::set_account_feature(window, false);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::download_page(window));

    // public other-author profile not kicked back on sign-out
    MainWindowTestPeer::set_account_feature(window, true);
    MainWindowTestPeer::open_ws(window, QStringLiteral("profile"), QStringLiteral("other-id"), 0);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::library_page(window));
    MainWindowTestPeer::sign_out_account(window);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::library_page(window))
        << "他人公开主页在登出后保留";

    MainWindowTestPeer::quit(window);
}

// UIP-067：上传历史结束时间跨实例/重启保留
TEST(UploadHistoryStopTime, PersistsAcrossPageInstances)
{
    QSettings().remove(QStringLiteral("desktop/uploadStopTimes"));
    falcon::desktop::UploadPage::Snapshot active;
    active.id = 909077;
    active.url = "magnet:?xt=urn:btih:uip067";
    active.status = falcon::TaskStatus::Completed;
    active.seeding_active = true;
    active.upload_active = true;
    active.seed_uploaded_bytes = 500;
    active.seeded_seconds = 30.0;
    falcon::desktop::UploadPage::Snapshot stopped = active;
    stopped.seeding_active = false;
    stopped.upload_active = false;
    stopped.seed_stop_reason = "seed_done";

    {
        falcon::desktop::UploadPage page(true);
        page.resize(1000, 600);
        page.set_tasks({active});
        page.set_tasks({stopped});
        EXPECT_TRUE(QSettings().contains(QStringLiteral("desktop/uploadStopTimes")))
            << "停止时间应落盘";
    }
    // A fresh instance (simulating restart) shows the persisted end time.
    falcon::desktop::UploadPage page(true);
    page.resize(1000, 600);
    page.set_tasks({stopped});
    settle(page);
    auto* table = page.findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    int end_column = -1;
    for (int column = 0; column < table->columnCount(); ++column) {
        const auto* header = table->horizontalHeaderItem(column);
        if (header && header->text() == QStringLiteral("结束时间")) end_column = column;
    }
    ASSERT_GE(end_column, 0);
    ASSERT_GE(table->rowCount(), 1);
    const auto* cell = table->item(0, end_column);
    ASSERT_NE(cell, nullptr);
    EXPECT_TRUE(QRegularExpression(QStringLiteral("^\\d{2}-\\d{2} \\d{2}:\\d{2}$"))
                    .match(cell->text()).hasMatch())
        << cell->text().toStdString();
    QSettings().remove(QStringLiteral("desktop/uploadStopTimes"));
}

TEST(UploadPageSeedColumns, KindSwitchChangesHeadersVisibilityAndRatioProgress)
{
    falcon::desktop::UploadPage page(false);
    page.resize(1000, 600);

    falcon::desktop::UploadPage::Snapshot snap;
    snap.id = 909001;
    snap.url = "magnet:?xt=urn:btih:uip066";
    snap.output_path = "/downloads/seeding.iso";
    snap.status = falcon::TaskStatus::Completed;
    snap.seeding_active = true;
    snap.upload_active = true;
    snap.upload_speed = 4096;
    snap.seed_uploaded_bytes = 500;
    snap.seed_downloaded_bytes = 1000;
    snap.seeded_seconds = 125.0;

    page.set_tasks({snap});
    settle(page);

    auto* table = page.findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->columnCount(), 8);

    const auto visible_headers = [&]() {
        QList<QPair<int, QString>> entries;
        auto* header = table->horizontalHeader();
        for (int col = 0; col < table->columnCount(); ++col) {
            if (!table->isColumnHidden(col)) {
                entries.append(QPair<int, QString>(header->visualIndex(col), table->horizontalHeaderItem(col)->text()));
            }
        }
        std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        QStringList out;
        for (const auto& e : entries) out << e.second;
        return out;
    };

    const QStringList normal_headers{
        QStringLiteral("资源名称"), QStringLiteral("上传速度"), QStringLiteral("已上传"),
        QStringLiteral("连接数"), QStringLiteral("状态"), QStringLiteral("操作")};
    const QStringList seed_headers{
        QStringLiteral("资源名称"), QStringLiteral("分享率·目标"), QStringLiteral("做种时长"),
        QStringLiteral("上传速度"), QStringLiteral("连接数"), QStringLiteral("操作")};
    EXPECT_EQ(visible_headers(), normal_headers);

    QComboBox* kind = nullptr;
    for (auto* c : page.findChildren<QComboBox*>()) {
        if (c->count() == 3 && c->itemText(2) == QStringLiteral("完成后做种")) kind = c;
    }
    ASSERT_NE(kind, nullptr);
    kind->setCurrentIndex(2);  // switch to seed after completion

    EXPECT_EQ(visible_headers(), seed_headers);
    ASSERT_GE(table->rowCount(), 1);
    auto* ratio_host = table->cellWidget(0, 6);
    ASSERT_NE(ratio_host, nullptr);
    auto* bar = ratio_host->findChild<QProgressBar*>(QStringLiteral("seedRatioBar"));
    ASSERT_NE(bar, nullptr);
    EXPECT_EQ(bar->value(), 50);  // ratio 0.5 / target 1.0 = 50%
    auto* rl = ratio_host->findChild<QLabel*>(QStringLiteral("seedRatioLabel"));
    ASSERT_NE(rl, nullptr);
    EXPECT_EQ(rl->text(), QStringLiteral("0.50"));
    EXPECT_TRUE(ratio_host->findChild<QLabel*>(QStringLiteral("seedUploadedMeta"))->text()
                    .contains(falcon::desktop::fmt::bytes(500)));
    ASSERT_NE(table->item(0, 7), nullptr);
    EXPECT_EQ(table->item(0, 7)->text(), falcon::desktop::fmt::duration(125));

    // lower target to 0.25 -> ratio/target = 2.0 -> progress bar clamped to 100%
    page.set_seed_ratio_target(0.25);
    EXPECT_EQ(bar->value(), 100);
    EXPECT_NEAR(bar->property("ratio").toDouble(), 0.5, 1e-6);

    kind->setCurrentIndex(0);
    EXPECT_EQ(visible_headers(), normal_headers);
    EXPECT_TRUE(table->isColumnHidden(6));
    EXPECT_TRUE(table->isColumnHidden(7));
}

TEST(MessagesThreadHeader, ContactSelectedBeforeCloudFriendsHaveHeaderFallback)
{
    // unit level: empty users_ still renders current_ nickname fallback on direct select_contact
    {
        falcon::desktop::MessagesPage page;
        page.resize(960, 640);
        page.set_account_state(true, true);
        settle(page);
        page.select_contact(QStringLiteral("pending-fid-9"));
        bool fallback_found = false;
        for (const auto* w : page.findChildren<QWidget*>()) {
            if (w->objectName() == QStringLiteral("workspaceStrong")
                && (w->accessibleName() == QStringLiteral("pending-fid-9")
                    || w->property("text").toString() == QStringLiteral("pending-fid-9"))) {
                fallback_found = true;
            }
        }
        EXPECT_TRUE(fallback_found) << "users_ 未命中时应以 current_ 渲染昵称标签";
    }

    // page integration: local friend in LocalStore, cloud friends_loaded not yet returned -> clicking Message shows nickname immediately
    const QString fid = QStringLiteral("local-friend-uip050");
    falcon::desktop::LocalStore::instance().remove_friend(fid);
    falcon::desktop::Friend item;
    item.id = fid;
    item.name = QStringLiteral("本地好友小周");
    item.device_count = 1;
    ASSERT_TRUE(falcon::desktop::LocalStore::instance().add_friend(item));

    QTemporaryDir store_dir;
    const QString store_path = store_dir.filePath(QStringLiteral("account.json"));
    {
        QJsonObject obj;
        obj.insert(QStringLiteral("falcon_id"), QStringLiteral("self-fid"));
        obj.insert(QStringLiteral("refresh_token"), QStringLiteral("rt-self"));
        QFile f(store_path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(obj).toJson());
    }
    QSettings().setValue(QStringLiteral("desktop/account_feature_enabled"), true);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        MainWindowTestPeer::set_account_feature(window, true);
        MainWindowTestPeer::inject_account_store(window, store_path);
        ASSERT_TRUE(MainWindowTestPeer::account_signed_in(window));

        auto* friends_page = window.findChild<falcon::desktop::proto::FriendsPage*>();
        ASSERT_NE(friends_page, nullptr);
        bool ok = QMetaObject::invokeMethod(friends_page, "chat_requested",
                                            Qt::DirectConnection, Q_ARG(QString, fid));
        ASSERT_TRUE(ok);
        QApplication::processEvents();

        bool nick_found = false;
        for (const auto* w : window.findChildren<QWidget*>()) {
            if (!w->isVisibleTo(&window)) continue;
            if (w->objectName() == QStringLiteral("workspaceStrong")
                && w->accessibleName() == QStringLiteral("本地好友小周")) {
                nick_found = true;
            }
        }
        EXPECT_TRUE(nick_found) << "云端好友未返回前会话头必须已显示本地好友昵称";
        MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_friend(fid);
}

TEST(MessagesThreadHeader, OfflineKnownContactsLockComposerButLocalUnknownPresenceStaysEditable)
{
    falcon::desktop::MessagesPage page;
    page.resize(960, 640);
    page.set_account_state(true, true);
    page.show_friends();
    page.set_offline_known_ids({QStringLiteral("off-1")});
    page.set_contacts({{"on-1", "在线好友", true},
                       {"off-1", "离线好友", false},
                       {"local-1", "本地好友", false}});
    settle(page);

    auto* editor = page.findChild<QPlainTextEdit*>();
    auto* send = page.findChild<QPushButton*>(QStringLiteral("messageSendButton"));
    ASSERT_NE(editor, nullptr);
    ASSERT_NE(send, nullptr);
    const auto transfer_btn = [&]() -> QPushButton* {
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        for (auto* b : page.findChildren<QPushButton*>()) {
            if (b->text() == QStringLiteral("发送文件")) return b;
        }
        return nullptr;
    };
    const auto outgoing_bubbles = [&]() {
        int count = 0;
        for (const auto* l : page.findChildren<QLabel*>()) {
            if (l->objectName() == QStringLiteral("bubbleOutgoing")) ++count;
        }
        return count;
    };

    // online contact: input, send and send-file all enabled
    page.select_contact(QStringLiteral("on-1"));
    QApplication::processEvents();
    EXPECT_TRUE(editor->isEnabled());
    editor->setPlainText(QStringLiteral("hi online"));
    EXPECT_TRUE(send->isEnabled());
    ASSERT_NE(transfer_btn(), nullptr);
    EXPECT_TRUE(transfer_btn()->isEnabled());

    // known offline: input, send and send-file disabled, placeholder and subtitle hints, forced click emits no message
    page.select_contact(QStringLiteral("off-1"));
    QApplication::processEvents();
    EXPECT_FALSE(editor->isEnabled());
    EXPECT_EQ(editor->placeholderText(), QStringLiteral("好友离线，可查看历史消息"));
    EXPECT_FALSE(send->isEnabled());
    ASSERT_NE(transfer_btn(), nullptr);
    EXPECT_FALSE(transfer_btn()->isEnabled());
    bool offline_sub_visible = false;
    for (const auto* l : page.findChildren<QLabel*>()) {
        if (l->text() == QStringLiteral("好友离线，可查看历史消息") && l->isVisibleTo(&page)) {
            offline_sub_visible = true;
        }
    }
    EXPECT_TRUE(offline_sub_visible);

    const int before = outgoing_bubbles();
    editor->setPlainText(QStringLiteral("fake send attempt"));
    EXPECT_FALSE(send->isEnabled());
    send->click();
    EXPECT_EQ(outgoing_bubbles(), before) << "离线会话不得向 history 追加假已发消息";

    // local friend online=false is unknown presence: must not lock composer
    page.select_contact(QStringLiteral("local-1"));
    QApplication::processEvents();
    EXPECT_TRUE(editor->isEnabled());
    editor->setPlainText(QStringLiteral("hi local"));
    EXPECT_TRUE(send->isEnabled());
    ASSERT_NE(transfer_btn(), nullptr);
    EXPECT_TRUE(transfer_btn()->isEnabled());
}

TEST(MainWindowFeatureFlags, PairDialogKeepsOpenOnDaemonOffErrorUntilCancel)
{
    QSettings().setValue(QStringLiteral("desktop/account_feature_enabled"), true);
    QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);

        int stage = 0;
        bool still_open_after_error = false;
        QString error_text;
        QTimer timer;
        timer.setInterval(20);
        QObject::connect(&timer, &QTimer::timeout, &window, [&]() {
            auto* dlg = qobject_cast<falcon::desktop::proto::PairCodeDialog*>(
                QApplication::activeModalWidget());
            if (!dlg) return;
            if (stage == 0) {
                stage = 1;
                dlg->apply_scanned_code(QStringLiteral("135790"));
                for (auto* b : dlg->findChildren<QPushButton*>()) {
                    if (b->text() == QStringLiteral("连接")) { b->click(); break; }
                }
            } else if (stage == 1) {
                // if MainWindow error still used a separate QMessageBox or closed early, we would not get original PairCodeDialog here
                stage = 2;
                auto* status = dlg->findChild<QLabel*>(QStringLiteral("pairStatusLabel"));
                error_text = status ? status->text() : QString();
                still_open_after_error = dlg->isVisible() && dlg->result() != QDialog::Accepted;
                for (auto* b : dlg->findChildren<QPushButton*>()) {
                    if (b->text() == QStringLiteral("取消")) { b->click(); break; }
                }
            }
        });
        timer.start();
        MainWindowTestPeer::open_pair_dialog(window, QStringLiteral("127.0.0.1:6800"));
        timer.stop();

        EXPECT_EQ(stage, 2);
        EXPECT_TRUE(still_open_after_error) << "未开 daemon 失败原因应留在原弹窗内，弹窗不自动关";
        EXPECT_TRUE(error_text.contains(QStringLiteral("daemon 模式"))) << error_text.toStdString();
        MainWindowTestPeer::quit(window);
    }
}

TEST(NearbyRowActions, PairAndTransferSignalsCarryEndpointAndDeviceIdAndWireToMainWindow)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-near-p1"));
    falcon::desktop::PairedDevice pd;
    pd.id = QStringLiteral("dev-near-p1");
    pd.name = QStringLiteral("已配对主机");
    pd.platform = QStringLiteral("windows");
    falcon::desktop::LocalStore::instance().add_paired_device(pd);

    falcon::desktop::NearbyDevice discovered;
    discovered.instance = QStringLiteral("inst-near-1");
    discovered.name = QStringLiteral("书房新电脑");
    discovered.platform = QStringLiteral("windows");
    discovered.addresses = {QStringLiteral("192.168.50.20:6800")};
    discovered.compatible = true;
    discovered.channel = QStringLiteral("Falcon");

    // unit: button payload signals of NearbyPage
    {
        falcon::desktop::NearbyPage page;
        page.findChild<falcon::desktop::NearbyBrowser*>()->set_devices_for_test({discovered});
        settle(page);
        QString got_endpoint, got_dev_id;
        QObject::connect(&page, &falcon::desktop::NearbyPage::pair_endpoint_requested,
                         [&got_endpoint](const QString& a) { got_endpoint = a; });
        QObject::connect(&page, &falcon::desktop::NearbyPage::transfer_to_requested,
                         [&got_dev_id](const QString& id) { got_dev_id = id; });
        QPushButton* pair_btn = nullptr;
        QPushButton* send_btn = nullptr;
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        for (auto* b : page.findChildren<QPushButton*>()) {
            if (b->property("pairEndpoint").isValid()) pair_btn = b;
            if (b->property("peerDeviceId").isValid()) send_btn = b;
        }
        ASSERT_NE(pair_btn, nullptr) << "未配对 compatible 行须出「配对」按钮";
        ASSERT_NE(send_btn, nullptr) << "已配对行须出携带 device_id 的发送按钮";
        pair_btn->click();
        send_btn->click();
        EXPECT_EQ(got_endpoint, QStringLiteral("192.168.50.20:6800"));
        EXPECT_EQ(got_dev_id, QStringLiteral("dev-near-p1"));
    }

    // integration: MainWindow handles transfer_to_requested by switching to Airdrop and select_device; pair_endpoint opens dialog with endpoint
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* nearby = window.findChild<falcon::desktop::NearbyPage*>();
        ASSERT_NE(nearby, nullptr);
        ASSERT_TRUE(QMetaObject::invokeMethod(nearby, "transfer_to_requested",
                                              Qt::DirectConnection, Q_ARG(QString, QStringLiteral("dev-near-p1"))));
        QApplication::processEvents();
        auto* airdrop = window.findChild<falcon::desktop::proto::AirdropPage*>();
        ASSERT_NE(airdrop, nullptr);
        EXPECT_EQ(airdrop->selected_device_id(), QStringLiteral("dev-near-p1"));
        EXPECT_EQ(airdrop, MainWindowTestPeer::current_stack_widget(window));

        // pair_endpoint_requested -> open_pair_code_dialog(address) (dialog endpoint prefilled and auto-cancelled)
        bool endpoint_filled = false;
        QTimer timer;
        timer.setInterval(20);
        QObject::connect(&timer, &QTimer::timeout, &window, [&]() {
            auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dlg) return;
            for (auto* edit : dlg->findChildren<QLineEdit*>()) {
                if (edit->objectName() == QStringLiteral("peerEndpointEdit")
                    && edit->text() == QStringLiteral("192.168.50.20:6800")) {
                    endpoint_filled = true;
                }
            }
            dlg->reject();
        });
        timer.start();
        ASSERT_TRUE(QMetaObject::invokeMethod(nearby, "pair_endpoint_requested",
                                              Qt::DirectConnection,
                                              Q_ARG(QString, QStringLiteral("192.168.50.20:6800"))));
        timer.stop();
        EXPECT_TRUE(endpoint_filled);
        MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-near-p1"));
}

TEST(DeviceTransferPreferredTarget, OnlineMatchSkipsPickerOfflineOrMissingFallsBack)
{
    const QVector<falcon::desktop::DevicePickRow> rows = {
        {QStringLiteral("dev-online"), QStringLiteral("在线电脑"), true, {}},
        {QStringLiteral("dev-offline"), QStringLiteral("离线电脑"), false, QStringLiteral("timeout")},
    };
    EXPECT_EQ(MainWindowTestPeer::resolve_target(
                  rows, QStringLiteral("dev-online")), QStringLiteral("dev-online"));
    EXPECT_TRUE(MainWindowTestPeer::resolve_target(
                    rows, QStringLiteral("dev-offline")).isEmpty()) << "离线设备必须回落 picker";
    EXPECT_TRUE(MainWindowTestPeer::resolve_target(
                    rows, QStringLiteral("dev-missing")).isEmpty());
    EXPECT_TRUE(MainWindowTestPeer::resolve_target(
                    rows, QString()).isEmpty());
}

TEST(MainWindowFeatureFlags, FriendTransferSignalSelectsPairedReceiverByIdOrName)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-friend-mw-1"));
    falcon::desktop::PairedDevice d;
    d.id = QStringLiteral("dev-friend-mw-1");
    d.name = QStringLiteral("好友桌面机");
    d.platform = QStringLiteral("windows");
    falcon::desktop::LocalStore::instance().add_paired_device(d);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* friends_page = window.findChild<falcon::desktop::proto::FriendsPage*>();
        ASSERT_NE(friends_page, nullptr);

        // cloud friend id differs from local ledger id, but nickname matches ledger name -> match by name and preselect
        ASSERT_TRUE(QMetaObject::invokeMethod(
            friends_page, "transfer_to_friend_requested", Qt::DirectConnection,
            Q_ARG(QString, QStringLiteral("cloud-fid-xyz")),
            Q_ARG(QString, QStringLiteral("好友桌面机"))));
        QApplication::processEvents();
        auto* airdrop = window.findChild<falcon::desktop::proto::AirdropPage*>();
        ASSERT_NE(airdrop, nullptr);
        EXPECT_EQ(airdrop->selected_device_id(), QStringLiteral("dev-friend-mw-1"));
        EXPECT_EQ(airdrop, MainWindowTestPeer::current_stack_widget(window));

        // completely unmatched: keep unselected and show hint in status bar
        ASSERT_TRUE(QMetaObject::invokeMethod(
            friends_page, "transfer_to_friend_requested", Qt::DirectConnection,
            Q_ARG(QString, QStringLiteral("no-such-id")),
            Q_ARG(QString, QStringLiteral("不存在的好友"))));
        QApplication::processEvents();
        EXPECT_TRUE(airdrop->selected_device_id().isEmpty());
        EXPECT_TRUE(window.statusBar()->currentMessage().contains(QStringLiteral("请先完成配对")))
            << window.statusBar()->currentMessage().toStdString();

        MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-friend-mw-1"));
}

namespace {
void flush_deferred_delete()
{
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

bool any_label_text(const QWidget* root, const QString& text)
{
    flush_deferred_delete();
    for (const auto* l : root->findChildren<QLabel*>()) {
        if (l->text() == text || l->accessibleName() == text) return true;
    }
    return false;
}

int device_row_count(const QWidget* root)
{
    flush_deferred_delete();
    return root->findChildren<QPushButton*>(QStringLiteral("deviceRow")).size();
}
}

TEST(PairedDeviceLedger, SetPairedDevicesDrivesAllFourPagesAndEmptyStates)
{
    falcon::desktop::PairedDevice a;
    a.id = QStringLiteral("stub-pd-a");
    a.name = QStringLiteral("StubLedgerAlpha");
    a.platform = QStringLiteral("linux");
    a.online = true;
    falcon::desktop::PairedDevice b = a;
    b.id = QStringLiteral("stub-pd-b");
    b.name = QStringLiteral("StubLedgerBeta");

    {
        falcon::desktop::proto::CrossDevicePage page;
        page.set_paired_devices({a, b});
        EXPECT_TRUE(any_label_text(&page, a.name));
        EXPECT_TRUE(any_label_text(&page, b.name));
        page.set_paired_devices({});
        EXPECT_FALSE(any_label_text(&page, a.name));
        EXPECT_FALSE(any_label_text(&page, b.name));
    }
    {
        falcon::desktop::proto::AirdropPage page;
        page.set_paired_devices({a, b});
        EXPECT_EQ(device_row_count(&page), 2);
        page.select_device(a.id);
        EXPECT_EQ(page.selected_device_id(), a.id);
        page.set_paired_devices({});
        EXPECT_EQ(device_row_count(&page), 0);
    }
    {
        falcon::desktop::NearbyPage page;
        page.set_paired_devices({a, b});
        EXPECT_TRUE(any_label_text(&page, a.name));
        EXPECT_TRUE(any_label_text(&page, b.name));
        page.set_paired_devices({});
        EXPECT_FALSE(any_label_text(&page, a.name));
        EXPECT_FALSE(any_label_text(&page, b.name));
    }
    {
        falcon::desktop::proto::NasWebPage page;
        page.set_paired_devices({a, b});
        EXPECT_TRUE(any_label_text(&page, QStringLiteral("2")));
        page.set_paired_devices({});
        EXPECT_TRUE(any_label_text(&page, QStringLiteral("0")));
    }
}

TEST(PairedDeviceLedger, MainWindowPushesSnapshotAndFallsBackToLocalStoreOffDaemon)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("local-fallback-pd"));
    falcon::desktop::PairedDevice loc;
    loc.id = QStringLiteral("local-fallback-pd");
    loc.name = QStringLiteral("LocalFallbackDevice");
    loc.platform = QStringLiteral("windows");
    falcon::desktop::LocalStore::instance().add_paired_device(loc);

    falcon::desktop::PairedDevice d1;
    d1.id = QStringLiteral("mw-stub-1");
    d1.name = QStringLiteral("MwStubDeviceOne");
    d1.platform = QStringLiteral("macOS");
    falcon::desktop::PairedDevice d2 = d1;
    d2.id = QStringLiteral("mw-stub-2");
    d2.name = QStringLiteral("MwStubDeviceTwo");

    QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* cross = window.findChild<falcon::desktop::proto::CrossDevicePage*>();
        auto* air = window.findChild<falcon::desktop::proto::AirdropPage*>();
        auto* near = window.findChild<falcon::desktop::NearbyPage*>();
        auto* nas = window.findChild<falcon::desktop::proto::NasWebPage*>();
        ASSERT_NE(cross, nullptr);
        ASSERT_NE(air, nullptr);
        ASSERT_NE(near, nullptr);
        ASSERT_NE(nas, nullptr);
        EXPECT_TRUE(any_label_text(cross, loc.name)) << "off daemon fallback reads LocalStore";

        window.apply_paired_devices_snapshot({d1, d2});
        EXPECT_TRUE(any_label_text(cross, d1.name));
        EXPECT_TRUE(any_label_text(cross, d2.name));
        EXPECT_EQ(device_row_count(air), 2);
        EXPECT_TRUE(any_label_text(near, d1.name));
        EXPECT_TRUE(any_label_text(nas, QStringLiteral("2")));

        window.apply_paired_devices_snapshot({});
        EXPECT_FALSE(any_label_text(cross, d1.name));
        EXPECT_EQ(device_row_count(air), 0);
        EXPECT_FALSE(any_label_text(near, d1.name));
        EXPECT_TRUE(any_label_text(nas, QStringLiteral("0")));

        ::MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("local-fallback-pd"));
}

namespace {
class PairRpcStub108c final : public QTcpServer {
public:
    QStringList removed_ids;
    int status_calls = 0;
    bool saw_connection_status_after_remove = false;

    bool start() {
        connect(this, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket* s = nextPendingConnection()) {
                auto buf = std::make_shared<QByteArray>();
                connect(s, &QTcpSocket::readyRead, s, [this, s, buf]() {
                    if (s->property("handled").toBool()) return;
                    buf->append(s->readAll());
                    const int hdr = buf->indexOf("\r\n\r\n");
                    if (hdr < 0) return;
                    int clen = 0;
                    for (const QByteArray& line : buf->left(hdr).split('\n')) {
                        if (line.toLower().startsWith("content-length:")) {
                            clen = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (buf->size() < hdr + 4 + clen) return;
                    s->setProperty("handled", true);
                    const QByteArray body = buf->mid(hdr + 4, clen);
                    const auto req = nlohmann::json::parse(
                        body.constData(), body.constData() + body.size(), nullptr, false);
                    const std::string method = (req.is_object() && req.value("method", std::string()).size())
                        ? req.value("method", std::string()) : std::string();
                    const nlohmann::json id = req.is_object() && req.contains("id") ? req["id"] : nlohmann::json(1);
                    nlohmann::json result = nlohmann::json::object();
                    if (method == "falcon.pairRemoveDevice") {
                        if (req.contains("params") && req["params"].is_array() && !req["params"].empty()) {
                            removed_ids.append(QString::fromStdString(req["params"][0].get<std::string>()));
                        }
                        result = {{"removed", true}, {"devices", nlohmann::json::array()}};
                    } else if (method == "falcon.connectionStatus") {
                        ++status_calls;
                        if (!removed_ids.isEmpty()) saw_connection_status_after_remove = true;
                        result = {{"devices", nlohmann::json::array()}, {"summary", nlohmann::json::object()}};
                    }
                    const nlohmann::json resp = {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
                    const std::string out_body = resp.dump();
                    QByteArray http = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: "
                        + QByteArray::number(static_cast<qulonglong>(out_body.size()))
                        + "\r\nConnection: close\r\n\r\n" + QByteArray(out_body.data(), static_cast<int>(out_body.size()));
                    s->write(http);
                    s->flush();
                    s->disconnectFromHost();
                });
            }
        });
        return listen(QHostAddress::LocalHost, 0);
    }
    int port() const { return serverPort(); }
};

QPushButton* find_remove_button(QWidget* root, const QString& id)
{
    flush_deferred_delete();
    for (auto* b : root->findChildren<QPushButton*>()) {
        if (b->property("falcon_item_id").toString() == id) return b;
    }
    return nullptr;
}
}

TEST(CrossDeviceRemoveLedger, SignalCarriesIdWithoutLocalDeleteWhenExternalHandlerEnabled)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-ext-1"));
    falcon::desktop::PairedDevice d;
    d.id = QStringLiteral("rem-ext-1");
    d.name = QStringLiteral("ExternalTarget");
    falcon::desktop::LocalStore::instance().add_paired_device(d);

    {
        falcon::desktop::proto::CrossDevicePage page;
        page.set_external_remove_handler(true);
        QString got_id;
        QObject::connect(&page, &falcon::desktop::proto::CrossDevicePage::remove_device_requested,
                         [&got_id](const QString& id) { got_id = id; });
        auto* btn = find_remove_button(&page, QStringLiteral("rem-ext-1"));
        ASSERT_NE(btn, nullptr);
        btn->click();
        EXPECT_EQ(got_id, QStringLiteral("rem-ext-1")) << "stub callback receives exact device id";
        bool still_local = false;
        for (const auto& pd : falcon::desktop::LocalStore::instance().paired_devices()) {
            if (pd.id == d.id) still_local = true;
        }
        EXPECT_TRUE(still_local) << "external handler active: page does not fake-delete LocalStore itself";
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-ext-1"));
}

TEST(CrossDeviceRemoveLedger, MainWindowNonDaemonDeletesLocalAndDaemonCallsPairRemoveThenRefetches)
{
    // Non-daemon path: MainWindow handles signal and removes from LocalStore.
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-local-1"));
    {
        falcon::desktop::PairedDevice d;
        d.id = QStringLiteral("rem-local-1");
        d.name = QStringLiteral("LocalOnlyDevice");
        falcon::desktop::LocalStore::instance().add_paired_device(d);
    }
    QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* settings = window.findChild<falcon::desktop::SettingsPage*>();
        ASSERT_NE(settings, nullptr);
        settings->set_daemon_mode_enabled(false);
        auto* cross = window.findChild<falcon::desktop::proto::CrossDevicePage*>();
        ASSERT_NE(cross, nullptr);
        cross->refresh();
        auto* btn = find_remove_button(cross, QStringLiteral("rem-local-1"));
        ASSERT_NE(btn, nullptr);
        btn->click();
        bool still_local = false;
        for (const auto& pd : falcon::desktop::LocalStore::instance().paired_devices()) {
            if (pd.id == QStringLiteral("rem-local-1")) still_local = true;
        }
        EXPECT_FALSE(still_local) << "non-daemon mode removes LocalStore record";
        ::MainWindowTestPeer::quit(window);
    }

    // Daemon path: stub JSON-RPC server records falcon.pairRemoveDevice id and serves empty ledger on refetch.
    PairRpcStub108c rpc;
    ASSERT_TRUE(rpc.start());
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-daemon-9"));
    {
        falcon::desktop::PairedDevice mirror;
        mirror.id = QStringLiteral("rem-daemon-9");
        mirror.name = QStringLiteral("DaemonTargetDevice");
        falcon::desktop::LocalStore::instance().add_paired_device(mirror);
    }
    QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), true);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        auto* settings = window.findChild<falcon::desktop::SettingsPage*>();
        ASSERT_NE(settings, nullptr);
        settings->set_daemon_mode_enabled(true);
        settings->set_daemon_rpc_url(QStringLiteral("http://127.0.0.1:%1/jsonrpc").arg(rpc.port()));

        falcon::desktop::PairedDevice pd;
        pd.id = QStringLiteral("rem-daemon-9");
        pd.name = QStringLiteral("DaemonTargetDevice");
        window.apply_paired_devices_snapshot({pd});

        auto* cross = window.findChild<falcon::desktop::proto::CrossDevicePage*>();
        ASSERT_NE(cross, nullptr);
        auto* btn = find_remove_button(cross, QStringLiteral("rem-daemon-9"));
        ASSERT_NE(btn, nullptr);
        btn->click();

        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 8000 &&
               !(rpc.removed_ids.contains(QStringLiteral("rem-daemon-9"))
                 && rpc.saw_connection_status_after_remove
                 && find_remove_button(cross, QStringLiteral("rem-daemon-9")) == nullptr)) {
            QApplication::processEvents(QEventLoop::AllEvents, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        flush_deferred_delete();
        EXPECT_TRUE(rpc.removed_ids.contains(QStringLiteral("rem-daemon-9")))
            << "daemon mode called falcon.pairRemoveDevice with exact device id";
        EXPECT_TRUE(rpc.saw_connection_status_after_remove)
            << "after pairRemoveDevice, ledger is re-fetched via connectionStatus";
        bool still_mirror = false;
        for (const auto& p : falcon::desktop::LocalStore::instance().paired_devices()) {
            if (p.id == QStringLiteral("rem-daemon-9")) still_mirror = true;
        }
        EXPECT_FALSE(still_mirror) << "local mirror removed after daemon pairRemoveDevice success";
        EXPECT_EQ(find_remove_button(cross, QStringLiteral("rem-daemon-9")), nullptr)
            << "re-pulled empty daemon ledger updates page cards";

        settings->set_daemon_mode_enabled(false);
        QSettings().setValue(QStringLiteral("desktop/daemon_mode_enabled"), false);
        ::MainWindowTestPeer::quit(window);
    }
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("rem-daemon-9"));
}


namespace {
void send_enter(QWidget* w)
{
    QEnterEvent ev(QPointF(2, 2), QPointF(2, 2), QPointF(2, 2));
    QApplication::sendEvent(w, &ev);
}
void send_leave(QWidget* w)
{
    QEvent ev(QEvent::Leave);
    QApplication::sendEvent(w, &ev);
}
}

TEST(ToastHostStack, MaxThreeFifoQueueAndBodyClickDoesNotCloseAndCloseButtonCloses)
{
    falcon::desktop::ToastHost host(nullptr);
    host.resize(600, 600);
    host.show();
    host.set_timeout_ms_for_test(60000);

    host.show_toast(QStringLiteral("t1"), QStringLiteral("m1"));
    host.show_toast(QStringLiteral("t2"), QStringLiteral("m2"));
    host.show_toast(QStringLiteral("t3"), QStringLiteral("m3"));
    host.show_toast(QStringLiteral("t4"), QStringLiteral("m4"));
    ASSERT_EQ(host.card_count(), 3) << "Queue is capped at 3 cards";
    // Oldest t1 evicted, newest t4 present
    QWidget* first = host.card_at(0);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->findChild<QLabel*>(QStringLiteral("toastTitleLabel"))->text(), QStringLiteral("t2"));
    EXPECT_EQ(host.card_at(2)->findChild<QLabel*>(QStringLiteral("toastTitleLabel"))->text(), QStringLiteral("t4"));

    // Clicking card body (label area) must NOT close the card
    QLabel* body_label = first->findChild<QLabel*>(QStringLiteral("toastMessageLabel"));
    ASSERT_NE(body_label, nullptr);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(2, 2), QPointF(2, 2), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(body_label, &press);
    EXPECT_EQ(host.card_count(), 3) << "Body click must not close toast card";

    // Clicking x button closes just that card
    auto* close_btn = first->findChild<QPushButton*>(QStringLiteral("toastCloseButton"));
    ASSERT_NE(close_btn, nullptr);
    close_btn->click();
    EXPECT_EQ(host.card_count(), 2);
}

TEST(ToastHostStack, HoverPausesAndLeaveResumesCountdown)
{
    falcon::desktop::ToastHost host(nullptr);
    host.resize(600, 600);
    host.show();
    host.set_timeout_ms_for_test(600);  // 600ms lifetime for fast deterministic test

    host.show_toast(QStringLiteral("hover-me"), QStringLiteral("body"));
    ASSERT_EQ(host.card_count(), 1);
    QWidget* card = host.card_at(0);
    ASSERT_NE(card, nullptr);

    // Enter hover before timeout, hold well past original timeout
    send_enter(card);
    QEventLoop loop;
    QTimer::singleShot(900, &loop, &QEventLoop::quit);
    loop.exec();
    EXPECT_EQ(host.card_count(), 1) << "Card must stay visible while hovered past timeout";

    // Leave resumes remaining time -> closes shortly afterwards
    send_leave(card);
    QEventLoop loop2;
    QTimer::singleShot(700, &loop2, &QEventLoop::quit);
    loop2.exec();
    EXPECT_EQ(host.card_count(), 0) << "After leave, remaining timer resumes and expires card";
}

TEST(ToastHostStack, UsesThemeCardTokensAndRepositionsBottomRight)
{
    falcon::desktop::ToastHost host(nullptr);
    host.resize(700, 500);
    falcon::desktop::ThemeTokens custom = falcon::desktop::tokens_for(falcon::desktop::ThemeFamily::Warm, falcon::desktop::ThemeType::Dark);
    custom.card = QColor(0x12, 0x34, 0x56);
    custom.card_border = QColor(0x65, 0x43, 0x21);
    host.set_theme_tokens(custom);
    host.show_toast(QStringLiteral("style"), QStringLiteral("body"));
    ASSERT_EQ(host.card_count(), 1);
    QWidget* card = host.card_at(0);
    EXPECT_TRUE(card->styleSheet().contains(QStringLiteral("#123456")) || card->styleSheet().contains(QStringLiteral("rgba(82, 52, 86")));
    ASSERT_NE(card->findChild<QLabel*>(QStringLiteral("toastIconPlate")), nullptr);
    EXPECT_EQ(card->findChild<QLabel*>(QStringLiteral("toastIconPlate"))->size(), QSize(22, 22));
    ASSERT_NE(card->findChild<QProgressBar*>(QStringLiteral("toastCountdownBar")), nullptr);
    EXPECT_EQ(card->findChild<QProgressBar*>(QStringLiteral("toastCountdownBar"))->height(), 2);
    // Positioned near parent bottom-right (host itself is parent-less window here; check reposition math with real parent)
    QWidget parent;
    parent.resize(900, 700);
    falcon::desktop::ToastHost child_host(&parent);
    child_host.show_toast(QStringLiteral("dock"), QStringLiteral("bottom-right"));
    child_host.reposition();
    EXPECT_EQ(child_host.x(), parent.width() - child_host.width() - 24);
    EXPECT_EQ(child_host.y(), parent.height() - child_host.height() - 24);
}

TEST(ToastHostActions, ActionButtonRunsCallbackAndClosesOnlyItsCard)
{
    falcon::desktop::ToastHost host(nullptr);
    host.resize(700, 600);
    host.show();
    host.set_timeout_ms_for_test(60000);

    int ran = 0;
    host.show_toast(QStringLiteral("keep"), QStringLiteral("body"));
    host.show_toast(QStringLiteral("act"), QStringLiteral("body2"), false,
                    {falcon::desktop::ToastAction{QStringLiteral("Run"), [&ran]() { ++ran; }}});
    ASSERT_EQ(host.card_count(), 2);
    auto* btn = host.card_at(1)->findChild<QPushButton*>(QStringLiteral("toastActionButton"));
    ASSERT_NE(btn, nullptr);
    EXPECT_EQ(btn->text(), QStringLiteral("Run"));
    btn->click();
    EXPECT_EQ(ran, 1);
    EXPECT_EQ(host.card_count(), 1);
    EXPECT_EQ(host.card_at(0)->findChild<QLabel*>(QStringLiteral("toastTitleLabel"))->text(), QStringLiteral("keep"));
}

TEST(MainWindowToastActions, CompletionAggregatesBatchAndFailureHasViewAction)
{
    QSettings().setValue(QStringLiteral("desktop/notifications_enabled"), true);
    QSettings().setValue(QStringLiteral("desktop/notify_error_enabled"), true);
    QSettings().setValue(QStringLiteral("notify_foreground_inapp"), true);
    {
        falcon::desktop::MainWindow window;
        window.show();
        settle(window);
        window.set_toast_batch_interval_for_test(150);
        for (auto* b : window.findChildren<QCheckBox*>()) {
            if (b->accessibleName() == QStringLiteral("前台时仅应用内提醒")) b->setChecked(true);
            if (b->accessibleName() == QStringLiteral("下载完成提醒")) b->setChecked(true);
            if (b->accessibleName() == QStringLiteral("错误提醒")) b->setChecked(true);
        }

        // Seed snapshots so bytes total can be summed
        auto mk_snap = [](falcon::TaskId id, const std::string& p, quint64 bytes) {
            falcon::daemon::rpc::TaskSnapshot s;
            s.id = id;
            s.output_path = p;
            s.total_bytes = bytes;
            s.status = falcon::TaskStatus::Completed;
            return s;
        };
        MainWindowTestPeer::seed_snapshots(window, {
            mk_snap(8801, "/tmp/one.iso", 2048),
            mk_snap(8802, "/tmp/two.iso", 2048),
            mk_snap(8803, "/tmp/three.iso", 2048),
            mk_snap(8804, "/tmp/fail.iso", 512)
        });

        // Single completion: not emitted immediately; after ~150ms window emits 1 card with 2 action buttons
        MainWindowTestPeer::complete_task(window, 8801, QStringLiteral("/tmp/one.iso"), 3);
        EXPECT_EQ(MainWindowTestPeer::toast_cards(window), 0) << "Completion must wait for batch window";
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 2000 && MainWindowTestPeer::toast_cards(window) == 0) {
            QApplication::processEvents(QEventLoop::AllEvents, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_EQ(MainWindowTestPeer::toast_cards(window), 1);
        QWidget* card = MainWindowTestPeer::toast_card_at(window, 0);
        QStringList labels;
        for (auto* b : card->findChildren<QPushButton*>(QStringLiteral("toastActionButton"))) labels << b->text();
        EXPECT_TRUE(labels.contains(QStringLiteral("打开文件"))) << labels.join(",").toStdString();
        EXPECT_TRUE(labels.contains(QStringLiteral("打开文件夹")));

        // Close single card via its x button
        card->findChild<QPushButton*>(QStringLiteral("toastCloseButton"))->click();
        QApplication::processEvents();
        EXPECT_EQ(MainWindowTestPeer::toast_cards(window), 0);

        // Batch completion of 3 tasks -> 1 aggregated card with total size and View Completed action
        window.set_toast_batch_interval_for_test(120);
        MainWindowTestPeer::complete_task(window, 8801, QStringLiteral("/tmp/one.iso"), 3);
        MainWindowTestPeer::complete_task(window, 8802, QStringLiteral("/tmp/two.iso"), 3);
        MainWindowTestPeer::complete_task(window, 8803, QStringLiteral("/tmp/three.iso"), 3);
        t.restart();
        while (t.elapsed() < 2000 && MainWindowTestPeer::toast_cards(window) == 0) {
            QApplication::processEvents(QEventLoop::AllEvents, 20);
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_EQ(MainWindowTestPeer::toast_cards(window), 1);
        card = MainWindowTestPeer::toast_card_at(window, 0);
        auto* title_label = card->findChild<QLabel*>(QStringLiteral("toastTitleLabel"));
        ASSERT_NE(title_label, nullptr);
        EXPECT_TRUE(title_label->text().contains(QStringLiteral("3 个任务已完成"))) << title_label->text().toStdString();
        EXPECT_TRUE(title_label->text().contains(falcon::desktop::fmt::bytes(6144)))
            << title_label->text().toStdString();
        QPushButton* view_done = nullptr;
        for (auto* b : card->findChildren<QPushButton*>(QStringLiteral("toastActionButton"))) {
            if (b->text() == QStringLiteral("查看已完成")) view_done = b;
        }
        ASSERT_NE(view_done, nullptr);
        view_done->click();
        QApplication::processEvents();
        EXPECT_EQ(MainWindowTestPeer::toast_cards(window), 0) << "Action closes its toast card";
        EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), MainWindowTestPeer::download_page(window));
        EXPECT_EQ(window.findChild<falcon::desktop::DownloadPage*>()->view_mode(),
                  falcon::desktop::DownloadViewMode::Completed);

        // Failure toast has View action -> opens task detail for failed task and closes card
        MainWindowTestPeer::fail_task(window, 8804, QStringLiteral("disk full"));
        QApplication::processEvents();
        int fail_cards = MainWindowTestPeer::toast_cards(window);
        ASSERT_GE(fail_cards, 1);
        // Find card with a View (查看) action button
        QPushButton* view_btn = nullptr;
        QWidget* fail_card = nullptr;
        for (int i = 0; i < MainWindowTestPeer::toast_cards(window); ++i) {
            QWidget* c = MainWindowTestPeer::toast_card_at(window, i);
            for (auto* b : c->findChildren<QPushButton*>(QStringLiteral("toastActionButton"))) {
                if (b->text() == QStringLiteral("查看")) { view_btn = b; fail_card = c; }
            }
        }
        ASSERT_NE(view_btn, nullptr);
        bool dialog_closed = false;
        QTimer closer;
        closer.setInterval(20);
        QObject::connect(&closer, &QTimer::timeout, &window, [&]() {
            if (auto* dlg = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                dialog_closed = true;
                dlg->reject();
            }
        });
        closer.start();
        view_btn->click();
        closer.stop();
        EXPECT_TRUE(dialog_closed) << "View action opens task detail dialog";
        EXPECT_EQ(window.property("lastDetailOpenedTaskId").toULongLong(), 8804ull);
        QApplication::processEvents();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        bool fail_card_gone = true;
        for (int i = 0; i < MainWindowTestPeer::toast_cards(window); ++i) {
            if (MainWindowTestPeer::toast_card_at(window, i) == fail_card) fail_card_gone = false;
        }
        EXPECT_TRUE(fail_card_gone) << "View action closes its failure toast card";

        ::MainWindowTestPeer::quit(window);
    }
}

TEST(MainWindowFeatureFlags, SidebarRateFooterRightClickLandsOnAppearanceWithFocus)
{
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    auto* footer = window.findChild<QWidget*>(QStringLiteral("sideBarFooter"));
    ASSERT_NE(footer, nullptr);
    QContextMenuEvent ev(QContextMenuEvent::Mouse, QPoint(4, 4));
    QApplication::sendEvent(footer, &ev);
    QApplication::processEvents();

    auto* settings = window.findChild<falcon::desktop::SettingsPage*>();
    ASSERT_NE(settings, nullptr);
    QPushButton* appearance = nullptr;
    for (auto* b : settings->findChildren<QPushButton*>("settingsCategory")) {
        if (b->text() == QStringLiteral("外观")) appearance = b;
    }
    ASSERT_NE(appearance, nullptr);
    EXPECT_TRUE(appearance->isChecked());

    // Currently checked segmented button inside 状态栏位置 row holds focus.
    bool focused_checked = false;
    for (auto* b : settings->findChildren<QPushButton*>()) {
        if (b->isChecked() && b->hasFocus()) focused_checked = true;
    }
    EXPECT_TRUE(focused_checked);
    ::MainWindowTestPeer::quit(window);
}

// UIP-036：自动发现关闭时隐藏筛选、禁用刷新、显示「开启发现」空态卡
TEST(NearbyPageState, DiscoveryOffHidesTabsDisablesRefreshAndShowsEnableCard)
{
    falcon::desktop::NearbyPage page;
    page.show();
    settle(page);
    auto* tabs = page.findChild<QWidget*>(QStringLiteral("nearbyTabsContainer"));
    ASSERT_NE(tabs, nullptr);
    auto* reload = page.findChild<QPushButton*>(QStringLiteral("nearbyReloadButton"));
    ASSERT_NE(reload, nullptr);
    auto* browse = page.findChild<QCheckBox*>(QStringLiteral("browseNearby"));
    ASSERT_NE(browse, nullptr);
    auto* status = page.findChild<QLabel*>(QStringLiteral("nearbyStatus"));
    ASSERT_NE(status, nullptr);

    // The page starts with discovery off (browse unchecked by default).
    EXPECT_FALSE(browse->isChecked());
    EXPECT_FALSE(tabs->isVisible()) << "关闭时应隐藏筛选 tabs";
    EXPECT_FALSE(reload->isEnabled()) << "关闭时刷新钮禁用";
    EXPECT_EQ(status->text(), QStringLiteral("自动发现已关闭"));
    auto* enable = page.findChild<QPushButton*>(QStringLiteral("enableDiscoveryButton"));
    ASSERT_NE(enable, nullptr) << "结果区应有「开启发现」空态卡按钮";
    EXPECT_TRUE(enable->isVisible());

    enable->click();
    QApplication::processEvents();
    EXPECT_TRUE(browse->isChecked()) << "「开启发现」应勾回自动发现";
    EXPECT_TRUE(tabs->isVisible()) << "开启时筛选还原";
    EXPECT_TRUE(reload->isEnabled()) << "开启时刷新钮还原";
}

// UIP-038：同步项前三行原型顺序，其余项默认折叠在「其他同步选项」
TEST(CrossDeviceSyncLayout, FirstThreeLabelsOrderedAndOthersCollapsible)
{
    falcon::desktop::proto::CrossDevicePage page;
    page.show();
    settle(page);

    auto* toggle = page.findChild<QPushButton*>(QStringLiteral("syncOtherOptionsToggle"));
    ASSERT_NE(toggle, nullptr) << "应有「其他同步选项」折叠标题";
    auto* body = page.findChild<QWidget*>(QStringLiteral("syncOtherOptionsBody"));
    ASSERT_NE(body, nullptr);
    EXPECT_FALSE(body->isVisible()) << "默认折叠";
    toggle->click();
    QApplication::processEvents();
    EXPECT_TRUE(body->isVisible()) << "点击展开";
    EXPECT_EQ(toggle->text(), QStringLiteral("其他同步选项 ▾"));
    toggle->click();
    QApplication::processEvents();
    EXPECT_FALSE(body->isVisible()) << "再点收起";

    QStringList texts;
    for (auto* label : page.findChildren<QLabel*>()) {
        const QString text = label->text();
        if (text == QStringLiteral("好友消息") || text == QStringLiteral("下载记录")
            || text == QStringLiteral("跨设备剪贴板") || text == QStringLiteral("个人词库")
            || text == QStringLiteral("常用语") || text == QStringLiteral("隔空传送"))
            texts.append(text);
    }
    ASSERT_GE(texts.size(), 3) << texts.join(",").toStdString();
    EXPECT_EQ(texts.value(0), QStringLiteral("好友消息"));
    EXPECT_EQ(texts.value(1), QStringLiteral("下载记录"));
    EXPECT_EQ(texts.value(2), QStringLiteral("跨设备剪贴板"));
}

// UIP-039：好友消息同步须登录后显式授权
TEST(CrossDeviceSyncLayout, FriendMessageSyncRequiresSignIn)
{
    falcon::desktop::proto::CrossDevicePage page;
    page.show();
    settle(page);
    falcon::desktop::LocalStore::instance().set_sync_enabled(
        QStringLiteral("friend_messages"), false);
    page.set_account_state(true, false);
    int login_emits = 0;
    QObject::connect(&page, &falcon::desktop::proto::CrossDevicePage::login_requested,
                     [&login_emits] { ++login_emits; });
    QCheckBox* toggle = nullptr;
    for (auto* box : page.findChildren<QCheckBox*>()) {
        if (box->property("falcon_sync_key").toString() == QStringLiteral("friend_messages")) {
            toggle = box;
            break;
        }
    }
    ASSERT_NE(toggle, nullptr) << "好友消息开关必须存在";
    toggle->setChecked(true);
    QApplication::processEvents();
    EXPECT_FALSE(toggle->isChecked()) << "未登录应回退勾选";
    EXPECT_EQ(login_emits, 1) << "应发一次 login_requested";

    page.set_account_state(true, true);
    toggle->setChecked(true);
    QApplication::processEvents();
    EXPECT_TRUE(toggle->isChecked()) << "登录后可开启";
    EXPECT_EQ(login_emits, 1);
    falcon::desktop::LocalStore::instance().set_sync_enabled(
        QStringLiteral("friend_messages"), false);
}

// UIP-042：附近设备卡头「查看全部设备 ›」导航到 nearby 页
// UIP-042：接收方单选行与发送钮合并在同一张「发送文件」卡
TEST(AirdropSendArea, ReceiverRowsAndSendButtonShareOneCard)
{
    falcon::desktop::proto::AirdropPage page;
    falcon::desktop::PairedDevice pd;
    pd.id = QStringLiteral("p1");
    pd.name = QStringLiteral("主机A");
    pd.platform = QStringLiteral("windows");
    pd.online = true;
    page.set_paired_devices({pd});
    page.show();
    QApplication::processEvents();

    QWidget* send_card = nullptr;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("发送文件")) send_card = label->parentWidget();
    }
    ASSERT_NE(send_card, nullptr) << "应有「发送文件」卡";
    const auto rows = send_card->findChildren<QPushButton*>(QStringLiteral("deviceRow"));
    ASSERT_EQ(rows.size(), 1) << "接收方单选行应在发送文件卡内";
    QPushButton* send = nullptr;
    for (auto* button : send_card->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("选择文件和接收设备")) send = button;
    }
    ASSERT_NE(send, nullptr) << "发送钮应在同一张卡内";
}

// UIP-052：消息会话「发送文件」预选当前好友的已配对设备
TEST(MainWindowFeatureFlags, MessagesSendFilePreselectsContactReceiver)
{
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-msg-1"));
    falcon::desktop::PairedDevice d;
    d.id = QStringLiteral("dev-msg-1");
    d.name = QStringLiteral("会话桌面机");
    d.platform = QStringLiteral("windows");
    falcon::desktop::LocalStore::instance().add_paired_device(d);
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    auto* messages = window.findChild<falcon::desktop::MessagesPage*>();
    ASSERT_NE(messages, nullptr);
    messages->set_contacts({falcon::desktop::FriendUser{
        QStringLiteral("dev-msg-1"), QStringLiteral("会话桌面机"), true}});
    messages->select_contact(QStringLiteral("dev-msg-1"));
    QApplication::processEvents();
    QPushButton* send = nullptr;
    for (auto* button : messages->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("发送文件")) send = button;
    }
    ASSERT_NE(send, nullptr);
    send->click();
    QApplication::processEvents();
    auto* airdrop = window.findChild<falcon::desktop::proto::AirdropPage*>();
    ASSERT_NE(airdrop, nullptr);
    EXPECT_EQ(airdrop->selected_device_id(), QStringLiteral("dev-msg-1"))
        << "跳 Airdrop 应预选当前会话好友的配对设备";
    ::MainWindowTestPeer::quit(window);
    falcon::desktop::LocalStore::instance().remove_paired_device(QStringLiteral("dev-msg-1"));
}

// UIP-053：他人个人主页有 primary「发消息」并携带作者 id
// UIP-057：分享管理 compact 卡带范围/状态副行与「复制链接」
namespace {
QVariantMap make_library_item(const QString& id, const QString& title,
                              const QString& author, const QString& url = {})
{
    QVariantMap item;
    item.insert(QStringLiteral("id"), id);
    item.insert(QStringLiteral("title"), title);
    item.insert(QStringLiteral("category"), QStringLiteral("开发工具"));
    item.insert(QStringLiteral("date"), QStringLiteral("2026-12-25"));
    item.insert(QStringLiteral("state"), QStringLiteral("published"));
    item.insert(QStringLiteral("listed"), true);
    item.insert(QStringLiteral("author"), author);
    item.insert(QStringLiteral("description"), title + QStringLiteral(" 说明"));
    item.insert(QStringLiteral("tags"), QStringLiteral("zip,tool"));
    item.insert(QStringLiteral("url"), url);
    return item;
}

QPushButton* find_text_button(QWidget* root, const QString& text)
{
    for (auto* button : root->findChildren<QPushButton*>()) {
        if (button->text() == text) return button;
    }
    return nullptr;
}
} // namespace

// UIP-060：资源详情本人/他人分支与信息架构区块
// UIP-061：主页编辑表单保存读回、他人副行显示 ID
// UIP-062：目录含本人行（计数/无关注钮）与 searchable 过滤
// UIP-063：本人主页访客视角切换隐藏编辑入口并只列公开项
// UIP-064：分类五项按原型顺序，旧「影音」记录在编辑表单里保留
// UIP-065：库页签走 .lib-tabs 胶囊宿主/按钮 objectName
TEST(LibraryTabs, CapsuleTabBarObjectNames)
{
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("catalog"));
    QApplication::processEvents();
    auto* bar = page.findChild<QWidget*>(QStringLiteral("libraryTabBar"));
    ASSERT_NE(bar, nullptr) << "页签宿主应为 #libraryTabBar";
    const auto buttons = bar->findChildren<QPushButton*>(QStringLiteral("libraryTabButton"));
    EXPECT_EQ(buttons.size(), 3) << "公开目录三个页签都应是 #libraryTabButton";
}

TEST(LibraryCategories, PrototypeSetAndLegacyValuePreserved)
{
    QSettings settings;
    settings.setValue(QStringLiteral("library/guest/items"), QVariantList{});
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("profile"));
    QApplication::processEvents();
    auto* publish = find_text_button(&page, QStringLiteral("发布资源"));
    ASSERT_NE(publish, nullptr);
    QStringList seen;
    QTimer::singleShot(0, &page, [&seen] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(dialog, nullptr);
        QComboBox* category = nullptr;
        for (auto* combo : dialog->findChildren<QComboBox*>()) {
            if (combo->findText(QStringLiteral("设计素材")) >= 0) category = combo;
        }
        ASSERT_NE(category, nullptr);
        for (int i = 0; i < category->count(); ++i) seen << category->itemText(i);
        dialog->reject();
    });
    publish->click();
    EXPECT_EQ(seen, QStringList({QStringLiteral("操作系统"), QStringLiteral("开发工具"),
                                 QStringLiteral("设计素材"), QStringLiteral("文档"),
                                 QStringLiteral("其他")}));

    // Legacy record with 影音 keeps its category when reopened for editing.
    QVariantMap legacy = make_library_item(QStringLiteral("legacy-1"),
                                           QStringLiteral("old.zip"), {});
    legacy.insert(QStringLiteral("category"), QStringLiteral("影音"));
    settings.setValue(QStringLiteral("library/guest/items"), QVariantList{legacy});
    page.open(QStringLiteral("catalog"));
    QApplication::processEvents();
    auto* detail_button = find_text_button(&page, QStringLiteral("详情"));
    ASSERT_NE(detail_button, nullptr);
    detail_button->click();
    QApplication::processEvents();
    auto* edit_button = find_text_button(&page, QStringLiteral("编辑发布"));
    ASSERT_NE(edit_button, nullptr);
    QString legacy_seen;
    QTimer::singleShot(0, &page, [&legacy_seen] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(dialog, nullptr);
        for (auto* combo : dialog->findChildren<QComboBox*>()) {
            if (combo->findText(QStringLiteral("影音")) >= 0) legacy_seen = combo->currentText();
        }
        dialog->reject();
    });
    edit_button->click();
    EXPECT_EQ(legacy_seen, QStringLiteral("影音")) << "旧分类应保留不被覆盖";
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryProfilePreview, VisitorModeHidesEditAndFiltersItems)
{
    QSettings settings;
    QVariantMap draft = make_library_item(QStringLiteral("own-draft"),
                                          QStringLiteral("draft.zip"), {});
    draft.insert(QStringLiteral("state"), QStringLiteral("draft"));
    QVariantMap hidden = make_library_item(QStringLiteral("own-hidden"),
                                           QStringLiteral("hidden.zip"), {});
    hidden.insert(QStringLiteral("listed"), false);
    settings.setValue(QStringLiteral("library/guest/items"),
                      QVariantList{draft, hidden,
                                   make_library_item(QStringLiteral("own-public"),
                                                     QStringLiteral("public.zip"), {})});
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("profile"));
    QApplication::processEvents();
    auto* preview = page.findChild<QComboBox*>(QStringLiteral("previewAs"));
    ASSERT_NE(preview, nullptr) << "本人主页应有访客视角下拉";
    EXPECT_NE(find_text_button(&page, QStringLiteral("编辑主页")), nullptr);
    EXPECT_NE(find_text_button(&page, QStringLiteral("发布资源")), nullptr);
    EXPECT_EQ(find_text_button(&page, QStringLiteral("退出预览")), nullptr);

    preview->setCurrentIndex(1);
    QApplication::processEvents();
    flush_deferred_delete();
    EXPECT_EQ(find_text_button(&page, QStringLiteral("编辑主页")), nullptr)
        << "预览态隐藏编辑主页";
    EXPECT_EQ(find_text_button(&page, QStringLiteral("发布资源")), nullptr)
        << "预览态隐藏发布资源";
    EXPECT_NE(find_text_button(&page, QStringLiteral("退出预览")), nullptr)
        << "预览态显示退出预览";
    bool saw_preview_title = false;
    bool saw_public = false;
    bool saw_draft = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("访客预览")) saw_preview_title = true;
        if (label->text() == QStringLiteral("public.zip")) saw_public = true;
        if (label->text() == QStringLiteral("draft.zip")) saw_draft = true;
    }
    EXPECT_TRUE(saw_preview_title) << "预览态标题应改为访客预览";
    EXPECT_TRUE(saw_public) << "公开项仍可见";
    EXPECT_FALSE(saw_draft) << "草稿不应出现在访客预览";

    auto* exit = find_text_button(&page, QStringLiteral("退出预览"));
    ASSERT_NE(exit, nullptr);
    exit->click();
    QApplication::processEvents();
    flush_deferred_delete();
    EXPECT_NE(find_text_button(&page, QStringLiteral("编辑主页")), nullptr)
        << "退出预览恢复本人视角";
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryPeopleDirectory, SelfRowWithCountAndSearchableFilter)
{
    QSettings settings;
    settings.setValue(QStringLiteral("library/guest/nickname"), QStringLiteral("新昵称"));
    settings.setValue(QStringLiteral("library/guest/searchable"), true);
    settings.setValue(QStringLiteral("library/guest/items"),
                      QVariantList{make_library_item(QStringLiteral("own-9"),
                                                     QStringLiteral("about-tool.zip"), {})});
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("catalog"), {}, 1);
    QApplication::processEvents();
    const auto edits = page.findChildren<QLineEdit*>();
    ASSERT_FALSE(edits.isEmpty());
    QLineEdit* query = edits.first();
    query->setText(QStringLiteral("新昵称"));
    QApplication::processEvents();
    EXPECT_NE(find_text_button(&page, QStringLiteral("查看主页")), nullptr);
    EXPECT_EQ(find_text_button(&page, QStringLiteral("关注")), nullptr)
        << "本人行不显示关注钮";
    flush_deferred_delete();
    bool saw_self = false;
    bool saw_count = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("新昵称")) saw_self = true;
        if (label->text() == QStringLiteral("1 个可见资源")) saw_count = true;
    }
    EXPECT_TRUE(saw_self) << "搜本人昵称应找到本人";
    EXPECT_TRUE(saw_count) << "人员卡应带可见资源计数";

    settings.setValue(QStringLiteral("library/guest/searchable"), false);
    settings.sync();
    query->setText(QString());
    QApplication::processEvents();
    query->setText(QStringLiteral("新昵称"));
    QApplication::processEvents();
    flush_deferred_delete();
    saw_self = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("新昵称")) saw_self = true;
    }
    EXPECT_FALSE(saw_self) << "searchable=false 应过滤自身于目录列表";
    settings.remove(QStringLiteral("library/guest/nickname"));
    settings.remove(QStringLiteral("library/guest/searchable"));
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryProfileEdit, FormPersistsAndOthersShowExplicitId)
{
    QSettings settings;
    settings.setValue(QStringLiteral("library/guest/items"),
                      QVariantList{make_library_item(QStringLiteral("own-9"),
                                                     QStringLiteral("about-tool.zip"), {})});
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("profile"));
    QApplication::processEvents();

    auto* edit_button = find_text_button(&page, QStringLiteral("编辑主页"));
    ASSERT_NE(edit_button, nullptr);
    QTimer::singleShot(0, &page, [] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        ASSERT_NE(dialog, nullptr);
        auto* nickname = dialog->findChild<QLineEdit*>(QStringLiteral("editProfileNickname"));
        auto* site = dialog->findChild<QLineEdit*>(QStringLiteral("editProfileSite"));
        auto* bio = dialog->findChild<QPlainTextEdit*>(QStringLiteral("editProfileBio"));
        auto* searchable = dialog->findChild<QCheckBox*>(QStringLiteral("editProfileSearchable"));
        ASSERT_NE(nickname, nullptr);
        ASSERT_NE(site, nullptr);
        ASSERT_NE(bio, nullptr);
        ASSERT_NE(searchable, nullptr);
        nickname->setText(QStringLiteral("新昵称"));
        site->setText(QStringLiteral("https://me.example"));
        bio->setPlainText(QStringLiteral("我的介绍"));
        searchable->setChecked(false);
        auto* buttons = dialog->findChild<QDialogButtonBox*>();
        ASSERT_NE(buttons, nullptr);
        buttons->button(QDialogButtonBox::Save)->click();
    });
    edit_button->click();
    EXPECT_EQ(settings.value(QStringLiteral("library/guest/site")).toString(),
              QStringLiteral("https://me.example"));
    EXPECT_EQ(settings.value(QStringLiteral("library/guest/bio")).toString(),
              QStringLiteral("我的介绍"));
    EXPECT_FALSE(settings.value(QStringLiteral("library/guest/searchable"), true).toBool());
    EXPECT_EQ(settings.value(QStringLiteral("library/guest/nickname")).toString(),
              QStringLiteral("新昵称"));

    // About tab: bio + site + counts line.
    page.open(QStringLiteral("profile"), {}, 2);
    QApplication::processEvents();
    EXPECT_NE(page.findChild<QLabel*>(QStringLiteral("profileAboutBio")), nullptr);
    EXPECT_NE(page.findChild<QLabel*>(QStringLiteral("profileAboutSite")), nullptr);
    auto* counts = page.findChild<QLabel*>(QStringLiteral("profileAboutCounts"));
    ASSERT_NE(counts, nullptr);
    EXPECT_TRUE(counts->text().contains(QStringLiteral("1 个可见资源"))) << counts->text().toStdString();
    EXPECT_TRUE(counts->text().contains(QStringLiteral("0 个合集"))) << counts->text().toStdString();

    // Others' sub-line is an explicit ID, not a fabricated bio.
    page.open(QStringLiteral("profile"), QStringLiteral("author-z"));
    QApplication::processEvents();
    bool saw_id = false;
    for (auto* label : page.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("ID: author-z")) saw_id = true;
    }
    EXPECT_TRUE(saw_id) << "他人副行应显示 ID: author-z";
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryResourceDetail, OwnAndOtherBranchesAndSections)
{
    // Own entry: edit action, no star toggle.
    {
        QSettings settings;
        settings.setValue(QStringLiteral("library/guest/items"),
                          QVariantList{make_library_item(QStringLiteral("own-1"),
                                                         QStringLiteral("mine.zip"), {})});
        falcon::desktop::LibraryPage page;
        page.show();
        settle(page);
        page.open(QStringLiteral("catalog"));
        QApplication::processEvents();
        auto* detail_button = find_text_button(&page, QStringLiteral("详情"));
        ASSERT_NE(detail_button, nullptr);
        detail_button->click();
        QApplication::processEvents();
        EXPECT_NE(find_text_button(&page, QStringLiteral("编辑发布")), nullptr)
            << "本人条目应有「编辑发布」";
        EXPECT_EQ(find_text_button(&page, QStringLiteral("收藏")), nullptr)
            << "本人条目不出现收藏";
        bool saw_source = false;
        bool saw_others = false;
        bool saw_muted_chip = false;
        for (auto* label : page.findChildren<QLabel*>()) {
            if (label->text() == QStringLiteral("文件与来源")) saw_source = true;
            if (label->text() == QStringLiteral("发布者的其他资源")) saw_others = true;
            if (label->objectName() == QStringLiteral("nodeTag")
                && label->property("tagRole").toString() == QStringLiteral("cap-muted"))
                saw_muted_chip = true;
        }
        EXPECT_TRUE(saw_source) << "应有「文件与来源」卡";
        EXPECT_TRUE(saw_others) << "应有「发布者的其他资源」区";
        EXPECT_TRUE(saw_muted_chip) << "标签应为 muted chip";
    }
    // Other's entry: star toggle, no edit; URL offers a primary download.
    {
        QSettings settings;
        settings.setValue(QStringLiteral("library/guest/items"),
                          QVariantList{
                              make_library_item(QStringLiteral("other-1"),
                                                QStringLiteral("theirs.zip"),
                                                QStringLiteral("author-x"),
                                                QStringLiteral("https://example.com/theirs.zip")),
                              make_library_item(QStringLiteral("other-2"),
                                                QStringLiteral("extra.zip"),
                                                QStringLiteral("author-x"))});
        falcon::desktop::LibraryPage page;
        page.show();
        settle(page);
        page.open(QStringLiteral("catalog"));
        QApplication::processEvents();
        auto* detail_button = find_text_button(&page, QStringLiteral("详情"));
        ASSERT_NE(detail_button, nullptr);
        detail_button->click();
        QApplication::processEvents();
        EXPECT_NE(find_text_button(&page, QStringLiteral("收藏")), nullptr)
            << "他人条目应有收藏切换";
        EXPECT_EQ(find_text_button(&page, QStringLiteral("编辑发布")), nullptr)
            << "他人条目不出现编辑发布";
        EXPECT_NE(find_text_button(&page, QStringLiteral("新建下载")), nullptr)
            << "有 url 应给 primary「新建下载」";
        auto* other_row = page.findChild<QLabel*>(QStringLiteral("shareOtherResource"));
        ASSERT_NE(other_row, nullptr) << "应列出同作者其他资源";
        EXPECT_EQ(other_row->text(), QStringLiteral("extra.zip"));
    }
}

TEST(LibraryShareManagement, ScopeLineAndCopyLinkButton)
{
    QSettings settings;
    QVariantList items;
    QVariantMap link_item;
    link_item.insert(QStringLiteral("id"), QStringLiteral("share-link-1"));
    link_item.insert(QStringLiteral("title"), QStringLiteral("release.zip"));
    link_item.insert(QStringLiteral("category"), QStringLiteral("开发工具"));
    link_item.insert(QStringLiteral("date"), QStringLiteral("2026-12-25"));
    link_item.insert(QStringLiteral("state"), QStringLiteral("published"));
    link_item.insert(QStringLiteral("scope"), QStringLiteral("link"));
    link_item.insert(QStringLiteral("url"), QStringLiteral("https://example.com/share/release.zip"));
    link_item.insert(QStringLiteral("listed"), true);
    items.append(link_item);
    settings.setValue(QStringLiteral("library/guest/items"), items);

    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("share-management"), {}, 1);
    QApplication::processEvents();

    QPushButton* copy = page.findChild<QPushButton*>(QStringLiteral("copyShareLinkButton"));
    ASSERT_NE(copy, nullptr) << "有效链接分享应有「复制链接」";
    EXPECT_TRUE(copy->isEnabled());
    QGuiApplication::clipboard()->clear();
    copy->click();
    EXPECT_EQ(QGuiApplication::clipboard()->text(),
              QStringLiteral("https://example.com/share/release.zip"));

    auto* sub = page.findChild<QLabel*>(QStringLiteral("shareScopeLine"));
    ASSERT_NE(sub, nullptr) << "应有范围/状态副行";
    EXPECT_TRUE(sub->text().contains(QStringLiteral("链接"))) << sub->text().toStdString();
    EXPECT_TRUE(sub->text().contains(QStringLiteral("已发布"))) << sub->text().toStdString();
    settings.remove(QStringLiteral("library/guest/items"));
}

TEST(LibraryProfilePage, OtherProfileHasPrimaryMessageButtonEmittingAuthor)
{
    falcon::desktop::LibraryPage page;
    page.show();
    settle(page);
    page.open(QStringLiteral("profile"), QStringLiteral("author-1"));
    QApplication::processEvents();
    QPushButton* chat = nullptr;
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("发消息")) chat = button;
    }
    ASSERT_NE(chat, nullptr) << "他人主页应有「发消息」";
    EXPECT_EQ(chat->objectName(), QStringLiteral("primaryButton"));
    QString got;
    QObject::connect(&page, &falcon::desktop::LibraryPage::chat_requested,
                     [&got](const QString& id) { got = id; });
    chat->click();
    EXPECT_EQ(got, QStringLiteral("author-1"));
}

// UIP-054：好友昵称/组成员 chip/会话头像三处主页入口可点击且携带解析后的 id
TEST(SocialPagesProfileEntry, FriendNameMemberChipAndAvatarCarryResolvedIds)
{
    falcon::desktop::LocalStore& store = falcon::desktop::LocalStore::instance();
    store.remove_friend(QStringLiteral("fr-profile-1"));
    store.remove_share_group(QStringLiteral("grp-profile-1"));
    falcon::desktop::Friend fr;
    fr.id = QStringLiteral("fr-profile-1");
    fr.name = QStringLiteral("好友甲");
    fr.device_count = 1;
    ASSERT_TRUE(store.add_friend(fr));
    falcon::desktop::ShareGroup group;
    group.id = QStringLiteral("grp-profile-1");
    group.name = QStringLiteral("测试组");
    group.members = {QStringLiteral("好友甲")};
    ASSERT_TRUE(store.add_share_group(group));

    {
        falcon::desktop::proto::FriendsPage page;
        page.show();
        settle(page);
        QString got;
        QObject::connect(&page, &falcon::desktop::proto::FriendsPage::profile_requested,
                         [&got](const QString& id) { got = id; });
        QPushButton* name_btn = nullptr;
        for (auto* button : page.findChildren<QPushButton*>(QStringLiteral("profileLinkButton")))
            name_btn = button;
        ASSERT_NE(name_btn, nullptr) << "好友昵称应为可点按钮";
        name_btn->click();
        EXPECT_EQ(got, QStringLiteral("fr-profile-1"));
    }
    {
        falcon::desktop::proto::ShareGroupsPage page;
        page.show();
        settle(page);
        QString got;
        QObject::connect(&page, &falcon::desktop::proto::ShareGroupsPage::profile_requested,
                         [&got](const QString& id) { got = id; });
        QPushButton* chip = nullptr;
        for (auto* button : page.findChildren<QPushButton*>(QStringLiteral("memberChip")))
            chip = button;
        ASSERT_NE(chip, nullptr) << "组成员 chip 应为可点按钮";
        chip->click();
        EXPECT_EQ(got, QStringLiteral("fr-profile-1")) << "chip 应按好友名解析 id";
    }
    {
        falcon::desktop::MessagesPage page;
        page.show();
        settle(page);
        page.set_contacts({falcon::desktop::FriendUser{
            QStringLiteral("fr-profile-1"), QStringLiteral("好友甲"), true}});
        page.select_contact(QStringLiteral("fr-profile-1"));
        QApplication::processEvents();
        QString got;
        QObject::connect(&page, &falcon::desktop::MessagesPage::profile_requested,
                         [&got](const QString& id) { got = id; });
        QPushButton* avatar = nullptr;
        for (auto* button : page.findChildren<QPushButton*>(QStringLiteral("avatarPlate")))
            avatar = button;
        ASSERT_NE(avatar, nullptr) << "会话头像应可点击";
        avatar->click();
        EXPECT_EQ(got, QStringLiteral("fr-profile-1"));
    }
    store.remove_friend(QStringLiteral("fr-profile-1"));
    store.remove_share_group(QStringLiteral("grp-profile-1"));
}

// UIP-055：会话列表行带最后一条消息时间（未读点前、右对齐次要文字）
TEST(MessagesThreadSide, ContactRowsShowLastMessageTime)
{
    falcon::desktop::MessagesPage page;
    page.show();
    settle(page);
    page.set_contacts({falcon::desktop::FriendUser{
        QStringLiteral("u1"), QStringLiteral("好友乙"), true}});
    page.receive(QStringLiteral("u1"), QStringLiteral("hello"));
    QApplication::processEvents();
    const QRegularExpression time_pattern(QStringLiteral("^\\d{2}:\\d{2}$"));
    bool saw_time = false;
    for (auto* label : page.findChildren<QLabel*>(QStringLiteral("workspaceMeta"))) {
        if (time_pattern.match(label->text()).hasMatch()) {
            saw_time = true;
        }
    }
    EXPECT_TRUE(saw_time) << "会话行应有 HH:mm 最后消息时间";
}

TEST(MainWindowFeatureFlags, AirdropViewAllDevicesNavigatesToNearby)
{
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    auto* airdrop = window.findChild<falcon::desktop::proto::AirdropPage*>();
    ASSERT_NE(airdrop, nullptr);
    auto* button = airdrop->findChild<QPushButton*>(QStringLiteral("viewAllDevicesButton"));
    ASSERT_NE(button, nullptr) << "附近候选卡头应有「查看全部设备 ›」入口";
    int emits = 0;
    QObject::connect(airdrop, &falcon::desktop::proto::AirdropPage::view_all_devices_requested,
                     [&emits] { ++emits; });
    button->click();
    QApplication::processEvents();
    EXPECT_EQ(emits, 1);
    bool nearby_visible = false;
    for (auto* widget : window.findChildren<QWidget*>()) {
        if (widget->property("route").toString() == QStringLiteral("nearby")
            && widget->isVisible())
            nearby_visible = true;
    }
    EXPECT_TRUE(nearby_visible) << "点击后应导航到 nearby 页";
    ::MainWindowTestPeer::quit(window);
}

TEST(MainWindowFeatureFlags, GlobalSearchFocusShowsEmptyHintAndLinkActionsAndBottomRow)
{
    falcon::desktop::MainWindow window;
    window.show();
    settle(window);
    auto* edit = window.findChild<QLineEdit*>(QStringLiteral("searchEdit"));
    ASSERT_NE(edit, nullptr);
    auto* popup = window.findChild<QFrame*>(QStringLiteral("globalSearchPopup"));
    ASSERT_NE(popup, nullptr);
    auto* empty_label = window.findChild<QLabel*>(QStringLiteral("searchEmptyState"));
    ASSERT_NE(empty_label, nullptr);
    auto* web_row = window.findChild<QPushButton*>(QStringLiteral("webSearchAction"));
    ASSERT_NE(web_row, nullptr);
    EXPECT_EQ(web_row->text(), QStringLiteral("在资源站搜索…"));

    // Focusing an empty box already opens the panel with the paste hint.
    edit->setFocus(Qt::OtherFocusReason);
    QApplication::processEvents();
    EXPECT_TRUE(popup->isVisible());
    EXPECT_TRUE(empty_label->text().contains(QStringLiteral("粘贴链接按回车新建下载")))
        << empty_label->text().toStdString();

    edit->setText(QStringLiteral("https://example.com/asset.zip"));
    ASSERT_TRUE(QMetaObject::invokeMethod(edit, "textEdited",
        Qt::DirectConnection, Q_ARG(QString, QStringLiteral("https://example.com/asset.zip"))));
    QApplication::processEvents();
    auto* results = window.findChild<QListWidget*>(QStringLiteral("globalSearchResults"));
    ASSERT_NE(results, nullptr);
    EXPECT_FALSE(results->isHidden());
    QListWidgetItem* copy_item = nullptr;
    QListWidgetItem* link_item = nullptr;
    for (int i = 0; i < results->count(); ++i) {
        auto* item = results->item(i);
        if (item->text().contains(QStringLiteral("复制链接"))) copy_item = item;
        if (item->text().contains(QStringLiteral("添加下载链接"))) link_item = item;
    }
    ASSERT_NE(copy_item, nullptr);
    ASSERT_NE(link_item, nullptr);

    QString web_text;
    auto* top_bar = window.findChild<falcon::desktop::TopBar*>();
    ASSERT_NE(top_bar, nullptr);
    QObject::connect(top_bar, &falcon::desktop::TopBar::webSearchRequested,
                     [&web_text](const QString& text) { web_text = text; });
    web_row->click();
    EXPECT_EQ(web_text, QStringLiteral("https://example.com/asset.zip"));
    EXPECT_FALSE(popup->isVisible()) << "web search row closes popup";

    // The copy row must reach the clipboard without deadlocking against the
    // clipboard monitor's polled read.
    QGuiApplication::clipboard()->clear();
    results->setCurrentItem(copy_item);
    ASSERT_TRUE(QMetaObject::invokeMethod(results, "itemClicked",
        Qt::DirectConnection, Q_ARG(QListWidgetItem*, copy_item)));
    EXPECT_EQ(QGuiApplication::clipboard()->text(),
              QStringLiteral("https://example.com/asset.zip"));
    EXPECT_FALSE(popup->isVisible()) << "copy row closes the panel like the other rows";

    ::MainWindowTestPeer::quit(window);
}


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
