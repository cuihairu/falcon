/**
 * @file settings_navigation_page_test.cpp
 * @brief UI-UX-004 Qt integration: six-group navigation, software update /
 *        about split, network & MCP shortcuts, and draft preservation.
 */
#include "pages/settings_page.hpp"
#include "services/about_version_policy.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QGroupBox>
#include <QGuiApplication>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTimer>

namespace {

QPushButton* category_button(falcon::desktop::SettingsPage& page, const QString& title)
{
    for (auto* button : page.findChildren<QPushButton*>("settingsCategory")) {
        if (button->text() == title) return button;
    }
    return nullptr;
}

} // namespace

TEST(SettingsNavigationPageTest, SixGroupsAndSixteenEntriesWithSplitCards)
{
    falcon::desktop::SettingsPage page;
    EXPECT_EQ(page.setting_groups().size(), 6);
    EXPECT_EQ(page.setting_entries().size(), 16);
    EXPECT_EQ(page.findChildren<QPushButton*>("settingsCategory").size(), 16);
    EXPECT_EQ(page.findChildren<QLabel*>("settingsGroupLabel").size(), 6);
    EXPECT_NE(page.findChild<QGroupBox*>("softwareUpdateSection"), nullptr);
    EXPECT_NE(page.findChild<QGroupBox*>("aboutSection"), nullptr);
    EXPECT_NE(category_button(page, QStringLiteral("软件更新")), nullptr);
    EXPECT_NE(category_button(page, QStringLiteral("关于 Falcon")), nullptr);
    EXPECT_EQ(category_button(page, QStringLiteral("关于与更新")), nullptr);
}

TEST(SettingsNavigationPageTest, DirectNavigationAndSearchOpenOnlyMatchingCard)
{
    falcon::desktop::SettingsPage page;
    page.show();
    auto* search = page.findChild<QLineEdit*>("downloadFilter");
    ASSERT_NE(search, nullptr);
    auto* update = page.findChild<QGroupBox*>("softwareUpdateSection");
    auto* about = page.findChild<QGroupBox*>("aboutSection");
    auto* mcp = page.findChild<QGroupBox*>("aiMcpSection");
    ASSERT_NE(update, nullptr);
    ASSERT_NE(about, nullptr);
    ASSERT_NE(mcp, nullptr);

    EXPECT_TRUE(page.navigate_to_setting(QStringLiteral("软件更新")));
    EXPECT_TRUE(update->isVisible());
    EXPECT_FALSE(about->isVisible());
    EXPECT_TRUE(category_button(page, QStringLiteral("软件更新"))->isChecked());

    EXPECT_TRUE(page.navigate_to_setting(QStringLiteral("关于 Falcon")));
    EXPECT_TRUE(about->isVisible());
    EXPECT_FALSE(update->isVisible());
    EXPECT_TRUE(category_button(page, QStringLiteral("关于 Falcon"))->isChecked());

    search->setText(QStringLiteral("更新渠道"));
    EXPECT_TRUE(update->isVisible());
    EXPECT_FALSE(about->isVisible());
    EXPECT_FALSE(mcp->isVisible());

    search->setText(QStringLiteral("代理认证"));
    EXPECT_FALSE(update->isVisible());
    EXPECT_FALSE(about->isVisible());
    int visible_cards = 0;
    for (auto* card : page.findChildren<QGroupBox*>()) visible_cards += card->isVisible() ? 1 : 0;
    EXPECT_EQ(visible_cards, 1);
}

TEST(SettingsNavigationPageTest, AutoCheckOffDisablesIntervalButKeepsManualCheck)
{
    falcon::desktop::SettingsPage page;
    auto* interval = page.findChild<QComboBox*>("updateInterval");
    auto* result = page.findChild<QLabel*>("updateResult");
    auto* check_button = page.findChild<QPushButton*>("checkForUpdates");
    if (!check_button) {
        for (auto* button : page.findChildren<QPushButton*>("toolButton")) {
            if (button->text() == QStringLiteral("检查更新")) check_button = button;
        }
    }
    ASSERT_NE(interval, nullptr);
    ASSERT_NE(result, nullptr);
    ASSERT_NE(check_button, nullptr);

    EXPECT_TRUE(interval->isEnabled());
    page.set_check_updates_on_startup_enabled(false);
    EXPECT_FALSE(interval->isEnabled());
    EXPECT_TRUE(check_button->isEnabled());

    page.set_check_updates_on_startup_enabled(true);
    EXPECT_TRUE(interval->isEnabled());

    result->setText(QStringLiteral("发现新版本 9.9.9"));
    page.set_update_channel(1);
    EXPECT_EQ(result->text(), QStringLiteral("尚未检查更新。"));
}

TEST(SettingsNavigationPageTest, AboutCardShowsRealVersionsAndCopyGuard)
{
    falcon::desktop::SettingsPage page;
    const auto text = page.about_version_text();
    EXPECT_TRUE(falcon::desktop::about_version_policy::is_safe_version_text(text.toStdString()));
    EXPECT_NE(text.indexOf(QStringLiteral("Qt 编译版本:")), -1);
    EXPECT_NE(text.indexOf(QStringLiteral("Qt 运行库版本:")), -1);
    EXPECT_NE(text.indexOf(QStringLiteral("构建提交:")), -1);
    EXPECT_NE(text.indexOf(QStringLiteral("时区:")), -1);
    EXPECT_NE(text.indexOf(QStringLiteral("Apache License 2.0")), -1);
    EXPECT_EQ(text.indexOf(QStringLiteral("2026-12-30 12:00")), -1) << "不得写死示例时间";

    EXPECT_TRUE(page.copy_about_version_info());
    EXPECT_EQ(QGuiApplication::clipboard()->text(), text);
    auto* feedback = page.findChild<QLabel*>("aboutCopyFeedback");
    ASSERT_NE(feedback, nullptr);
    EXPECT_TRUE(feedback->text().contains(QStringLiteral("已复制")));
}

TEST(SettingsNavigationPageTest, McpShortcutsAndTemplateBadgeKeepCopyClean)
{
    falcon::desktop::SettingsPage page;
    page.show();
    page.set_daemon_mode_enabled(false);
    page.set_daemon_rpc_secret(QStringLiteral("real-secret-123"));

    auto* goto_network = page.findChild<QPushButton*>("mcpGoNetwork");
    auto* back_mcp = page.findChild<QPushButton*>("networkGoAiMcp");
    auto* badge = page.findChild<QLabel*>("mcpTemplateBadge");
    auto* preview = page.findChild<QTextEdit*>("mcpConfigPreview");
    ASSERT_NE(goto_network, nullptr);
    ASSERT_NE(back_mcp, nullptr);
    ASSERT_NE(badge, nullptr);
    ASSERT_NE(preview, nullptr);

    ASSERT_TRUE(page.navigate_to_setting(QStringLiteral("AI 与 MCP")));
    EXPECT_TRUE(goto_network->isVisible());
    EXPECT_TRUE(badge->text().contains(QStringLiteral("模板")));
    EXPECT_TRUE(preview->toPlainText().contains(QStringLiteral("<你的 RPC 密钥>")));

    goto_network->click();
    EXPECT_TRUE(category_button(page, QStringLiteral("网络连接"))->isChecked());
    EXPECT_TRUE(back_mcp->isVisible());
    back_mcp->click();
    EXPECT_TRUE(category_button(page, QStringLiteral("AI 与 MCP"))->isChecked());

    QPushButton* config_copy = nullptr;
    for (auto* button : page.findChild<QGroupBox*>("aiMcpSection")->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("复制配置")) config_copy = button;
    }
    ASSERT_NE(config_copy, nullptr);
    config_copy->click();
    const auto copied = QGuiApplication::clipboard()->text();
    EXPECT_TRUE(copied.contains(QStringLiteral("<你的 RPC 密钥>")));
    EXPECT_FALSE(copied.contains(QStringLiteral("real-secret-123")));
    EXPECT_FALSE(copied.contains(QStringLiteral("1|")));
    EXPECT_EQ(copied, preview->toPlainText());
}

TEST(SettingsNavigationPageTest, SwitchingEntriesKeepsNetworkAndUpdateDrafts)
{
    falcon::desktop::SettingsPage page;
    ASSERT_TRUE(page.navigate_to_setting(QStringLiteral("网络连接")));
    auto* host = page.findChild<QLineEdit*>();
    for (auto* edit : page.findChildren<QLineEdit*>()) {
        if (edit->accessibleName() == QStringLiteral("代理主机")) host = edit;
    }
    ASSERT_NE(host, nullptr);
    for (auto* button : page.findChildren<QPushButton*>("viewSegmentButton")) {
        if (button->text() == QStringLiteral("手动配置")) button->click();
    }
    host->setText(QStringLiteral("proxy.example.test"));
    EXPECT_TRUE(host->isEnabled());

    ASSERT_TRUE(page.navigate_to_setting(QStringLiteral("AI 与 MCP")));
    ASSERT_TRUE(page.navigate_to_setting(QStringLiteral("网络连接")));
    EXPECT_EQ(host->text(), QStringLiteral("proxy.example.test"));
    EXPECT_TRUE(host->isEnabled());

    ASSERT_TRUE(page.navigate_to_setting(QStringLiteral("软件更新")));
    page.set_update_channel(1);
    page.set_update_interval_days(3);
    ASSERT_TRUE(page.navigate_to_setting(QStringLiteral("关于 Falcon")));
    ASSERT_TRUE(page.navigate_to_setting(QStringLiteral("软件更新")));
    EXPECT_EQ(page.get_update_channel(), 1);
    EXPECT_EQ(page.get_update_interval_days(), 3);
}

TEST(SettingsNavigationPageTest, AboutCardRendersStructuredVersionAndLicenseRows) {
    falcon::desktop::SettingsPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();
    ASSERT_TRUE(page.navigate_to_setting(QStringLiteral("关于 Falcon")));
    QApplication::processEvents();

    auto* about = page.findChild<QGroupBox*>("aboutSection");
    ASSERT_NE(about, nullptr);
    EXPECT_NE(about->findChild<QLabel*>("aboutBrandLogo"), nullptr);
    EXPECT_NE(about->findChild<QLabel*>("aboutBrandTitle"), nullptr);
    EXPECT_NE(about->findChild<QLabel*>("aboutLicensesTitle"), nullptr);
    EXPECT_NE(about->findChild<QLabel*>("aboutNoticesLink"), nullptr);
    EXPECT_EQ(about->findChildren<QLabel*>("aboutVersionKey").size(), 7);
    EXPECT_EQ(about->findChildren<QLabel*>("aboutVersionValue").size(), 7);
    EXPECT_EQ(about->findChildren<QLabel*>("aboutLicenseName").size(), 4);
    EXPECT_EQ(about->findChildren<QLabel*>("aboutLicenseText").size(), 4);

    const auto keys = about->findChildren<QLabel*>("aboutVersionKey");
    const auto values = about->findChildren<QLabel*>("aboutVersionValue");
    QStringList key_texts;
    QString value_by_key;
    for (int i = 0; i < keys.size(); ++i) {
        key_texts << keys[i]->text();
        if (keys[i]->text().contains(QStringLiteral("构建提交"))) {
            value_by_key = values[i]->text();
        }
        if (keys[i]->text().contains(QStringLiteral("编译日期"))) {
            EXPECT_TRUE(QRegularExpression(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}$"))
                            .match(values[i]->text()).hasMatch())
                << values[i]->text().toStdString();
        }
    }
    EXPECT_TRUE(key_texts.contains(QStringLiteral("构建提交")));
    EXPECT_TRUE(key_texts.contains(QStringLiteral("Qt 编译版本")));
    EXPECT_TRUE(key_texts.contains(QStringLiteral("Qt 运行库版本")));
    EXPECT_FALSE(value_by_key.isEmpty());
    EXPECT_NE(value_by_key, QStringLiteral("未知"));
}

TEST(SettingsNavigationPageTest, NarrowWindowRailScrollsAndKeepsSelectedEntryVisible)
{
    falcon::desktop::SettingsPage page;
    page.resize(960, 520);
    page.show();
    QApplication::processEvents();

    auto* nav_scroll = page.findChild<QScrollArea*>("settingsNavScroll");
    ASSERT_NE(nav_scroll, nullptr);
    EXPECT_GT(nav_scroll->verticalScrollBar()->maximum(), 0);
    const auto fully_visible = [&](QWidget* widget) {
        const QPoint top_left =
            nav_scroll->viewport()->mapFromGlobal(widget->mapToGlobal(QPoint(0, 0)));
        return nav_scroll->viewport()->rect().contains(QRect(top_left, widget->size()));
    };

    auto* about = category_button(page, QStringLiteral("关于 Falcon"));
    ASSERT_NE(about, nullptr);
    EXPECT_FALSE(fully_visible(about));

    ASSERT_TRUE(page.navigate_to_setting(QStringLiteral("关于 Falcon")));
    QApplication::processEvents();
    EXPECT_TRUE(about->isChecked());
    EXPECT_TRUE(fully_visible(about)) << "selected entry must be fully visible after navigation";

    const auto buttons = page.findChildren<QPushButton*>("settingsCategory");
    ASSERT_EQ(buttons.size(), 16);
    for (auto* button : buttons) {
        nav_scroll->ensureWidgetVisible(button);
        QApplication::processEvents();
        EXPECT_TRUE(fully_visible(button)) << button->text().toStdString();
        button->click();
        EXPECT_TRUE(button->isChecked());
    }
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
    QCoreApplication::setApplicationVersion(QStringLiteral("0.1.0-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
