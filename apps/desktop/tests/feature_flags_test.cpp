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

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRect>
#include <QDialog>
#include <QKeyEvent>
#include <QScopedPointer>
#include <QMenu>
#include <QSettings>
#include <QSpinBox>
#include <QTimer>
#include <QSystemTrayIcon>
#include <QStringList>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include <cstdio>
#include <memory>

#include "main_window.hpp"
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

    const auto* device_group =
        sidebar.findChild<QWidget*>(QStringLiteral("sideBarDeviceGroup"));
    const auto* social_group =
        sidebar.findChild<QWidget*>(QStringLiteral("sideBarSocialGroup"));
    ASSERT_NE(device_group, nullptr);
    ASSERT_NE(social_group, nullptr);

    const auto nav_rect = [&sidebar](QWidget* widget) {
        return QRect(widget->mapTo(&sidebar, QPoint(0, 0)), widget->size());
    };
    QLabel* device_header_label = nullptr;
    QLabel* social_header_label = nullptr;
    for (auto* label : sidebar.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("跨设备与节点")) {
            device_header_label = label;
            EXPECT_EQ(label->parentWidget()->parentWidget(), device_group);
        } else if (label->text() == QStringLiteral("账号与分享")) {
            social_header_label = label;
            EXPECT_EQ(label->parentWidget()->parentWidget(), social_group);
        }
    }
    ASSERT_NE(device_header_label, nullptr);
    ASSERT_NE(social_header_label, nullptr);

    const QStringList device_items = {
        QStringLiteral("跨设备"), QStringLiteral("NAS 与路由"),
        QStringLiteral("NAS Web 管理")};
    for (const auto& text : device_items) {
        auto* button = nav_button(sidebar, text);
        ASSERT_NE(button, nullptr);
        EXPECT_EQ(button->parentWidget(), device_group);
        const QRect header_rect = nav_rect(device_header_label->parentWidget());
        EXPECT_FALSE(header_rect.intersects(nav_rect(button)))
            << text.toStdString();
    }

    const QStringList account_items = {
        QStringLiteral("账号"), QStringLiteral("好友"),
        QStringLiteral("隔空传送"), QStringLiteral("分享组"),
        QStringLiteral("分享记录")};
    for (const auto& text : account_items) {
        auto* button = nav_button(sidebar, text);
        ASSERT_NE(button, nullptr);
        EXPECT_EQ(button->parentWidget(), social_group);
        const QRect header_rect = nav_rect(social_header_label->parentWidget());
        EXPECT_FALSE(header_rect.intersects(nav_rect(button)))
            << text.toStdString();
    }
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
    static void quit(falcon::desktop::MainWindow& window) { window.on_tray_quit_clicked(); }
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
    QTimer::singleShot(3000, [&]() {
        done = true;
        poll.stop();
    });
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
        QStringLiteral("跨设备"), QStringLiteral("NAS 与路由"),
        QStringLiteral("NAS Web 管理"), QStringLiteral("账号"),
        QStringLiteral("好友"), QStringLiteral("隔空传送"),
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
    EXPECT_EQ(nav_button(*sidebar, QStringLiteral("账号")), nullptr);
    MainWindowTestPeer::quit(window);
}

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QApplication app(argc, argv);
    // 与生产 main() 同身份（QSettings 落在隔离的 XDG_CONFIG_HOME 内）
    QApplication::setOrganizationName(QStringLiteral("FalconTeam"));
    QApplication::setApplicationName(QStringLiteral("Falcon"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
