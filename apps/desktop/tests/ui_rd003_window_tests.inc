// UI-RD-003: "发现与空间" sibling navigation (资源搜索 / 资源嗅探 / 云盘空间)
// parity with docs/design/ui-next/index.html, plus direct routing and
// switch/back behavior in both normal and narrow windows.
#include "pages/discovery_page.hpp"

#include <QButtonGroup>
#include <QIcon>
#include <QPushButton>
#include <QScrollArea>
#include <QTableWidget>
#include <QWidget>

namespace {

QString checked_nav_screen(falcon::desktop::SideBar& sidebar)
{
    const auto* group = sidebar.findChild<QButtonGroup*>();
    if (!group || !group->checkedButton()) return {};
    return group->checkedButton()->property("screen").toString();
}

QList<QPushButton*> direct_nav_items(QWidget& host)
{
    QList<QPushButton*> result;
    for (auto* button : host.findChildren<QPushButton*>(QStringLiteral("navTab"),
                                                         Qt::FindDirectChildrenOnly)) {
        result.append(button);
    }
    return result;
}

} // namespace

TEST(UIRD003Navigation, SpaceEntriesAreSiblingSecondLevelWithMatchingIcons)
{
    falcon::desktop::SideBar sidebar;
    settle(sidebar);

    QPushButton* section = nullptr;
    for (auto* button : sidebar.findChildren<QPushButton*>(QStringLiteral("navSection"))) {
        if (button->text() == QStringLiteral("发现与空间")) {
            section = button;
            break;
        }
    }
    ASSERT_NE(section, nullptr);
    auto* section_widget = section->parentWidget();
    ASSERT_NE(section_widget, nullptr);
    ASSERT_NE(section_widget->layout(), nullptr);
    ASSERT_GE(section_widget->layout()->count(), 2);
    auto* entries = section_widget->layout()->itemAt(1)->widget();
    ASSERT_NE(entries, nullptr);

    const auto items = direct_nav_items(*entries);
    ASSERT_EQ(items.size(), 3);
    EXPECT_EQ(items[0]->property("screen").toString(), QStringLiteral("discovery"));
    EXPECT_EQ(items[0]->text(), QStringLiteral("资源搜索"));
    EXPECT_EQ(items[1]->property("screen").toString(), QStringLiteral("sniff"));
    EXPECT_EQ(items[1]->text(), QStringLiteral("资源嗅探"));
    EXPECT_EQ(items[2]->property("screen").toString(), QStringLiteral("cloud"));
    EXPECT_EQ(items[2]->text(), QStringLiteral("云盘空间"));

    for (auto* item : items) EXPECT_FALSE(item->icon().isNull());
    EXPECT_NE(items[0]->icon().cacheKey(), items[1]->icon().cacheKey());

    for (auto* button : sidebar.findChildren<QPushButton*>()) {
        EXPECT_NE(button->text(), QStringLiteral("资源发现"))
            << "legacy third-level '资源发现' entry must not remain";
    }

    int sniff_clicked = 0;
    int discovery_clicked = 0;
    QObject::connect(&sidebar, &falcon::desktop::SideBar::pageRequested, &sidebar,
                     [&](const QString& key) { if (key == QLatin1String("sniff")) ++sniff_clicked; });
    QObject::connect(&sidebar, &falcon::desktop::SideBar::discoveryClicked, &sidebar,
                     [&]() { ++discovery_clicked; });

    sidebar.activate_page(QStringLiteral("sniff"));
    EXPECT_EQ(checked_nav_screen(sidebar), QStringLiteral("sniff"));
    EXPECT_EQ(sniff_clicked, 1);
    EXPECT_TRUE(items[1]->isChecked());
    EXPECT_FALSE(items[0]->isChecked());

    sidebar.activate_discovery();
    EXPECT_EQ(checked_nav_screen(sidebar), QStringLiteral("discovery"));
    EXPECT_EQ(discovery_clicked, 1);
    EXPECT_TRUE(items[0]->isChecked());
    EXPECT_FALSE(items[1]->isChecked());
}

TEST(UIRD003Navigation, DiscoveryAndSniffRoutesSwitchDirectlyAndSurviveNarrowWindow)
{
    falcon::desktop::MainWindow window;
    settle(window);
    auto* sidebar = window.findChild<falcon::desktop::SideBar*>();
    ASSERT_NE(sidebar, nullptr);

    // Old discovery route defaults to 资源搜索, with both header entries intact.
    MainWindowTestPeer::open_ws(window, QStringLiteral("discovery"), {}, 0);
    ASSERT_EQ(MainWindowTestPeer::current_stack_widget(window), window.findChild<falcon::desktop::DiscoveryPage*>());
    EXPECT_EQ(checked_nav_screen(*sidebar), QStringLiteral("discovery"));
    auto* discovery = window.findChild<falcon::desktop::DiscoveryPage*>();
    ASSERT_NE(discovery, nullptr);
    bool has_catalog = false;
    bool has_manage = false;
    for (auto* button : discovery->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("公开资源与用户")) has_catalog = true;
        if (button->text() == QStringLiteral("管理资源站")) has_manage = true;
    }
    EXPECT_TRUE(has_catalog);
    EXPECT_TRUE(has_manage);

    // Sniff is a directly addressable sibling route with its own state/actions.
    MainWindowTestPeer::open_ws(window, QStringLiteral("sniff"), {}, 0);
    auto* sniff = window.findChild<falcon::desktop::SniffResourcesPage*>();
    ASSERT_NE(sniff, nullptr);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), sniff);
    EXPECT_EQ(checked_nav_screen(*sidebar), QStringLiteral("sniff"));
    EXPECT_NE(sniff->findChild<QTableWidget*>(QStringLiteral("sniffTable")), nullptr);

    // Switching back and forth preserves independent views.
    MainWindowTestPeer::open_ws(window, QStringLiteral("discovery"), {}, 0);
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), discovery);
    EXPECT_EQ(checked_nav_screen(*sidebar), QStringLiteral("discovery"));
    sidebar->activate_page(QStringLiteral("sniff"));
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), sniff);
    EXPECT_EQ(checked_nav_screen(*sidebar), QStringLiteral("sniff"));

    // Narrow window: sidebar scroll area remains usable and both entries reachable.
    window.resize(820, 560);
    QApplication::processEvents();
    auto* scroll = sidebar->findChild<QScrollArea*>(QStringLiteral("sideBarScroll"));
    ASSERT_NE(scroll, nullptr);
    EXPECT_TRUE(scroll->widgetResizable());
    sidebar->activate_discovery();
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), discovery);
    sidebar->activate_page(QStringLiteral("sniff"));
    EXPECT_EQ(MainWindowTestPeer::current_stack_widget(window), sniff);

    MainWindowTestPeer::quit(window);
}
