/**
 * @file theme_manager_test.cpp
 * @brief ThemeManager family-switch regression tests
 *
 * Pins the full set_family() contract (todo UI layer): QSS / QPalette / icon tokens
 * (checkbox family variants) / floating speed window change consistently with the family +
 * stylesheet cache invalidation + family_changed signal semantics (only on real change, orthogonal to theme_changed).
 *
 * All asserted colors come from tokens_for() in theme_tokens.hpp (single source of truth for family x theme),
 * never hardcoded hex - the tests follow token changes and only pin that families are mutually exclusive.
 *
 * Custom main (QApplication level, no gtest_main); same as clipboard tests:
 * falls back to offscreen when no display is available (QPalette/QStyle/QSS rendering all work).
 */

#include "utils/icon_utils.hpp"
#include "utils/combo_popup_style.hpp"
#include "utils/theme_manager.hpp"
#include "utils/theme_tokens.hpp"
#include "utils/elevation.hpp"
#include "utils/status_style.hpp"
#include "widgets/proto_widgets.hpp"
#include "widgets/speed_float_widget.hpp"
#include "widgets/tray_menu.hpp"
#include "widgets/status_bar.hpp"
#include "utils/ui_fonts.hpp"
#include <QWindow>
#include <QScreen>

#include <QApplication>
#include <QComboBox>
#include <QMenu>
#include <QEnterEvent>
#include <QCursor>
#include <QEventLoop>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QProgressBar>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QPainter>
#include <QFont>
#include <QFontMetrics>
#include <QPalette>
#include <QPushButton>
#include <QRegularExpression>
#include <QProxyStyle>
#include <QStyle>
#ifdef Q_OS_WIN
#include <windows.h>
#endif
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVariant>
#include <gtest/gtest.h>

#include <memory>

#include <QString>

namespace falcon::desktop {
namespace {

const ThemeFamily kAllFamilies[] = {ThemeFamily::Warm, ThemeFamily::Cold,
                                    ThemeFamily::Graphite};

QString family_key(ThemeFamily family)
{
    return family == ThemeFamily::Warm   ? QStringLiteral("warm")
           : family == ThemeFamily::Cold ? QStringLiteral("cold")
                                        : QStringLiteral("graphite");
}

TEST(SpeedFloatWidgetTest, CapsuleAndDetailHaveIndependentSurfacesAndSizes)
{
    SpeedFloatWidget widget;
    auto* compact = widget.findChild<QToolButton*>("floatCompactButton");
    auto* collapse = widget.findChild<QToolButton*>("floatCollapseButton");
    auto* card = widget.findChild<QFrame*>("speedFloatCard");
    auto* down = widget.findChild<QLabel*>("floatDownload");
    auto* up = widget.findChild<QLabel*>("floatUpload");
    auto* progress = widget.findChild<QProgressBar*>("floatProgressBar");
    auto* open = widget.findChild<QPushButton*>("floatOpenMainButton");
    ASSERT_TRUE(compact && collapse && card && down && up && progress && open);
    EXPECT_EQ(compact->parentWidget(), &widget);
    EXPECT_EQ(card->parentWidget(), &widget);
    SpeedFloatWidget::Stats stats;
    stats.download_speed = 3880000;
    stats.upload_speed = 1258291;
    stats.active_tasks = 4;
    stats.overall_progress = 0.57;
    widget.update_stats(stats);
    widget.move(30, 30);
    widget.show();
    qApp->processEvents();
    EXPECT_TRUE(widget.is_compact());
    EXPECT_TRUE(compact->isVisible());
    EXPECT_FALSE(card->isVisible());
    EXPECT_FALSE(progress->isVisible());
    EXPECT_EQ(compact->height(), 52);
    EXPECT_LT(compact->width(), 160);
    EXPECT_TRUE(compact->accessibleName().contains("3.7 MB/s"));
    const auto capsule = widget.size();
    const auto start = widget.pos();
    compact->click();
    const QPoint speed(compact->width() - 20, compact->height() / 2);
    for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, speed, compact->mapToGlobal(speed), Qt::LeftButton,
                          type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                          Qt::NoModifier);
        QApplication::sendEvent(compact, &event);
    }
    qApp->processEvents();
    EXPECT_FALSE(widget.is_compact());
    EXPECT_FALSE(compact->isVisible());
    EXPECT_TRUE(card->isVisible());
    EXPECT_EQ(card->width(), 240);
    EXPECT_GT(widget.width(), capsule.width());
    EXPECT_GT(widget.height(), capsule.height());
    EXPECT_TRUE(down->text().contains("3.7 MB/s"));
    EXPECT_TRUE(up->text().contains("1.2 MB/s"));
    EXPECT_TRUE(open->text().contains("4"));
    EXPECT_TRUE(progress->isVisible());
    EXPECT_EQ(progress->value(), 57);
    widget.set_show_total_progress(false);
    widget.set_show_active_tasks(false);
    EXPECT_FALSE(progress->isVisible());
    EXPECT_FALSE(open->text().contains("4"));
    bool opened = false;
    QObject::connect(&widget, &SpeedFloatWidget::open_main_requested, [&] { opened = true; });
    open->click();
    EXPECT_TRUE(opened);
    collapse->click();
    qApp->processEvents();
    EXPECT_TRUE(widget.is_compact());
    EXPECT_EQ(widget.size(), capsule);
    EXPECT_EQ(widget.pos(), start);
    widget.set_show_total_progress(true);
    widget.set_show_active_tasks(true);
    for (const auto preset : {SpeedFloatWidget::SizePreset::Small,
                              SpeedFloatWidget::SizePreset::Medium,
                              SpeedFloatWidget::SizePreset::Large}) {
        widget.set_size_preset(preset);
        const auto size = widget.size();
        for (int i = 0; i < 5; ++i) {
            widget.setCompact(false);
            ASSERT_TRUE(QMetaObject::invokeMethod(widget.windowHandle(), "screenChanged",
                        Qt::DirectConnection, Q_ARG(QScreen*, widget.screen())));
            widget.update_stats(stats);
            widget.setCompact(true);
            qApp->processEvents();
            EXPECT_EQ(widget.size(), size);
            EXPECT_FALSE(card->isVisible());
        }
    }
}

// UIP-033: detail form pops the same hover detail; rows carry percent and a
// total row.
TEST(SpeedFloatWidgetTest, HoverDetailShowsPercentAndTotalRowInDetailForm)
{
    falcon::desktop::SpeedFloatWidget widget;
    widget.set_hover_detail_enabled(true);
    widget.setCompact(false);
    falcon::desktop::SpeedFloatWidget::TaskDetail first;
    first.file_name = QStringLiteral("ubuntu-24.04.iso");
    first.progress = 0.57;
    first.speed = 11200000;
    falcon::desktop::SpeedFloatWidget::TaskDetail second;
    second.file_name = QStringLiteral("movie.mkv");
    second.progress = 0.30;
    second.speed = 3000000;
    widget.update_task_list({first, second});
    widget.move(40, 40);
    widget.show();
    QApplication::processEvents();

    QEnterEvent enter(QPointF(5, 5), QPointF(5, 5), QPointF(45, 45));
    QApplication::sendEvent(&widget, &enter);
    QApplication::processEvents();

    QWidget* popup = nullptr;
    for (auto* candidate : QApplication::topLevelWidgets()) {
        if (candidate->objectName() == QStringLiteral("speedFloatHoverPopup"))
            popup = candidate;
    }
    ASSERT_NE(popup, nullptr) << "详情态也应弹出悬停明细";
    EXPECT_TRUE(popup->isVisible());
    const auto right_labels = popup->findChildren<QLabel*>(QStringLiteral("floatUpload"));
    ASSERT_EQ(right_labels.size(), 2);
    EXPECT_TRUE(right_labels.at(0)->text().startsWith(QStringLiteral("57% · ")))
        << right_labels.at(0)->text().toStdString();
    EXPECT_TRUE(right_labels.at(0)->text().endsWith(QStringLiteral("MB/s")))
        << right_labels.at(0)->text().toStdString();
    auto* total = popup->findChild<QLabel*>(QStringLiteral("floatHoverTotal"));
    ASSERT_NE(total, nullptr);
    EXPECT_TRUE(total->text().contains(QStringLiteral("合计"))) << total->text().toStdString();
    EXPECT_TRUE(total->text().contains(QStringLiteral("2 个下载中任务")))
        << total->text().toStdString();
}

TEST(SpeedFloatWidgetTest, DraggingCapsuleNeverExpandsIt)
{
    SpeedFloatWidget widget;
    widget.move(50, 50);
    widget.show();
    qApp->processEvents();
    auto* button = widget.findChild<QToolButton*>("floatCompactButton");
    ASSERT_NE(button, nullptr);
    int saved = 0;
    QObject::connect(&widget, &SpeedFloatWidget::position_changed, [&](const QPoint&) { ++saved; });
    const auto start = button->mapToGlobal(button->rect().center());
    const auto send = [&](QEvent::Type type, const QPoint& global) {
        QMouseEvent event(type, button->mapFromGlobal(global), global,
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          Qt::NoModifier);
        QApplication::sendEvent(button, &event);
    };
    send(QEvent::MouseButtonPress, start);
    send(QEvent::MouseMove, start + QPoint(48, 45));
    send(QEvent::MouseButtonRelease, start + QPoint(48, 45));
    EXPECT_TRUE(widget.is_compact());
    EXPECT_EQ(saved, 1);
    send(QEvent::MouseButtonPress, start + QPoint(48, 45));
    send(QEvent::MouseButtonRelease, start + QPoint(48, 45));
    EXPECT_TRUE(button->isChecked());
    EXPECT_EQ(saved, 1);
}

class ThemeManagerTest : public ::testing::Test {
protected:
    void SetUp() override { manager_ = std::make_unique<ThemeManager>(); }

    void TearDown() override
    {
        // Clear the global stylesheet applied to qApp so it does not leak into other cases in this process
        manager_.reset();
        qApp->setStyleSheet(QString());
    }

    std::unique_ptr<ThemeManager> manager_;
};

// QSS follows the family: each family's light/dark stylesheet must contain its own
// window/accent tokens and checkbox icon variant, with no tokens from other families
// (mixed themes after Cold/Graphite switching are exactly the regression targeted here).
TEST_F(ThemeManagerTest, StylesheetFollowsFamily)
{
    for (const ThemeFamily family : kAllFamilies) {
        manager_->set_family(family);
        const QString light = manager_->stylesheet(ThemeType::Light);
        const QString dark = manager_->stylesheet(ThemeType::Dark);

        const ThemeTokens light_tokens = tokens_for(family, ThemeType::Light);
        const ThemeTokens dark_tokens = tokens_for(family, ThemeType::Dark);

        // All tokens of this family are present (QSS base + accent + icon variant path)
        EXPECT_TRUE(light.contains(light_tokens.window.name()))
            << "light QSS misses " << family_key(family).toStdString() << " window "
            << light_tokens.window.name().toStdString();
        EXPECT_TRUE(light.contains(light_tokens.accent.name()))
            << "light QSS misses " << family_key(family).toStdString() << " accent";
        EXPECT_TRUE(light.contains(QStringLiteral(":/icons/checkbox-checked-%1-light.svg")
                                       .arg(family_key(family))))
            << "light QSS misses " << family_key(family).toStdString() << " checkbox variant";
        EXPECT_TRUE(dark.contains(dark_tokens.window.name()))
            << "dark QSS misses " << family_key(family).toStdString() << " window "
            << dark_tokens.window.name().toStdString();
        EXPECT_TRUE(dark.contains(dark_tokens.accent.name()))
            << "dark QSS misses " << family_key(family).toStdString() << " accent";
        EXPECT_TRUE(dark.contains(QStringLiteral(":/icons/checkbox-checked-%1-dark.svg")
                                       .arg(family_key(family))))
            << "dark QSS misses " << family_key(family).toStdString() << " checkbox variant";

        // No tokens from other families may leak (templates verified free of those hex literals)
        for (const ThemeFamily other : kAllFamilies) {
            if (other == family) {
                continue;
            }
            EXPECT_FALSE(light.contains(tokens_for(other, ThemeType::Light).window.name()))
                << family_key(family).toStdString() << " light QSS leaks " << family_key(other).toStdString() << " window";
            EXPECT_FALSE(light.contains(tokens_for(other, ThemeType::Light).accent.name()))
                << family_key(family).toStdString() << " light QSS leaks " << family_key(other).toStdString() << " accent";
            EXPECT_FALSE(dark.contains(tokens_for(other, ThemeType::Dark).window.name()))
                << family_key(family).toStdString() << " dark QSS leaks " << family_key(other).toStdString() << " window";
            EXPECT_FALSE(dark.contains(tokens_for(other, ThemeType::Dark).accent.name()))
                << family_key(family).toStdString() << " dark QSS leaks " << family_key(other).toStdString() << " accent";
        }
    }
}

TEST_F(ThemeManagerTest, PrototypePaletteKeysAndResources)
{
    struct Sample { const char* key; const char* light; const char* dark; };
    const Sample added[] = {
        {"violet", "#6d38bd", "#c7a6ff"}, {"teal", "#006b76", "#52d9e5"},
        {"rose", "#ac205d", "#ff96be"}, {"amber", "#895500", "#ffca63"}
    };
    EXPECT_EQ(theme_family_count, 7);
    EXPECT_EQ(theme_family_from_key("unknown"), ThemeFamily::Warm);
    manager_->set_family(ThemeFamily::Warm);
    const auto proxy_depth = [](const QStyle* style) {
        int depth = 0;
        while (auto* proxy = dynamic_cast<const QProxyStyle*>(style)) {
            ++depth;
            style = proxy->baseStyle();
            if (depth > 16) break;
        }
        return depth;
    };
    for (const auto& sample : added) {
        const auto family = theme_family_from_key(QLatin1String(sample.key));
        EXPECT_STREQ(theme_family_keys[static_cast<int>(family)], sample.key);
        manager_->set_family(family);
        for (auto mode : {ThemeType::Light, ThemeType::Dark}) {
            manager_->set_theme(mode);
            const auto tokens = tokens_for(family, mode);
            const QString accent = QString::fromLatin1(
                mode == ThemeType::Light ? sample.light : sample.dark);
            EXPECT_EQ(tokens.accent.name(), accent);
            EXPECT_TRUE(qApp->styleSheet().contains(accent));
            EXPECT_EQ(qApp->palette().color(QPalette::Highlight).name(), accent);
            EXPECT_TRUE(QFile::exists(tokens.checkbox_checked));
            EXPECT_TRUE(QFile::exists(tokens.checkbox_unchecked));
            // The popup proxy is reinstalled between stylesheet layers on a
            // theme switch, but its Fusion identity must remain intact.
            const auto* popup_proxy = ComboPopupStyle::installed_instance();
            ASSERT_NE(popup_proxy, nullptr);
            EXPECT_EQ(popup_proxy->objectName(), QStringLiteral("fusion"));
            EXPECT_LE(proxy_depth(qApp->style()), 3)
                << "theme switches must not stack extra style proxies";
        }
    }
}

// Cache invalidation: set_family must discard both theme caches. Regression point is switching back -
// if a cache is missed, stylesheet(Light) after switching back to Warm returns the stale Cold render.
TEST_F(ThemeManagerTest, SetFamilyInvalidatesCache)
{
    // Warm the cache (default Warm): render both themes once
    const QString warm_light = manager_->stylesheet(ThemeType::Light);
    manager_->set_theme(ThemeType::Dark);
    const QString warm_dark = manager_->stylesheet(ThemeType::Dark);
    manager_->set_theme(ThemeType::Light);

    // Switch to Cold: caches must re-render with the Cold family
    manager_->set_family(ThemeFamily::Cold);
    const QString cold_light = manager_->stylesheet(ThemeType::Light);
    const QString cold_dark = manager_->stylesheet(ThemeType::Dark);
    EXPECT_NE(cold_light, warm_light);
    EXPECT_NE(cold_dark, warm_dark);
    EXPECT_TRUE(cold_light.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).window.name()));
    EXPECT_TRUE(cold_dark.contains(tokens_for(ThemeFamily::Cold, ThemeType::Dark).window.name()));

    // Switch back to Warm: the Cold render must not resurrect from cache
    manager_->set_family(ThemeFamily::Warm);
    const QString back_light = manager_->stylesheet(ThemeType::Light);
    EXPECT_TRUE(back_light.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).window.name()));
    EXPECT_FALSE(back_light.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).window.name()));
    EXPECT_EQ(back_light, warm_light);
}

// Signal contract: family_changed fires only on a real change, carrying the new family;
// same-value calls are idempotent; family switches must not emit theme_changed (orthogonal).
TEST_F(ThemeManagerTest, FamilyChangedSignalContract)
{
    int family_changes = 0;
    ThemeFamily last_payload = manager_->family();
    QObject::connect(manager_.get(), &ThemeManager::family_changed,
                     [&](ThemeFamily family) {
                         ++family_changes;
                         last_payload = family;
                     });
    int theme_changes = 0;
    QObject::connect(manager_.get(), &ThemeManager::theme_changed,
                     [&](ThemeType) { ++theme_changes; });

    manager_->set_family(ThemeFamily::Cold);
    EXPECT_EQ(family_changes, 1);
    EXPECT_EQ(last_payload, ThemeFamily::Cold);
    EXPECT_EQ(manager_->family(), ThemeFamily::Cold);

    // Re-setting the same family: idempotent, no re-emit
    manager_->set_family(ThemeFamily::Cold);
    EXPECT_EQ(family_changes, 1);

    manager_->set_family(ThemeFamily::Warm);
    EXPECT_EQ(family_changes, 2);
    EXPECT_EQ(last_payload, ThemeFamily::Warm);

    // Family switching does not change theme type: no theme_changed throughout
    EXPECT_EQ(theme_changes, 0);
}

// QPalette fusion follows the family: after apply_stylesheet the application palette's
// Window/Highlight/Text must equal the current family x theme tokens.
TEST_F(ThemeManagerTest, PaletteFollowsFamily)
{
    // Compare QColor via name() (gtest cannot stream QColor, but can stream QString)
    manager_->set_theme(ThemeType::Light);

    manager_->set_family(ThemeFamily::Cold);
    EXPECT_EQ(QApplication::palette().color(QPalette::Window).name(),
              tokens_for(ThemeFamily::Cold, ThemeType::Light).window.name());
    EXPECT_EQ(QApplication::palette().color(QPalette::Highlight).name(),
              tokens_for(ThemeFamily::Cold, ThemeType::Light).accent.name());

    manager_->set_family(ThemeFamily::Graphite);
    EXPECT_EQ(QApplication::palette().color(QPalette::Window).name(),
              tokens_for(ThemeFamily::Graphite, ThemeType::Light).window.name());
    EXPECT_EQ(QApplication::palette().color(QPalette::Text).name(),
              tokens_for(ThemeFamily::Graphite, ThemeType::Light).text.name());

    // Dark theme on the same track: palette and QSS share the same tokens
    manager_->set_theme(ThemeType::Dark);
    EXPECT_EQ(QApplication::palette().color(QPalette::Window).name(),
              tokens_for(ThemeFamily::Graphite, ThemeType::Dark).window.name());
    EXPECT_EQ(QApplication::palette().color(QPalette::Highlight).name(),
              tokens_for(ThemeFamily::Graphite, ThemeType::Dark).accent.name());

    // Fusion base (carrier of token fusion): while app QSS is active, qApp->style() is a
    // QStyleSheetStyle wrapper (empty objectName); after clearing it, the exposed base style
    // must be Fusion
    qApp->setStyleSheet(QString());
    EXPECT_EQ(QString::compare(qApp->style()->objectName(), QStringLiteral("fusion"),
                               Qt::CaseInsensitive),
              0);
}

// Floating speed window follows the family: with production wiring (main_window_runtime.cpp:
// family_changed -> apply_family), the window's local QSS accent/divider
// must switch per family without leaking accents from another family or theme.
TEST_F(ThemeManagerTest, FloatWidgetFollowsFamily)
{
    SpeedFloatWidget float_widget;
    float_widget.apply_theme(ThemeType::Light);
    QObject::connect(manager_.get(), &ThemeManager::family_changed, &float_widget,
                     &SpeedFloatWidget::apply_family);

    manager_->set_family(ThemeFamily::Warm);
    QString sheet = float_widget.styleSheet();
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).accent.name()));
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).divider.name()));

    manager_->set_family(ThemeFamily::Cold);
    sheet = float_widget.styleSheet();
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).accent.name()));
    EXPECT_FALSE(sheet.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).accent.name()));

    manager_->set_family(ThemeFamily::Graphite);
    sheet = float_widget.styleSheet();
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Graphite, ThemeType::Light).accent.name()));
    EXPECT_FALSE(sheet.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).accent.name()));
    // Family switching does not change theme type: under Light the window must not pick up Dark accents
    EXPECT_FALSE(sheet.contains(tokens_for(ThemeFamily::Graphite, ThemeType::Dark).accent.name()));
}

// Late-created widgets must read the current family explicitly: when family_changed fired before
// widget creation/connection (MainWindow calls set_family before setup_speed_float), the signal is not replayed,
// so the new widget's family_ defaults to Warm. Reproduce that order: set_family(Cold), then create the window,
// feed only apply_theme + apply_family(manager->family()) as production does; the window must show
// Cold rather than Warm accents - pinning the invariant that initialization must explicitly feed the current
// family, preventing regression to a permanently warm-orange window (observed 2026-12-01).
TEST_F(ThemeManagerTest, LateWidgetReadsCurrentFamily)
{
    // Family is already Cold at construction (signal fired with no window listening)
    manager_->set_theme(ThemeType::Light);
    manager_->set_family(ThemeFamily::Cold);

    // Production wiring order: apply_theme followed by apply_family(manager->family())
    SpeedFloatWidget float_widget;
    float_widget.apply_theme(ThemeType::Light);
    float_widget.apply_family(manager_->family());

    const QString sheet = float_widget.styleSheet();
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).accent.name()))
        << "float stuck at default Warm family";
    EXPECT_FALSE(sheet.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).accent.name()));
}

// Family x theme x mode name mapping: non-empty and pairwise distinct (unique settings dropdown labels)
TEST_F(ThemeManagerTest, NameMappingsDistinct)
{
    for (const ThemeFamily family : kAllFamilies) {
        EXPECT_FALSE(ThemeManager::family_name(family).isEmpty());
    }
    EXPECT_NE(ThemeManager::family_name(ThemeFamily::Warm),
              ThemeManager::family_name(ThemeFamily::Cold));
    EXPECT_NE(ThemeManager::family_name(ThemeFamily::Cold),
              ThemeManager::family_name(ThemeFamily::Graphite));
    EXPECT_NE(ThemeManager::theme_name(ThemeType::Light),
              ThemeManager::theme_name(ThemeType::Dark));
    EXPECT_NE(ThemeManager::mode_name(ThemeMode::Light),
              ThemeManager::mode_name(ThemeMode::Dark));
    EXPECT_NE(ThemeManager::mode_name(ThemeMode::Dark),
              ThemeManager::mode_name(ThemeMode::System));
}

// set_theme_mode parsing: explicit light/dark apply directly; follow-system resolves via
// detect_system_theme() (reconciled with the probe result regardless of environment).
TEST_F(ThemeManagerTest, SetThemeModeResolves)
{
    int theme_changes = 0;
    QObject::connect(manager_.get(), &ThemeManager::theme_changed,
                     [&](ThemeType) { ++theme_changes; });

    manager_->set_theme_mode(ThemeMode::Dark);
    EXPECT_EQ(manager_->mode(), ThemeMode::Dark);
    EXPECT_EQ(manager_->current_theme(), ThemeType::Dark);
    EXPECT_EQ(theme_changes, 1);

    manager_->set_theme_mode(ThemeMode::Light);
    EXPECT_EQ(manager_->mode(), ThemeMode::Light);
    EXPECT_EQ(manager_->current_theme(), ThemeType::Light);
    EXPECT_EQ(theme_changes, 2);

    manager_->set_theme_mode(ThemeMode::System);
    EXPECT_EQ(manager_->mode(), ThemeMode::System);
    EXPECT_EQ(manager_->current_theme(), ThemeManager::detect_system_theme());
}

// toggle_theme flips and emits theme_changed on every real flip
TEST_F(ThemeManagerTest, ToggleThemeEmitsOnChange)
{
    manager_->set_theme(ThemeType::Light);
    int theme_changes = 0;
    ThemeType last_payload = manager_->current_theme();
    QObject::connect(manager_.get(), &ThemeManager::theme_changed,
                     [&](ThemeType theme) {
                         ++theme_changes;
                         last_payload = theme;
                     });

    manager_->toggle_theme();
    EXPECT_EQ(manager_->current_theme(), ThemeType::Dark);
    EXPECT_EQ(theme_changes, 1);
    EXPECT_EQ(last_payload, ThemeType::Dark);

    manager_->toggle_theme();
    EXPECT_EQ(manager_->current_theme(), ThemeType::Light);
    EXPECT_EQ(theme_changes, 2);
}

// Elevation shadow tokens (UI-ELEVATION-001, third-round visibility
// retune): values mirror the styles.css --shadow/--shadow-pop custom
// properties — dark card alpha is per family (0.35/0.4/0.45) with pop
// 0.6 everywhere; light card alpha is the two-layer --shadow composite
// 1-(1-0.07)(1-0.04)≈0.107 on the family neutral tint (the literal 0.07
// was invisible under Qt blur in the screenshot review) with pop at
// 0.18/0.18/0.2; raised is a constant 0.16 (.modal condensed);
// alpha always ramps Card < Raised < Popover within a set.
TEST_F(ThemeManagerTest, ShadowTokensVaryByModeAndFamily)
{
    for (const ThemeFamily family : kAllFamilies) {
        const ThemeTokens light = tokens_for(family, ThemeType::Light);
        const ThemeTokens dark = tokens_for(family, ThemeType::Dark);

        // Dark mode: pure black tint, pop alpha 0.6*255=153 everywhere.
        for (const QColor* shadow : {&dark.shadow_card, &dark.shadow_raised,
                                     &dark.shadow_pop}) {
            EXPECT_EQ(shadow->red(), 0);
            EXPECT_EQ(shadow->green(), 0);
            EXPECT_EQ(shadow->blue(), 0);
        }
        EXPECT_EQ(dark.shadow_pop.alpha(), 153);
        const int dark_card_alpha = family == ThemeFamily::Warm   ? 89
                                    : family == ThemeFamily::Cold ? 102
                                                                  : 115;
        EXPECT_EQ(dark.shadow_card.alpha(), dark_card_alpha);

        // Light mode: family-specific tint, card alpha 0.107*255=27.
        const QColor warm_tint(41, 37, 36);
        const QColor cold_tint(30, 37, 44);
        const QColor graphite_tint(27, 35, 31);
        const QColor expected_tint = family == ThemeFamily::Warm   ? warm_tint
                                     : family == ThemeFamily::Cold ? cold_tint
                                                                   : graphite_tint;
        EXPECT_EQ(light.shadow_card.red(), expected_tint.red());
        EXPECT_EQ(light.shadow_card.green(), expected_tint.green());
        EXPECT_EQ(light.shadow_card.blue(), expected_tint.blue());
        EXPECT_EQ(light.shadow_card.alpha(), 27);

        // Popover alpha per family: 0.18*255=46 (warm/cold), 0.2*255=51
        // (graphite, rounded).
        const int light_pop_alpha = family == ThemeFamily::Graphite ? 51 : 46;
        EXPECT_EQ(light.shadow_pop.alpha(), light_pop_alpha);

        // Alpha ramps with tier on both modes.
        EXPECT_LT(light.shadow_card.alpha(), light.shadow_raised.alpha());
        EXPECT_LT(light.shadow_raised.alpha(), light.shadow_pop.alpha());
        EXPECT_LT(dark.shadow_card.alpha(), dark.shadow_raised.alpha());
        EXPECT_LT(dark.shadow_raised.alpha(), dark.shadow_pop.alpha());

        // Mode separation: dark shadows never equal their light twin.
        EXPECT_NE(light.shadow_card, dark.shadow_card);
        EXPECT_NE(light.shadow_pop, dark.shadow_pop);
    }

    // Family tints are mutually exclusive in light mode.
    const ThemeTokens warm = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    const ThemeTokens cold = tokens_for(ThemeFamily::Cold, ThemeType::Light);
    const ThemeTokens graphite = tokens_for(ThemeFamily::Graphite, ThemeType::Light);
    EXPECT_NE(warm.shadow_card, cold.shadow_card);
    EXPECT_NE(warm.shadow_card, graphite.shadow_card);
    EXPECT_NE(cold.shadow_card, graphite.shadow_card);
}


// Second-pass prototype carry-over (2026-12-05): --card-hover/--track/
// --logo/--info/--accent-ring/--err values moved verbatim from
// styles.css into ThemeTokens, plus the warm-family light retune and
// the --divider vs --border role split (card border = --border now).
TEST_F(ThemeManagerTest, PrototypeTokensCarriedIntoHeader)
{
    struct Combo {
        ThemeFamily family;
        QColor card_hover_light;
        QColor card_hover_dark;
        QColor track_light;
        QColor track_dark;
    };
    const QList<Combo> combos = {
        {ThemeFamily::Warm, QColor(0xfa, 0xf8, 0xf5), QColor(0x2d, 0x26, 0x20),
         QColor(0xec, 0xea, 0xe6), QColor(0x31, 0x2a, 0x24)},
        {ThemeFamily::Cold, QColor(0xf8, 0xfa, 0xfc), QColor(0x22, 0x26, 0x2d),
         QColor(0xe6, 0xeb, 0xf0), QColor(0x26, 0x2b, 0x33)},
        {ThemeFamily::Graphite, QColor(0xf8, 0xfa, 0xf9), QColor(0x1d, 0x23, 0x26),
         QColor(0xe4, 0xeb, 0xe7), QColor(0x22, 0x2a, 0x2d)},
    };
    for (const Combo& combo : combos) {
        const ThemeTokens light = tokens_for(combo.family, ThemeType::Light);
        const ThemeTokens dark = tokens_for(combo.family, ThemeType::Dark);
        EXPECT_EQ(light.card_hover, combo.card_hover_light);
        EXPECT_EQ(dark.card_hover, combo.card_hover_dark);
        EXPECT_EQ(light.track, combo.track_light);
        EXPECT_EQ(dark.track, combo.track_dark);
        // Card border carries the prototype --border role in both modes
        // (distinct from --divider used by separators/control borders).
        EXPECT_NE(light.card_border, light.control_border);
        EXPECT_NE(dark.card_border, dark.control_border);
        // Window colors are prototype-exact (warm light was hand-drifted
        // before the retune).
        if (combo.family == ThemeFamily::Warm) {
            EXPECT_EQ(light.window, QColor(0xf6, 0xf4, 0xf1));
            EXPECT_EQ(dark.window, QColor(0x16, 0x12, 0x0f));
            EXPECT_EQ(light.text, QColor(0x29, 0x25, 0x24));
            EXPECT_EQ(light.input_bg, QColor(0xed, 0xea, 0xe5));
            EXPECT_EQ(light.card_border, QColor(0xdc, 0xd7, 0xd1));
        }
    }

    // --logo is pinned across all six blocks in the prototype.
    for (const ThemeFamily family : kAllFamilies) {
        for (const ThemeType mode : {ThemeType::Light, ThemeType::Dark}) {
            EXPECT_EQ(tokens_for(family, mode).logo, QColor(0xff, 0xa0, 0x7a));
            EXPECT_EQ(tokens_for(family, mode).info,
                      mode == ThemeType::Light ? QColor(0x1d, 0x4e, 0xd8)
                                               : QColor(0x93, 0xc5, 0xfd));
        }
    }

    // --err: #b91c1c light / #f87171 dark, constant across families.
    for (const ThemeFamily family : kAllFamilies) {
        EXPECT_EQ(tokens_for(family, ThemeType::Light).danger,
                  QColor(0xb9, 0x1c, 0x1c));
        EXPECT_EQ(tokens_for(family, ThemeType::Dark).danger,
                  QColor(0xf8, 0x71, 0x71));
    }

    // --accent-ring: accent rgb at 0.28 light / 0.34 dark.
    const ThemeTokens light_warm = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    const ThemeTokens dark_warm = tokens_for(ThemeFamily::Warm, ThemeType::Dark);
    EXPECT_EQ(light_warm.accent_ring.red(), light_warm.accent.red());
    EXPECT_EQ(light_warm.accent_ring.alpha(), 71);
    EXPECT_EQ(dark_warm.accent_ring.alpha(), 87);
    EXPECT_NE(light_warm.accent_ring, dark_warm.accent_ring);
}
// Typography/spacing scale: desktop-readable type sizes flow into QSS
// through {{font_*}} placeholders without unresolved tokens.
TEST_F(ThemeManagerTest, TypographyScaleUsesReadableDesktopSizes)
{
    const ThemeTokens tokens = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    EXPECT_EQ(tokens.type.base, 15);
    EXPECT_EQ(tokens.type.secondary, 14);
    EXPECT_EQ(tokens.type.caption, 12);
    EXPECT_EQ(tokens.type.heading, 16);
    EXPECT_EQ(tokens.type.title, 20);
    EXPECT_EQ(tokens.type.display, 24);
    EXPECT_EQ(tokens.spacing.control_pad_x, 14);
    EXPECT_EQ(tokens.spacing.control_pad_y, 7);

    manager_->set_family(ThemeFamily::Warm);
    const QString qss = manager_->stylesheet(ThemeType::Light);
    EXPECT_TRUE(qss.contains("font-size: 15px"));
    EXPECT_TRUE(qss.contains("font-size: 24px"));
    EXPECT_TRUE(qss.contains("font-size: 20px"));
    EXPECT_TRUE(qss.contains("padding: 7px 14px"));
    EXPECT_FALSE(qss.contains("{{font_"));
    EXPECT_FALSE(qss.contains("{{pad_control_"));
    // The 28px display tier from the first elevation pass remains retired.
    EXPECT_FALSE(qss.contains("font-size: 28px"));
}

TEST_F(ThemeManagerTest, EditableControlsShareRoundedCorners)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        EXPECT_TRUE(qss.contains("QLineEdit,\nQPlainTextEdit,\nQTextEdit {"));
        EXPECT_TRUE(qss.contains("QAbstractSpinBox {"));
        EXPECT_TRUE(qss.contains("QAbstractSpinBox QLineEdit {"));
        EXPECT_TRUE(qss.contains("QAbstractSpinBox::up-button,"));
        EXPECT_TRUE(qss.contains("QComboBox:on {"));
        EXPECT_TRUE(qss.contains("QComboBox QAbstractItemView::item:selected {"));
        EXPECT_FALSE(qss.contains("QSpinBox {"));
        EXPECT_TRUE(qss.contains("border-radius: 8px;"));
    }
}

// elevation::apply() attaches a themed QGraphicsDropShadowEffect with the
// tier geometry; elevation::sync_all() (called from apply_stylesheet)
// recolors it on theme switches without touching geometry.
TEST_F(ThemeManagerTest, ElevationRecolorsOnThemeSwitch)
{
    // QGraphicsDropShadowEffect caused a square gray fringe below rounded cards,
    // so elevation::apply() now uses a themed surface/border treatment and clears
    // any raster effect while keeping the tier property for theme sync.
    QWidget carrier;
    const ThemeTokens light = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    const ThemeTokens dark = tokens_for(ThemeFamily::Warm, ThemeType::Dark);

    elevation::apply(&carrier, elevation::Level::Card);
    EXPECT_EQ(carrier.property("falconElevationLevel").toInt(),
              static_cast<int>(elevation::Level::Card));
    EXPECT_TRUE(carrier.testAttribute(Qt::WA_StyledBackground));
    EXPECT_EQ(carrier.graphicsEffect(), nullptr);

    QWidget raised_widget;
    elevation::apply(&raised_widget, elevation::Level::Raised);
    EXPECT_EQ(raised_widget.property("falconElevationLevel").toInt(),
              static_cast<int>(elevation::Level::Raised));
    EXPECT_EQ(raised_widget.graphicsEffect(), nullptr);

    QWidget pop_widget;
    elevation::apply(&pop_widget, elevation::Level::Popover);
    EXPECT_EQ(pop_widget.property("falconElevationLevel").toInt(),
              static_cast<int>(elevation::Level::Popover));
    EXPECT_EQ(pop_widget.graphicsEffect(), nullptr);

    elevation::sync_all(dark);
    elevation::sync_all(light);
    EXPECT_EQ(carrier.property("falconElevationLevel").toInt(),
              static_cast<int>(elevation::Level::Card));
    EXPECT_EQ(raised_widget.property("falconElevationLevel").toInt(),
              static_cast<int>(elevation::Level::Raised));
    EXPECT_EQ(pop_widget.property("falconElevationLevel").toInt(),
              static_cast<int>(elevation::Level::Popover));
}

// Semantic tokens (UI-ELEVATION-001): success/warn take the prototype
// values per mode and stay constant across families; accent_soft derives
// from the family accent with a mode-dependent alpha (0.08 light / 0.14
// dark folded to alpha 20/36).
TEST_F(ThemeManagerTest, SemanticTokensVaryByMode)
{
    const ThemeTokens light_warm = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    const ThemeTokens dark_warm = tokens_for(ThemeFamily::Warm, ThemeType::Dark);

    EXPECT_EQ(light_warm.success, QColor(0x15, 0x80, 0x3d));
    EXPECT_EQ(light_warm.warn, QColor(0xb4, 0x53, 0x09));
    EXPECT_EQ(dark_warm.success, QColor(0x4a, 0xde, 0x80));
    EXPECT_EQ(dark_warm.warn, QColor(0xfb, 0xbf, 0x24));

    // accent_soft: accent rgb, mode-dependent alpha.
    EXPECT_EQ(light_warm.accent_soft.red(), light_warm.accent.red());
    EXPECT_EQ(light_warm.accent_soft.green(), light_warm.accent.green());
    EXPECT_EQ(light_warm.accent_soft.blue(), light_warm.accent.blue());
    EXPECT_EQ(light_warm.accent_soft.alpha(), 20);
    EXPECT_EQ(dark_warm.accent_soft.red(), dark_warm.accent.red());
    EXPECT_EQ(dark_warm.accent_soft.alpha(), 36);

    // Status badge soft plates: each semantic color's rgb at the prototype
    // .tag.* alpha (0.12 ≈ 31/255, mode-independent — distinct from the
    // --accent-soft plate at 0.08/0.14). The family is exactly the consumed
    // members (success/warn/danger; info is delegate-only and replaced in
    // QSS never). warn_soft rejoined when node cards grew .tag.warn chips
    // (UI-RD-002 diff 19); it must not silently disappear again.
    const QColor* const light_softs[] = {&light_warm.success_soft,
                                         &light_warm.warn_soft,
                                         &light_warm.danger_soft};
    const QColor* const light_bases[] = {&light_warm.success, &light_warm.warn,
                                         &light_warm.danger};
    const QColor* const dark_softs[] = {&dark_warm.success_soft,
                                        &dark_warm.warn_soft,
                                        &dark_warm.danger_soft};
    const QColor* const dark_bases[] = {&dark_warm.success, &dark_warm.warn,
                                        &dark_warm.danger};
    // Bound derived from the array sizes: a literal count here read past the
    // end once the family shrank (warn_soft removed), and an off-by-one loop
    // count is exactly how an unconsumed member would resurface silently.
    static_assert(sizeof(light_softs) / sizeof(light_softs[0]) == 3);
    const int n_softs = static_cast<int>(sizeof(light_softs) / sizeof(light_softs[0]));
    for (int i = 0; i < n_softs; ++i) {
        EXPECT_EQ(light_softs[i]->red(), light_bases[i]->red());
        EXPECT_EQ(light_softs[i]->green(), light_bases[i]->green());
        EXPECT_EQ(light_softs[i]->blue(), light_bases[i]->blue());
        EXPECT_EQ(light_softs[i]->alpha(), 31);
        EXPECT_EQ(dark_softs[i]->red(), dark_bases[i]->red());
        EXPECT_EQ(dark_softs[i]->green(), dark_bases[i]->green());
        EXPECT_EQ(dark_softs[i]->blue(), dark_bases[i]->blue());
        EXPECT_EQ(dark_softs[i]->alpha(), 31);
    }

    // Mode separation + success/warn mutual exclusion (both modes).
    EXPECT_NE(light_warm.success, dark_warm.success);
    EXPECT_NE(light_warm.warn, dark_warm.warn);
    EXPECT_NE(light_warm.success, light_warm.warn);
    EXPECT_NE(dark_warm.success, dark_warm.warn);

    // Constant across families (unlike accent-deriving tokens).
    for (const ThemeFamily family : kAllFamilies) {
        EXPECT_EQ(tokens_for(family, ThemeType::Light).success,
                  light_warm.success);
        EXPECT_EQ(tokens_for(family, ThemeType::Dark).warn, dark_warm.warn);
    }
}

// DIAG-003: each apply_stylesheet() records palette/QSS/total stage timing.
TEST_F(ThemeManagerTest, ApplyStylesheetRecordsSwitchTiming)
{
    manager_->apply_stylesheet();
    const auto timing = manager_->last_theme_switch_timing();
    ASSERT_TRUE(timing.has_value());
    EXPECT_GE(timing->total.count(), 0);
    EXPECT_GE(timing->palette.count(), 0);
    EXPECT_GE(timing->stylesheet.count(), 0);
    EXPECT_GE(timing->total, timing->palette);
    EXPECT_GE(timing->total, timing->stylesheet);
}

// semantic::status_key / status_color map TaskStatus to QSS attribute
// keys and the token colors; apply_stylesheet() (via set_theme) re-syncs
// the snapshot so painted colors follow theme switches.
TEST_F(ThemeManagerTest, StatusStyleMapsStatusToSemanticTokens)
{
    using falcon::TaskStatus;
    namespace semantic = falcon::desktop::semantic;

    const ThemeTokens light = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    EXPECT_EQ(semantic::status_key(TaskStatus::Completed), QStringLiteral("done"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Failed), QStringLiteral("failed"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Paused), QStringLiteral("warn"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Cancelled), QStringLiteral("warn"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Downloading), QStringLiteral("running"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Pending), QStringLiteral("idle"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Preparing), QStringLiteral("idle"));

    EXPECT_EQ(semantic::status_color(TaskStatus::Completed), light.success);
    EXPECT_EQ(semantic::status_color(TaskStatus::Failed), light.danger);
    // Prototype `.tag.*` roles: downloading is the info blue, paused /
    // cancelled are the neutral gray (never the accent or warn colors).
    EXPECT_EQ(semantic::status_color(TaskStatus::Paused), light.text_secondary);
    EXPECT_EQ(semantic::status_color(TaskStatus::Cancelled), light.text_secondary);
    EXPECT_EQ(semantic::status_color(TaskStatus::Downloading), light.info);
    EXPECT_EQ(semantic::status_color(TaskStatus::Pending), light.text_secondary);

    // Badge soft plates ride the same mapping (table delegate paints them
    // since table items bypass QSS). Paused/cancelled use the prototype
    // .tag.gray plate (--hover-bg, not --track); idle falls back to
    // --track. hover_bg and track are pinned distinct so the mapping
    // cannot silently collapse back onto the track plate.
    EXPECT_NE(light.hover_bg, light.track);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Completed), light.success_soft);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Failed), light.danger_soft);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Cancelled), light.hover_bg);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Paused), light.hover_bg);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Downloading), light.info_soft);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Pending), light.track);

    // Out-of-range / invalid variants fall back instead of crashing.
    EXPECT_EQ(semantic::status_from_variant(QVariant()), TaskStatus::Pending);
    EXPECT_EQ(semantic::status_from_variant(QVariant(999)), TaskStatus::Pending);
    EXPECT_EQ(semantic::status_from_variant(QVariant(static_cast<int>(TaskStatus::Failed))),
              TaskStatus::Failed);

    // Theme switch re-syncs the snapshot (apply_stylesheet side effect).
    manager_->set_theme(ThemeType::Dark);
    const ThemeTokens dark = tokens_for(ThemeFamily::Warm, ThemeType::Dark);
    EXPECT_EQ(semantic::status_color(TaskStatus::Completed), dark.success);
    EXPECT_EQ(semantic::status_color(TaskStatus::Failed), dark.danger);
    manager_->set_theme(ThemeType::Light);
    EXPECT_EQ(semantic::status_color(TaskStatus::Completed), light.success);
}

// Status-bar chips (third round, 2026-12-05): the constant consumption
// point for the semantic colors must ship in both rendered stylesheets,
// matched by the chipStatus attribute selectors the widgets set at
// creation.
TEST_F(ThemeManagerTest, StatusChipsStyledInBothModes)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        EXPECT_TRUE(qss.contains(QLatin1String("QLabel#statusChip")));
        for (const char* key : {"running", "done", "warn", "failed"}) {
            EXPECT_TRUE(qss.contains(
                QStringLiteral("QLabel#statusChip[chipStatus=\"%1\"]").arg(key)))
                << "theme " << (theme == ThemeType::Light ? "light" : "dark")
                << " missing chip selector " << key;
        }
    }
}

// Grid card status badges (2026-12-05, fourth round): the pill style with
// its four semantic attribute selectors must ship in both rendered
// stylesheets, alongside the resolved {{*_soft}} hex-argb plates.
TEST_F(ThemeManagerTest, StatusBadgesStyledInBothModes)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        EXPECT_TRUE(qss.contains(QLatin1String("QLabel#cardStatusBadge")))
                << "theme " << (theme == ThemeType::Light ? "light" : "dark");
        for (const char* key : {"running", "done", "warn", "failed"}) {
            EXPECT_TRUE(qss.contains(
                QStringLiteral("QLabel#cardStatusBadge[taskStatus=\"%1\"]").arg(key)))
                << "theme " << (theme == ThemeType::Light ? "light" : "dark")
                << " missing badge selector " << key;
        }
    }
}

TEST_F(ThemeManagerTest, ActiveBadgeUsesInfoColorAndEtaUsesSecondaryText)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        qApp->setStyleSheet(manager_->stylesheet(theme));
        QLabel running(QStringLiteral("下载中"));
        running.setObjectName(QStringLiteral("cardStatusBadge"));
        running.setProperty("taskStatus", QStringLiteral("running"));
        QLabel eta(QStringLiteral("剩余 3分50秒"));
        eta.setObjectName(QStringLiteral("cardStatusBadge"));
        eta.setProperty("taskStatus", QStringLiteral("eta"));
        running.show();
        eta.show();
        qApp->processEvents();
        const auto tokens = tokens_for(manager_->family(), theme);
        EXPECT_EQ(running.palette().color(QPalette::WindowText), tokens.info);
        EXPECT_EQ(eta.palette().color(QPalette::WindowText), tokens.text_secondary);
        EXPECT_EQ(eta.font().pixelSize(), 12);
        EXPECT_EQ(eta.font().weight(), QFont::Normal);
    }
}

// Diff 33 (UI-RD-002): section header / row label font hierarchy. Prototype .section-card h3
// is 14px/700 body color, .s-label/.f-info b 13px body color, subtitle 12px gray caption;
// before the fix headers and row labels shared #sectionLabel (11px/600 gray), making headers smaller
// than their own 12px subtitle. Here the real stylesheet is applied to real widgets and the three-tier
// hierarchy is asserted from font metrics (substring checks cannot prove hierarchy).
TEST_F(ThemeManagerTest, SectionTitleAndRowLabelHierarchy)
{
    qApp->setStyleSheet(manager_->stylesheet(ThemeType::Light));
    const ThemeTokens tokens = tokens_for(ThemeFamily::Warm, ThemeType::Light);

    std::unique_ptr<QWidget> card(
        proto::section_card(QStringLiteral("节标题"), nullptr));
    std::unique_ptr<QWidget> row(
        proto::setting_row(QStringLiteral("行标签"), QStringLiteral("说明"),
                           nullptr, nullptr));
    ASSERT_NE(card, nullptr);
    ASSERT_NE(row, nullptr);

    auto* title = card->findChild<QLabel*>(QStringLiteral("sectionTitle"));
    auto* label = row->findChild<QLabel*>(QStringLiteral("rowLabel"));
    auto* caption = row->findChild<QLabel*>(QStringLiteral("summaryCaption"));
    ASSERT_NE(title, nullptr) << "section_card title must carry #sectionTitle";
    ASSERT_NE(label, nullptr) << "setting_row label must carry #rowLabel";
    ASSERT_NE(caption, nullptr);

    card->show();
    row->show();
    card->ensurePolished();
    row->ensurePolished();
    qApp->processEvents();

    EXPECT_EQ(title->font().pixelSize(), tokens.type.heading);
    EXPECT_EQ(title->font().weight(), QFont::Bold);
    EXPECT_EQ(label->font().pixelSize(), tokens.type.base);
    EXPECT_EQ(caption->font().pixelSize(), 12);
    // Hierarchy: header > subtitle (previously 11px < 12px, inverted)
    EXPECT_GT(title->font().pixelSize(), caption->font().pixelSize());
}

} // namespace
TEST_F(ThemeManagerTest, StatusBarQssUsesTintedBackgroundAndDividerTopBorder)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        EXPECT_FALSE(qss.contains(QStringLiteral("{{status_bg}}")));
        EXPECT_FALSE(qss.contains(QStringLiteral("{{window}};")));
        EXPECT_TRUE(qss.contains(QStringLiteral("#statusBar {")));
        EXPECT_TRUE(qss.contains(QStringLiteral("border-top: 1px solid")));
        EXPECT_FALSE(qss.contains(QStringLiteral("background-color: {{window}}")));
        // Match the prototype topbar/sidebar 1px dividers in both themes.
        const auto block = [&qss](const QString& selector) {
            const int start = qss.indexOf(selector);
            if (start < 0) return QString();
            const int end = qss.indexOf(QStringLiteral("\n}"), start);
            return end < 0 ? QString() : qss.mid(start, end - start);
        };
        const QString top_bar = block(QStringLiteral("#topBar {"));
        const QString side_bar = block(QStringLiteral("#sideBar {"));
        EXPECT_TRUE(top_bar.contains(QStringLiteral("border-bottom: 1px solid #")));
        EXPECT_TRUE(side_bar.contains(QStringLiteral("border-right: 1px solid #")));
        EXPECT_FALSE(top_bar.contains(QStringLiteral("{{")));
        EXPECT_FALSE(side_bar.contains(QStringLiteral("{{")));
    }
    // Plain QWidget only paints QSS borders/backgrounds when styled background
    // is enabled; otherwise all three shell dividers disappear on Windows.
    falcon::desktop::StatusBar status_bar;
    EXPECT_TRUE(status_bar.testAttribute(Qt::WA_StyledBackground));
}

TEST_F(ThemeManagerTest, ComboPopupStyleSuppressesNativeSquarePanel)
{
    manager_->apply_stylesheet();
    auto* style = ComboPopupStyle::installed_instance();
    ASSERT_NE(style, nullptr);
    EXPECT_EQ(style->objectName(), QStringLiteral("fusion"));
    QWidget plain;
    EXPECT_FALSE(ComboPopupStyle::is_combo_popup_container(&plain));

    // Render an actual combo popup and check that no native gray square border
    // surrounds the rounded QComboBox QAbstractItemView rule.
    QWidget host;
    QComboBox combo(&host);
    combo.addItems({QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C"),
                    QStringLiteral("D"), QStringLiteral("E"), QStringLiteral("F")});
    host.show();
    host.raise();
    host.activateWindow();
    // On Windows the combo popup is revealed by a QRollEffect animation, so
    // synchronous processEvents() observes an invisible container. Let the
    // event loop run until the popup is actually shown.
    QEventLoop host_loop;
    QTimer::singleShot(200, &host_loop, &QEventLoop::quit);
    host_loop.exec();
    combo.showPopup();
    QEventLoop popup_loop;
    QTimer::singleShot(500, &popup_loop, &QEventLoop::quit);
    popup_loop.exec();
    QWidget* popup = nullptr;
    for (QWidget* top : QApplication::topLevelWidgets()) {
        if (top->isVisible() && ComboPopupStyle::is_combo_popup_container(top)) {
            popup = top;
            break;
        }
    }
    ASSERT_NE(popup, nullptr);
    const QImage shot = popup->grab().toImage();
    ASSERT_FALSE(shot.isNull());
    const QColor corner = shot.pixelColor(0, 0);
    const QColor interior = shot.pixelColor(shot.width() / 2, shot.height() / 2);
    EXPECT_EQ(corner, interior)
        << "native square panel border still visible at popup corner";

    // On Windows the popup container is a QFrame whose paintEvent invokes
    // CE_ShapedFrame; QStyleSheetStyle forwards it to the base proxy. Pin that
    // the base proxy paints nothing there even in offscreen test runs.
    QImage frame_image(popup->size(), QImage::Format_ARGB32);
    frame_image.fill(Qt::transparent);
    {
        QPainter painter(&frame_image);
        QStyleOptionFrame option;
        option.initFrom(popup);
        option.rect = popup->rect();
        QApplication::style()->drawControl(QStyle::CE_ShapedFrame, &option, &painter, popup);
    }
    EXPECT_EQ(qAlpha(frame_image.pixel(0, 0)), 0)
        << "CE_ShapedFrame must not paint a square border on the popup container";
#ifdef Q_OS_WIN
    const auto hwnd = reinterpret_cast<HWND>(popup->winId());
    EXPECT_EQ(GetClassLongPtrW(hwnd, GCL_STYLE) & CS_DROPSHADOW, 0L)
        << "rectangular native drop shadow must not surround the rounded popup";
#endif
    combo.hidePopup();
}

TEST_F(ThemeManagerTest, ContextMenuPopupHasRoundedRulesWithoutSquareShadow)
{
    manager_->apply_stylesheet();
    for (const auto theme : {ThemeType::Light, ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        const int start = qss.indexOf(QStringLiteral("QMenu {"));
        ASSERT_NE(start, -1);
        const int end = qss.indexOf(QLatin1Char('}'), start);
        ASSERT_NE(end, -1);
        const int radius = tokens_for(ThemeFamily::Warm, theme).shape.radius_card;
        EXPECT_TRUE(qss.mid(start, end - start)
                        .contains(QStringLiteral("border-radius: %1px;").arg(radius)));
    }

    QWidget plain;
    EXPECT_FALSE(ComboPopupStyle::is_menu_popup(&plain));
    QMenu menu;
    EXPECT_TRUE(ComboPopupStyle::is_menu_popup(&menu));
    menu.addAction(QStringLiteral("暂停下载"));
    auto* submenu = menu.addMenu(QStringLiteral("移动到…"));
    submenu->addAction(QStringLiteral("默认目录"));
    EXPECT_TRUE(ComboPopupStyle::is_menu_popup(submenu));

    menu.popup(QPoint(40, 40));
    QEventLoop loop;
    QTimer::singleShot(150, &loop, &QEventLoop::quit);
    loop.exec();
    // Translucency exposes gray triangular corner backing outside the rounded
    // QSS surface on Windows; only the native rectangular shadow is removed.
    EXPECT_FALSE(menu.testAttribute(Qt::WA_TranslucentBackground));
    EXPECT_FALSE(submenu->testAttribute(Qt::WA_TranslucentBackground));
#ifdef Q_OS_WIN
    const auto hwnd = reinterpret_cast<HWND>(menu.winId());
    EXPECT_EQ(GetClassLongPtrW(hwnd, GCL_STYLE) & CS_DROPSHADOW, 0L)
        << "rectangular native drop shadow must not surround the rounded context menu";
#endif
    submenu->popup(QPoint(260, 40));
    QEventLoop sub_loop;
    QTimer::singleShot(150, &sub_loop, &QEventLoop::quit);
    sub_loop.exec();
#ifdef Q_OS_WIN
    const auto sub_hwnd = reinterpret_cast<HWND>(submenu->winId());
    EXPECT_EQ(GetClassLongPtrW(sub_hwnd, GCL_STYLE) & CS_DROPSHADOW, 0L)
        << "submenu must not carry a rectangular native shadow either";
#endif
    submenu->close();
    menu.close();
}

TEST_F(ThemeManagerTest, TrayMenuPopupHasRoundedRulesWithoutSquareShadow)
{
    manager_->apply_stylesheet();
    const auto block = [](const QString& qss, const QString& selector) {
        const int start = qss.indexOf(selector);
        if (start == -1) return QString();
        const int end = qss.indexOf(QLatin1Char('}'), start);
        return end == -1 ? QString() : qss.mid(start, end - start);
    };
    for (const auto theme : {ThemeType::Light, ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        // Prototype .tray-menu / .tm-head / .tm-item / .tm-sep / .tm-sub spacing.
        const QString tray = block(qss, QStringLiteral("QMenu#trayMenu {"));
        EXPECT_TRUE(tray.contains(QStringLiteral("min-width: 232px;")));
        EXPECT_TRUE(tray.contains(QStringLiteral("padding: 6px;")));
        EXPECT_TRUE(tray.contains(QStringLiteral("border-radius: 9px;")));
        const QString item = block(qss, QStringLiteral("QMenu#trayMenu::item {"));
        EXPECT_TRUE(item.contains(QStringLiteral("padding: 5px 9px 5px 9px;")));
        EXPECT_TRUE(item.contains(QStringLiteral("margin: 0;")));
        EXPECT_TRUE(item.contains(QStringLiteral("border-radius: 6px;")));
        EXPECT_TRUE(item.contains(QStringLiteral("font-size: 13px;")));
        const QString sep = block(qss, QStringLiteral("QMenu#trayMenu::separator {"));
        EXPECT_TRUE(sep.contains(QStringLiteral("margin: 5px 4px;")));
        EXPECT_TRUE(block(qss, QStringLiteral("QMenu#trayMenu::indicator {"))
                        .contains(QStringLiteral("subcontrol-position: right center;")));
        const QString sub = block(qss, QStringLiteral("QMenu#trayMenuSub {"));
        EXPECT_TRUE(sub.contains(QStringLiteral("min-width: 146px;")));
        EXPECT_TRUE(sub.contains(QStringLiteral("padding: 5px;")));
        EXPECT_TRUE(sub.contains(QStringLiteral("border-radius: 8px;")));
        EXPECT_TRUE(block(qss, QStringLiteral("QWidget#trayMenuHeader {"))
                        .contains(QStringLiteral("background: transparent;")));
        EXPECT_TRUE(block(qss, QStringLiteral("QLabel#trayMenuBrand {"))
                        .contains(QStringLiteral("font-size: 13px;")));
        EXPECT_TRUE(block(qss, QStringLiteral("QLabel#trayMenuSummary {"))
                        .contains(QStringLiteral("font-size: 11px;")));
        // Windows PreferFullHinting softens strokes at fractional pixel sizes.
        EXPECT_FALSE(QRegularExpression(QStringLiteral("font-size:\\s*\\d+\\.\\d+px"))
                         .match(qss)
                         .hasMatch());
    }

    QWidget parent;
    TrayMenuHooks hooks;
    hooks.set_float_policy = [](int) {};
    QMenu* menu = build_tray_menu(&parent, hooks, true, true);
    ASSERT_NE(menu, nullptr);
    EXPECT_EQ(menu->objectName(), QStringLiteral("trayMenu"));
    EXPECT_TRUE(ComboPopupStyle::is_menu_popup(menu));
    // Header spacing mirrors .tm-head (7px top, 9px horizontal, 9px bottom
    // plus 5px clearance) and its 2px brand/summary gap.
    auto* header = menu->findChild<QWidget*>(QStringLiteral("trayMenuHeader"));
    ASSERT_NE(header, nullptr);
    auto* header_layout = qobject_cast<QVBoxLayout*>(header->layout());
    ASSERT_NE(header_layout, nullptr);
    EXPECT_EQ(header_layout->contentsMargins(), QMargins(9, 7, 9, 14));
    EXPECT_EQ(header_layout->spacing(), 2);
    auto* mark = menu->findChild<QLabel*>(QStringLiteral("trayMenuMark"));
    ASSERT_NE(mark, nullptr);
    const QPixmap mark_pixmap = mark->pixmap(Qt::ReturnByValue);
    EXPECT_EQ(mark_pixmap.size() / mark_pixmap.devicePixelRatioF(), QSize(16, 16));
    const auto submenus = menu->findChildren<QMenu*>();
    ASSERT_FALSE(submenus.isEmpty());
    for (auto* submenu : submenus) {
        EXPECT_TRUE(ComboPopupStyle::is_menu_popup(submenu));
    }

    menu->popup(QPoint(40, 40));
    QEventLoop loop;
    QTimer::singleShot(150, &loop, &QEventLoop::quit);
    loop.exec();
    // Translucency would expose gray corner backing outside the rounded QSS
    // surface; only the rectangular native shadow is removed.
    EXPECT_FALSE(menu->testAttribute(Qt::WA_TranslucentBackground));
#ifdef Q_OS_WIN
    const auto hwnd = reinterpret_cast<HWND>(menu->winId());
    EXPECT_EQ(GetClassLongPtrW(hwnd, GCL_STYLE) & CS_DROPSHADOW, 0L)
        << "tray menu must not carry a rectangular native shadow outside its rounded surface";
    // QSS font-size resets HintingPreference to PreferDefaultHinting; the
    // popup filter must restore PreferFullHinting for crisp fractional-DPR text.
    EXPECT_EQ(menu->font().hintingPreference(), QFont::PreferFullHinting)
        << "tray menu must keep the application-wide FullHinting text sharpening";
    EXPECT_TRUE(menu->font().styleStrategy() & QFont::NoSubpixelAntialias)
        << "tray menu must suppress RGB subpixel color fringes";
#endif
    auto* submenu = submenus.first();
    submenu->popup(QPoint(260, 40));
    QEventLoop sub_loop;
    QTimer::singleShot(150, &sub_loop, &QEventLoop::quit);
    sub_loop.exec();
    EXPECT_FALSE(submenu->testAttribute(Qt::WA_TranslucentBackground));
#ifdef Q_OS_WIN
    const auto sub_hwnd = reinterpret_cast<HWND>(submenu->winId());
    EXPECT_EQ(GetClassLongPtrW(sub_hwnd, GCL_STYLE) & CS_DROPSHADOW, 0L)
        << "tray submenu must not carry a rectangular native shadow either";
    EXPECT_EQ(submenu->font().hintingPreference(), QFont::PreferFullHinting)
        << "tray submenu must keep the application-wide FullHinting text sharpening";
    EXPECT_TRUE(submenu->font().styleStrategy() & QFont::NoSubpixelAntialias)
        << "tray submenu must suppress RGB subpixel color fringes";
#endif
    submenu->close();
    menu->close();
    delete menu;
}

TEST_F(ThemeManagerTest, StatusBarActionsHaveSymmetricVerticalClearance)
{
    for (const auto theme : {ThemeType::Light, ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        EXPECT_FALSE(qss.contains(QStringLiteral(
            "QPushButton#navSection, QPushButton#transferRate, QPushButton#statusAction {")));
        const int start = qss.indexOf(QStringLiteral("QPushButton#statusAction {"));
        ASSERT_NE(start, -1);
        const int end = qss.indexOf(QLatin1Char('}'), start);
        ASSERT_NE(end, -1);
        const QString block = qss.mid(start, end - start);
        EXPECT_TRUE(block.contains(QStringLiteral("min-height: 20px;")));
        EXPECT_FALSE(block.contains(QStringLiteral("min-height: 32px;")));
    }
}

TEST_F(ThemeManagerTest, StatusBarEntriesHaveSymmetricClearanceInside28pxBar)
{
    manager_->set_theme(ThemeType::Light);
    manager_->apply_stylesheet();

    StatusBar bar;
    bar.set_status_chips(2, 1, 0, 0);
    bar.show();
    QApplication::processEvents();
    EXPECT_EQ(bar.height(), 28);

    const auto actions = bar.findChildren<QPushButton*>("statusAction");
    ASSERT_FALSE(actions.isEmpty());
    int checked = 0;
    for (const QPushButton* action : actions) {
        if (!action->isVisible()) continue;
        ++checked;
        EXPECT_EQ(action->y(), 4) << action->text().toStdString();
        EXPECT_EQ(action->height(), 20) << action->text().toStdString();
        EXPECT_EQ(bar.height() - action->y() - action->height(), 4)
            << action->text().toStdString();
    }
    EXPECT_GE(checked, 5);
}

TEST_F(ThemeManagerTest, CompletedRowActionHasConsistentHeightInBothThemes)
{
    for (const auto theme : {ThemeType::Light, ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        const int start = qss.indexOf(QStringLiteral("QPushButton#openCompletedButton {"));
        ASSERT_NE(start, -1);
        const int end = qss.indexOf(QLatin1Char('}'), start);
        ASSERT_NE(end, -1);
        const QString block = qss.mid(start, end - start);
        EXPECT_TRUE(block.contains(QStringLiteral("min-height: 26px;")));
        EXPECT_FALSE(block.contains(QStringLiteral("padding: 4px 8px;")));
    }

    manager_->set_theme(ThemeType::Light);
    manager_->apply_stylesheet();
    QWidget host;
    host.setFixedHeight(42);
    QPushButton button(QStringLiteral("打开文件夹"), &host);
    button.setObjectName(QStringLiteral("openCompletedButton"));
    host.show();
    QApplication::processEvents();
    EXPECT_LE(button.minimumSizeHint().height(), 28);
    EXPECT_GE(button.height(), button.minimumSizeHint().height());
}

TEST_F(ThemeManagerTest, PrimaryButtonMatchesPrototypeThirtyTwoPxHeight)
{
    for (const auto theme : {ThemeType::Light, ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        const int start = qss.indexOf(QStringLiteral("QPushButton#primaryButton {"));
        ASSERT_NE(start, -1);
        const int end = qss.indexOf(QLatin1Char('}'), start);
        ASSERT_NE(end, -1);
        const QString block = qss.mid(start, end - start);
        EXPECT_TRUE(block.contains(QStringLiteral("min-height: 18px;")))
            << "QSS min-height applies to content only; 18px + 7px*2 padding = 32px";
        EXPECT_FALSE(block.contains(QStringLiteral("min-height: 32px;")));
    }

    manager_->set_theme(ThemeType::Light);
    manager_->apply_stylesheet();
    QWidget host;
    QPushButton button(QStringLiteral("新建下载"), &host);
    button.setObjectName(QStringLiteral("primaryButton"));
    host.show();
    QApplication::processEvents();
    EXPECT_GE(button.height(), 30);
    EXPECT_LE(button.height(), 34);
}

TEST_F(ThemeManagerTest, OffscreenFontsRenderChineseGlyphs)
{
    if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
        GTEST_SKIP() << "bundled CJK glyphs are only required for offscreen rendering";
    }
    const QFontMetrics metrics(QGuiApplication::font());
    EXPECT_TRUE(metrics.inFont(QChar(0x5B8C))) << "offscreen UI audits need bundled CJK glyphs";
    EXPECT_TRUE(metrics.inFont(QChar(0x6210)));
}

TEST_F(ThemeManagerTest, SummaryValueKeepsTwentyPxHeadingFont)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        QString qss = manager_->stylesheet(theme);
        qss.remove(QLatin1Char('\r'));
        EXPECT_TRUE(qss.contains(QStringLiteral("#summaryValue {")))
            << "统计汇总数字规则应存在";
        EXPECT_TRUE(qss.contains(QStringLiteral("font-size: 20px;")));
    }
    // Applied font after polish: the label keeps #summaryValue's 20px/600.
    const QString previous = qApp->styleSheet();
    qApp->setStyleSheet(manager_->stylesheet(falcon::desktop::ThemeType::Light));
    QLabel label;
    label.setObjectName(QStringLiteral("summaryValue"));
    label.ensurePolished();
    EXPECT_EQ(label.font().pixelSize(), 20);
    EXPECT_EQ(label.font().weight(), 600);
    qApp->setStyleSheet(previous);
}

TEST_F(ThemeManagerTest, DownloadFilterPillRulesKeepSharedTabsIntact)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        QString qss = manager_->stylesheet(theme);
        qss.remove(QLatin1Char('\r'));
        EXPECT_TRUE(qss.contains(QStringLiteral("QPushButton#downloadFilterButton:checked")))
            << "状态药丸选中规则应存在";
        EXPECT_TRUE(qss.contains(QStringLiteral("QPushButton#downloadState:checked {")))
            << "其它页共用的下划线规则保持不变";
    }
}

TEST_F(ThemeManagerTest, LibraryTabBarUsesCapsuleRules)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        QString qss = manager_->stylesheet(theme);
        qss.remove(QLatin1Char('\r'));
        EXPECT_TRUE(qss.contains(QStringLiteral("QWidget#libraryTabBar {")))
            << "库页签宿主应有底部分隔线规则";
        EXPECT_TRUE(qss.contains(QStringLiteral("QPushButton#libraryTabButton:checked {")));
        EXPECT_FALSE(qss.contains(QStringLiteral("{{accent_soft}}")));
    }
}

TEST_F(ThemeManagerTest, SettingsRowsUsePrototypeFontHierarchy)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        QString qss = manager_->stylesheet(theme);
        qss.remove(QLatin1Char('\r'));
        // Row label 13px / row description 12px (prototype .s-label/.s-desc).
        EXPECT_TRUE(qss.contains(QStringLiteral("QGroupBox QLabel#settingsRowTitle {\n    font-size: 13px;")))
            << "设置行标题应为 13px";
        EXPECT_TRUE(qss.contains(QStringLiteral("QGroupBox QLabel#settingsRowDesc {\n    font-size: 12px;")))
            << "设置行说明应为 12px";
        // The 18px appearance specialisation and the 15px title exception are gone.
        EXPECT_FALSE(qss.contains(QStringLiteral("QLabel#settingsRowTitle {\n    font-size: 15px;")))
            << "外观组 15px 标题例外应已移除";
        EXPECT_FALSE(qss.contains(QStringLiteral("#appearanceGroup {\n    padding-top: 44px;\n    font-size: 18px;")))
            << "外观组不应再特设 18px";
        EXPECT_FALSE(qss.contains(QStringLiteral("#appearanceGroup::title {\n    top: 16px;\n    font-size: 18px;")))
            << "外观组标题不应再特设 18px";
    }
}


} // namespace falcon::desktop

TEST(SpeedFloatWidgetTest, CompactAndDetailBothDockToFlush18x56PillAndRestoreOnExpand)
{
    auto* screen = QGuiApplication::primaryScreen();
    ASSERT_NE(screen, nullptr);
    const QRect area = screen->availableGeometry();

    falcon::desktop::SpeedFloatWidget widget;
    // Keep edge docking off until the widget is placed, so the deferred
    // show-time dock evaluation cannot dock before we record geometry.
    widget.set_edge_dock_enabled(false);
    widget.set_hover_detail_enabled(false);
    falcon::desktop::SpeedFloatWidget::Stats stats;
    stats.download_speed = 1500000;
    stats.active_tasks = 2;
    widget.update_stats(stats);

    // Case 1: compact form left dock
    widget.setCompact(true);
    widget.show();
    widget.resize(widget.sizeHint());
    const int y_target = qMin(area.top() + 140, area.bottom() - 100);
    widget.move(area.left() + 2, y_target);
    QApplication::processEvents();
    widget.move(area.left() + 2, y_target);
    QApplication::processEvents();
    ASSERT_EQ(widget.dock_side(), 0);
    const QRect compact_before = widget.geometry();
    EXPECT_GT(compact_before.width(), 18);

    // Keep the synthetic cursor off the widget: underMouse() intentionally
    // blocks dock geometry changes while the pointer hovers the surface.
    QCursor::setPos(area.center());
    QApplication::processEvents();
    widget.set_edge_dock_enabled(true);
    EXPECT_EQ(widget.dock_side(), 1);
    EXPECT_EQ(widget.size(), QSize(18, 56));
    EXPECT_EQ(widget.x(), area.left()) << "Left pill must be flush with screen edge (zero horizontal shadow gap)";
    ASSERT_NE(widget.dock_pill_widget(), nullptr);
    EXPECT_TRUE(widget.dock_pill_widget()->isVisible());
    EXPECT_FALSE(widget.findChild<QToolButton*>("floatCompactButton")->isVisible());

    // Hover Enter on dock pill expands and restores original compact geometry
    QEnterEvent enter_ev(QPointF(2, 2), QPointF(2, 2), QPointF(2, 2));
    QApplication::sendEvent(widget.dock_pill_widget(), &enter_ev);
    EXPECT_EQ(widget.dock_side(), 0);
    EXPECT_TRUE(widget.is_compact());
    EXPECT_EQ(widget.geometry(), compact_before) << "Expand must restore exact pre-dock geometry";

    // Case 2: detail form right dock and click expand
    widget.set_edge_dock_enabled(false);
    widget.setCompact(false);
    widget.resize(widget.sizeHint());
    QApplication::processEvents();
    widget.move(area.right() - widget.width() + 1 - 2, qMin(area.top() + 160, area.bottom() - 100));
    QApplication::processEvents();
    widget.move(area.right() - widget.width() + 1 - 2, qMin(area.top() + 160, area.bottom() - 100));
    QApplication::processEvents();
    ASSERT_EQ(widget.dock_side(), 0);
    const QRect detail_before = widget.geometry();
    EXPECT_GT(detail_before.width(), 18);

    QCursor::setPos(area.center());
    QApplication::processEvents();
    widget.set_edge_dock_enabled(true);
    EXPECT_EQ(widget.dock_side(), 2);
    EXPECT_EQ(widget.size(), QSize(18, 56));
    EXPECT_EQ(widget.x() + widget.width() - 1, area.right()) << "Right pill flush with right screen edge";
    EXPECT_TRUE(widget.dock_pill_widget()->isVisible());

    QMouseEvent click_ev(QEvent::MouseButtonPress, QPointF(5, 20), QPointF(5, 20),
                         widget.dock_pill_widget()->mapToGlobal(QPoint(5, 20)),
                         Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(widget.dock_pill_widget(), &click_ev);
    EXPECT_EQ(widget.dock_side(), 0);
    EXPECT_FALSE(widget.is_compact()) << "Detail form preserved after dock-expand cycle";
    auto* detail_card = widget.findChild<QFrame*>("speedFloatCard");
    ASSERT_NE(detail_card, nullptr);
    EXPECT_TRUE(detail_card->isVisible());
    EXPECT_EQ(widget.geometry(), detail_before);
    widget.close();
}

int main(int argc, char** argv)
{
    // Same as clipboard tests: prefer the real platform from the environment (xvfb-run xcb /
    // desktop session); fall back to offscreen with no display - QPalette/QStyle/QSS rendering
    // works under offscreen.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") &&
        qEnvironmentVariableIsEmpty("DISPLAY") &&
        qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);
    falcon::desktop::install_ui_fonts(app);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
