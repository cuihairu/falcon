// Feature-flag visibility regression tests (todo F-FLAG-001).
//
// Pins the contract "a feature group turned off in Settings disappears from
// the sidebar": SideBar::set_cross_device_visible(false) hides the whole
// 跨设备与节点 group (header + 跨设备 + NAS 与路由 + NAS Web 管理) and
// set_account_features_visible(false) hides 账号与分享 (账号/好友/隔空传送/
// 分享组/分享记录), with the group header included — no orphan labels, and
// default construction shows everything.
//
// SettingsPage side: the two checkboxes exist inside the 功能开关 section and
// toggle their accessors/signals; set_*(false) round-trips through is_*().

#include <gtest/gtest.h>

#include <QApplication>
#include <QCheckBox>
#include <QEvent>
#include <QLabel>
#include <QPushButton>
#include <QStringList>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include "navigation/sidebar.hpp"
#include "pages/settings_page.hpp"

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

TEST(SidebarFeatureFlags, GroupsVisibleByDefault)
{
    falcon::desktop::SideBar sidebar;
    settle(sidebar);

    EXPECT_NE(nav_button(sidebar, QStringLiteral("跨设备")), nullptr);
    EXPECT_NE(nav_button(sidebar, QStringLiteral("NAS 与路由")), nullptr);
    EXPECT_NE(nav_button(sidebar, QStringLiteral("NAS Web 管理")), nullptr);
    EXPECT_NE(nav_button(sidebar, QStringLiteral("账号")), nullptr);
    EXPECT_NE(nav_button(sidebar, QStringLiteral("好友")), nullptr);
    EXPECT_NE(nav_button(sidebar, QStringLiteral("分享记录")), nullptr);
    // Group headers are labels, checked via text search below.
    bool device_header = false;
    bool social_header = false;
    for (auto* label : sidebar.findChildren<QLabel*>()) {
        if (label->isVisibleTo(&sidebar)) {
            if (label->text() == QStringLiteral("跨设备与节点")) {
                device_header = true;
            }
            if (label->text() == QStringLiteral("账号与分享")) {
                social_header = true;
            }
        }
    }
    EXPECT_TRUE(device_header);
    EXPECT_TRUE(social_header);
}

TEST(SidebarFeatureFlags, CrossDeviceGroupHidesHeaderAndPages)
{
    falcon::desktop::SideBar sidebar;
    settle(sidebar);
    sidebar.set_cross_device_visible(false);
    QApplication::processEvents();

    const QStringList device_texts = {
        QStringLiteral("跨设备"), QStringLiteral("NAS 与路由"),
        QStringLiteral("NAS Web 管理")};
    EXPECT_EQ(visible_button_count(sidebar, device_texts), 0);

    bool device_header = false;
    for (auto* label : sidebar.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("跨设备与节点")
            && label->isVisibleTo(&sidebar)) {
            device_header = true;
        }
    }
    EXPECT_FALSE(device_header) << "隐藏分组后组头不得残留";
}

TEST(SidebarFeatureFlags, AccountGroupHidesHeaderAndPages)
{
    falcon::desktop::SideBar sidebar;
    settle(sidebar);
    sidebar.set_account_features_visible(false);
    QApplication::processEvents();

    const QStringList account_texts = {
        QStringLiteral("账号"), QStringLiteral("好友"),
        QStringLiteral("隔空传送"), QStringLiteral("分享组"),
        QStringLiteral("分享记录")};
    EXPECT_EQ(visible_button_count(sidebar, account_texts), 0);

    bool social_header = false;
    for (auto* label : sidebar.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("账号与分享")
            && label->isVisibleTo(&sidebar)) {
            social_header = true;
        }
    }
    EXPECT_FALSE(social_header) << "隐藏分组后组头不得残留";

    // The other group must stay visible (independent flags).
    EXPECT_NE(nav_button(sidebar, QStringLiteral("跨设备")), nullptr);
}

TEST(SidebarFeatureFlags, HidingBothCollapsesCompletely)
{
    falcon::desktop::SideBar sidebar;
    settle(sidebar);
    sidebar.set_cross_device_visible(false);
    sidebar.set_account_features_visible(false);
    QApplication::processEvents();

    const QStringList flagged = {
        QStringLiteral("跨设备"), QStringLiteral("NAS 与路由"),
        QStringLiteral("NAS Web 管理"), QStringLiteral("账号"),
        QStringLiteral("好友"), QStringLiteral("隔空传送"),
        QStringLiteral("分享组"), QStringLiteral("分享记录")};
    EXPECT_EQ(visible_button_count(sidebar, flagged), 0);
    // Regular pages survive.
    EXPECT_NE(nav_button(sidebar, QStringLiteral("偏好设置")), nullptr);
    EXPECT_NE(nav_button(sidebar, QStringLiteral("回收站")), nullptr);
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

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-feature-flags-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
