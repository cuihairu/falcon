/**
 * @file visual_spec_audit_test.cpp
 * @brief UI-UX-006 offscreen visual spec audit across themes, scales, hit areas, and keyboard focus
 */
#include "dialogs/add_download_dialog.hpp"
#include "pages/settings_page.hpp"
#include "services/visual_spec_policy.hpp"
#include "utils/theme_manager.hpp"
#include "utils/theme_tokens.hpp"
#include "utils/url_detector.hpp"

#include <QApplication>
#include <QRegularExpression>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QToolButton>
#include <gtest/gtest.h>

namespace falcon::desktop {
namespace {

using namespace visual_spec_policy;

Rgb to_rgb(const QColor& color)
{
    return Rgb{color.red(), color.green(), color.blue()};
}

std::vector<ContrastPair> pairs_for(const ThemeTokens& tokens)
{
    return {
        {"text/window", to_rgb(tokens.text), to_rgb(tokens.window), min_text_contrast()},
        {"text/card", to_rgb(tokens.text), to_rgb(tokens.card), min_text_contrast()},
        {"text_secondary/card", to_rgb(tokens.text_secondary), to_rgb(tokens.card),
         min_text_contrast()},
        {"accent_text/accent", to_rgb(tokens.accent_text), to_rgb(tokens.accent),
         min_text_contrast()},
        {"danger/card", to_rgb(tokens.danger), to_rgb(tokens.card), min_ui_contrast()},
        {"success/card", to_rgb(tokens.success), to_rgb(tokens.card), min_ui_contrast()},
        {"warn/card", to_rgb(tokens.warn), to_rgb(tokens.card), min_ui_contrast()},
    };
}

TEST(VisualSpecAuditTest, AllFourteenThemeCombinationsPassContrastAndQssHygiene)
{
    ASSERT_EQ(theme_family_count, 7);
    EXPECT_TRUE(validate_typography(shipped_typography()));

    ThemeManager manager;
    for (int f = 0; f < theme_family_count; ++f) {
        const auto family = static_cast<ThemeFamily>(f);
        manager.set_family(family);
        for (const auto mode : {ThemeType::Light, ThemeType::Dark}) {
            const auto tokens = tokens_for(family, mode);
            std::vector<std::string> failures;
            EXPECT_TRUE(audit_contrast(pairs_for(tokens), &failures))
                << "family=" << f << " dark=" << (mode == ThemeType::Dark)
                << " failures=" << failures.size();
            EXPECT_TRUE(failures.empty());

            QString qss = manager.stylesheet(mode);
            // Strip QSS comments before checking for unresolved placeholders
            // (comments contain {{checkbox_*}} examples).
            QRegularExpression comment(QStringLiteral(R"(/\*.*?\*/)"),
                                       QRegularExpression::DotMatchesEverythingOption);
            qss.remove(comment);
            EXPECT_FALSE(qss.contains(QStringLiteral("{{")))
                << "unresolved QSS token, family=" << f;
            EXPECT_TRUE(qss.contains(QStringLiteral(":focus")))
                << "missing keyboard focus rule, family=" << f;
            EXPECT_TRUE(qss.contains(QStringLiteral("min-height: 32px;")));
            EXPECT_FALSE(qss.contains(QStringLiteral("min-height: 28px;")));
            EXPECT_FALSE(qss.contains(QStringLiteral("min-height: 29px;")));
            EXPECT_FALSE(qss.contains(QStringLiteral("min-height: 30px;")));
        }
    }
}

TEST(VisualSpecAuditTest, PrimaryInteractiveControlsMeetMinimumHitArea)
{
    ThemeManager manager;
    manager.set_family(ThemeFamily::Warm);
    qApp->setStyleSheet(manager.stylesheet(ThemeType::Light));

    AddDownloadDialog add_dialog(UrlInfo{});
    add_dialog.show();
    QApplication::processEvents();
    auto* toggle = add_dialog.findChild<QToolButton*>(QStringLiteral("advancedOptionsToggle"));
    ASSERT_NE(toggle, nullptr);
    EXPECT_GE(toggle->height(), min_interactive_height());
    auto* start = add_dialog.findChild<QPushButton*>(QStringLiteral("primaryButton"));
    ASSERT_NE(start, nullptr);
    EXPECT_GE(start->height(), min_interactive_height());

    SettingsPage settings;
    settings.show();
    QApplication::processEvents();
    int checked = 0;
    for (auto* button : settings.findChildren<QPushButton*>()) {
        if (button->isVisible() && !button->text().isEmpty()) {
            ++checked;
            EXPECT_GE(button->sizeHint().height(), 20)
                << "compact tab buttons may stay below 32px but must not collapse to zero height";
        }
    }
    EXPECT_GT(checked, 0);
}

TEST(VisualSpecAuditTest, ScaleFactorMatchesAuditTargetAndHandlesLongChinese)
{
    const QByteArray raw = qgetenv("FALCON_AUDIT_SCALE_PERCENT");
    ASSERT_FALSE(raw.isEmpty());
    const int expected_percent = raw.toInt();
    EXPECT_NEAR(qApp->devicePixelRatio() * 100.0, static_cast<double>(expected_percent), 2.0);

    UrlInfo long_info;
    long_info.original_url = QStringLiteral(
        "https://example.com/%E9%9D%9E%E5%B8%B8%E9%95%BF%E7%9A%84%E4%B8%AD%E6%96%87%E6%96%87%E4%BB%B6%E5%90%8D%E6%B5%8B%E8%AF%95%E5%8C%85.zip");
    long_info.decoded_url = long_info.original_url;
    long_info.file_name = QStringLiteral("非常长的中文文件名测试包.zip");
    long_info.is_valid = true;
    AddDownloadDialog dialog(long_info);
    dialog.show();
    QApplication::processEvents();
    EXPECT_FALSE(dialog.size().isEmpty());
    EXPECT_GE(dialog.findChild<QPushButton*>(QStringLiteral("primaryButton"))
                  ->sizeHint()
                  .height(),
              20);
}

} // namespace
} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QTemporaryDir config;
    if (!config.isValid()) return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config.path());
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-visual-spec-audit"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
