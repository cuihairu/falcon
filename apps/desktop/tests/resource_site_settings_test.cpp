/**
 * @file resource_site_settings_test.cpp
 * @brief UI-UX-002 settings & discovery resource site state synchronization tests
 *
 * 隔离：XDG_CONFIG_HOME / APPDATA 指向临时目录，不触碰真实 engines.json。
 */

#include "pages/discovery_page.hpp"
#include "pages/settings_page.hpp"
#include "services/resource_site_policy.hpp"
#include "services/search_engine_catalog.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QToolButton>
#include <QTimer>
#include <QTemporaryDir>
#include <QStandardPaths>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace falcon::desktop {
namespace {

namespace fs = std::filesystem;

fs::path engines_path()
{
    return fs::path(qgetenv("XDG_CONFIG_HOME").constData()) / "falcon" /
           "engines.json";
}

void write_engines(const std::string& body)
{
    const auto path = engines_path();
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::trunc);
    out << body;
}

constexpr const char* kTwoEngines = R"({
  "schema_version": 1,
  "global_settings": {"parallel_requests": 3, "timeout_seconds": 30},
  "search_engines": [
    {
      "name": "alpha",
      "base_url": "https://alpha.example.invalid",
      "search_path": "/search",
      "response_format": "html",
      "enabled": true,
      "weight": 1.0,
      "selectors": {"title": "a.title", "url": "a.link"},
      "params": {"q": "{keyword}"}
    },
    {
      "name": "beta",
      "base_url": "https://beta.example.invalid",
      "search_path": "/s",
      "response_format": "json",
      "enabled": false,
      "weight": 0.8,
      "selectors": {"title": ".name"},
      "params": {"q": "{keyword}"}
    }
  ]
})";

QPushButton* find_button(QWidget* root, const QString& object_name)
{
    return root->findChild<QPushButton*>(object_name);
}

QCheckBox* find_toggle(QWidget* root, const QString& accessible_name)
{
    for (auto* box : root->findChildren<QCheckBox*>()) {
        if (box->accessibleName() == accessible_name) return box;
    }
    return nullptr;
}

TEST(ResourceSiteSettingsTest, SummaryAndToggleAutoSavePreserveCustomRules) {
    write_engines(kTwoEngines);
    SettingsPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();

    auto* summary = page.findChild<QLabel*>("resourceSiteSummary");
    ASSERT_NE(summary, nullptr);
    EXPECT_TRUE(summary->text().contains(QStringLiteral("已启用 1 / 2")));
    auto* feedback = page.findChild<QLabel*>("resourceSiteFeedback");
    ASSERT_NE(feedback, nullptr);
    EXPECT_TRUE(feedback->text().isEmpty());

    auto* beta = find_toggle(&page, QStringLiteral("启用 beta"));
    ASSERT_NE(beta, nullptr);
    EXPECT_FALSE(beta->isChecked());
    beta->click();
    QApplication::processEvents();
    EXPECT_TRUE(beta->isChecked());
    EXPECT_TRUE(feedback->text().contains(QStringLiteral("自动保存")));
    EXPECT_TRUE(summary->text().contains(QStringLiteral("已启用 2 / 2")));

    SearchEngineCatalog catalog;
    ASSERT_TRUE(catalog.load());
    std::size_t enabled = 0u;
    for (const auto& engine : catalog.engines()) {
        if (engine.enabled) ++enabled;
        if (engine.name == "beta") {
            EXPECT_EQ(engine.selectors.at("title"), ".name");
            EXPECT_EQ(engine.weight, 0.8);
        }
    }
    EXPECT_EQ(enabled, 2u);
}

TEST(ResourceSiteSettingsTest, ToggleWriteFailureRollsBackAndAllowsRetry) {
    write_engines(kTwoEngines);
    const auto tmp_dir = engines_path().string() + ".tmp";
    std::error_code ec;
    fs::create_directories(tmp_dir, ec);  // 阻断 atomic_write 的临时文件

    SettingsPage page;
    page.show();
    QApplication::processEvents();
    auto* beta = find_toggle(&page, QStringLiteral("启用 beta"));
    ASSERT_NE(beta, nullptr);
    auto* feedback = page.findChild<QLabel*>("resourceSiteFeedback");
    auto* retry = find_button(&page, "resourceSiteRetry");
    ASSERT_NE(feedback, nullptr);
    ASSERT_NE(retry, nullptr);

    beta->click();
    QApplication::processEvents();
    EXPECT_FALSE(beta->isChecked());  // 回滚
    EXPECT_TRUE(feedback->text().contains(QStringLiteral("已恢复")));
    EXPECT_FALSE(retry->isHidden());
    SearchEngineCatalog catalog;
    ASSERT_TRUE(catalog.load());
    for (const auto& engine : catalog.engines()) {
        if (engine.name == "beta") EXPECT_FALSE(engine.enabled);
    }

    fs::remove_all(tmp_dir, ec);
    retry->click();
    QApplication::processEvents();
    EXPECT_TRUE(beta->isChecked());
    EXPECT_TRUE(retry->isHidden());
    SearchEngineCatalog verified;
    ASSERT_TRUE(verified.load());
    for (const auto& engine : verified.engines()) {
        if (engine.name == "beta") EXPECT_TRUE(engine.enabled);
    }
}

TEST(ResourceSiteSettingsTest, ReadFailurePreservesFileAndShowsRetry) {
    const std::string broken = R"({"schema_version": 1, "search_engines": [})";
    write_engines(broken);
    SettingsPage page;
    page.show();
    QApplication::processEvents();

    auto* error = page.findChild<QLabel*>("resourceSiteReadError");
    ASSERT_NE(error, nullptr);
    EXPECT_TRUE(error->text().contains(QStringLiteral("不会覆盖原文件")));
    auto* retry = find_button(&page, "resourceSiteRetry");
    ASSERT_NE(retry, nullptr);
    EXPECT_FALSE(retry->isHidden());
    auto* add = find_button(&page, "addSearchEngineButton");
    ASSERT_NE(add, nullptr);
    EXPECT_FALSE(add->isEnabled());
    std::ifstream in(engines_path());
    std::ostringstream content;
    content << in.rdbuf();
    EXPECT_EQ(content.str(), broken);
}

TEST(ResourceSiteSettingsTest, CandidateDisplaysPurposeDestinationAndConsent) {
    write_engines(kTwoEngines);
    SettingsPage page;
    page.show();
    QApplication::processEvents();
    resource_site_policy::CandidateSite candidate{
        "demo-template", "https://demo.example.invalid", "/search",
        "仅用于搜索演示", "demo.example.invalid"};
    page.set_candidate_sites({candidate});

    auto* advanced = page.findChild<QToolButton*>("resourceSiteAdvancedToggle");
    ASSERT_NE(advanced, nullptr);
    advanced->click();
    QApplication::processEvents();
    // candidateSiteRow 是 QWidget；用对象名定位候选行内的说明标签
    QLabel* candidate_label = nullptr;
    for (auto* row : page.findChildren<QWidget*>("candidateSiteRow")) {
        candidate_label = row->findChild<QLabel*>();
        if (candidate_label) break;
    }
    ASSERT_NE(candidate_label, nullptr);
    EXPECT_TRUE(candidate_label->text().contains(QStringLiteral("仅用于搜索演示")));
    EXPECT_TRUE(candidate_label->text().contains(QStringLiteral("demo.example.invalid")));
    EXPECT_TRUE(candidate_label->toolTip().contains(QStringLiteral("不会自动联网")));
    auto* add = find_button(&page, "candidateSiteAddButton");
    ASSERT_NE(add, nullptr);

    QTimer::singleShot(0, []() {
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (auto* dialog = qobject_cast<QMessageBox*>(widget)) {
                dialog->button(QMessageBox::Yes)->click();
                return;
            }
        }
    });
    add->click();
    QApplication::processEvents();
    SearchEngineCatalog catalog;
    ASSERT_TRUE(catalog.load());
    bool found = false;
    for (const auto& engine : catalog.engines()) {
        if (engine.name == "demo-template") {
            found = true;
            EXPECT_FALSE(engine.enabled);
            EXPECT_EQ(engine.base_url, "https://demo.example.invalid");
        }
    }
    EXPECT_TRUE(found);
    auto* feedback = page.findChild<QLabel*>("resourceSiteFeedback");
    EXPECT_TRUE(feedback->text().contains(QStringLiteral("保持关闭")));
}

TEST(ResourceSiteSettingsTest, DiscoveryReturnSyncsSummaryAndKeepsKeyword) {
    write_engines(kTwoEngines);
    DiscoveryPage page;
    page.resize(1120, 720);
    page.show();
    QApplication::processEvents();
    auto* summary = page.findChild<QLabel*>("engineSummarySubtitle");
    ASSERT_NE(summary, nullptr);
    EXPECT_TRUE(summary->text().contains(QStringLiteral("1 个站点 · 搜索时并发请求")));
    auto* input = page.findChild<QLineEdit*>();
    ASSERT_NE(input, nullptr);
    input->setText(QStringLiteral("linux kernel"));
    auto* search_button = find_button(&page, "primaryButton");
    ASSERT_NE(search_button, nullptr);
    EXPECT_TRUE(search_button->isEnabled());

    // 模拟在设置页关闭最后一个启用站点后返回发现页
    ASSERT_TRUE(SearchEngineCatalog().set_enabled("alpha", false));
    page.hide();
    page.show();
    QApplication::processEvents();
    EXPECT_TRUE(summary->text().contains(QStringLiteral("已启用 0 个")));
    auto* empty = page.findChild<QLabel*>("engineEmptyState");
    ASSERT_NE(empty, nullptr);
    EXPECT_TRUE(empty->text().contains(QStringLiteral("管理并启用")));
    EXPECT_FALSE(search_button->isEnabled());
    EXPECT_EQ(input->text(), QStringLiteral("linux kernel"));
}

} // namespace
} // namespace falcon::desktop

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
    QStandardPaths::setTestModeEnabled(true);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
