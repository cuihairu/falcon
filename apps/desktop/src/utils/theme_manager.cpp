/**
 * @file theme_manager.cpp
 * @brief ThemeManager implementation
 * @author Falcon Team
 * @date 2026-09-17
 */

#include "theme_manager.hpp"

#include "theme_tokens.hpp"
#include "combo_popup_style.hpp"
#include "elevation.hpp"
#include "focus_ring.hpp"
#include "status_style.hpp"
#include "icon_utils.hpp"

#include <QApplication>
#include <QEvent>
#include <QFile>
#include <QGuiApplication>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QStyleHints>
#endif

namespace falcon::desktop {

namespace {

QString load_qss(const QString& qrc_path)
{
    QFile file(qrc_path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        qWarning("ThemeManager: cannot load stylesheet %s", qPrintable(qrc_path));
        return QString();
    }
    return QString::fromUtf8(file.readAll());
}

/**
 * fluent_*.qss files are {{token}} placeholder templates resolved from the
 * ThemeTokens fields (see theme_tokens.hpp). Note that {{surface}} maps to
 * t.card and {{card}} maps to t.card_border, kept for template compatibility.
 */
QString render_qss(QString qss, const ThemeTokens& t)
{
    auto sub = [&qss](const char* placeholder, const QColor& color) {
        qss.replace(QLatin1String(placeholder), color.name(QColor::HexRgb));
    };
    sub("{{window}}", t.window);
    sub("{{surface}}", t.card);
    {
        // UIP-005: prototype "accent 6%" tinted status-bar background,
        // color-mix(in srgb, accent 6%, window) computed in RGB space.
        const auto blend = [](int a, int b, double ratio) {
            return static_cast<int>(a * (1.0 - ratio) + b * ratio + 0.5);
        };
        const QColor status_bg(blend(t.window.red(), t.accent.red(), 0.06),
                               blend(t.window.green(), t.accent.green(), 0.06),
                               blend(t.window.blue(), t.accent.blue(), 0.06));
        sub("{{status_bg}}", status_bg);
    }
    sub("{{card}}", t.card_border);
    sub("{{text}}", t.text);
    sub("{{text_secondary}}", t.text_secondary);
    sub("{{text_disabled}}", t.text_disabled);
    sub("{{input_bg}}", t.input_bg);
    sub("{{divider}}", t.control_border);
    sub("{{divider_weak}}", t.card_border_hover);
    sub("{{surface_deep}}", t.surface_deep);
    sub("{{accent}}", t.accent);
    sub("{{accent_hover}}", t.accent_hover);
    sub("{{accent_pressed}}", t.accent_pressed);
    sub("{{accent_text}}", t.accent_text);
    sub("{{danger}}", t.danger);
    sub("{{danger_pressed}}", t.danger_pressed);
    sub("{{hover_bg}}", t.hover_bg);
    sub("{{primary_disabled_bg}}", t.primary_disabled_bg);
    sub("{{success}}", t.success);
    sub("{{warn}}", t.warn);
    sub("{{info}}", t.info);
    qss.replace(QLatin1String("{{info_soft}}"), t.info_soft.name(QColor::HexArgb));
    sub("{{card_hover}}", t.card_hover);
    sub("{{track}}", t.track);
    // rgba token: hex-argb form keeps the alpha channel through QSS.
    qss.replace(QLatin1String("{{accent_soft}}"), t.accent_soft.name(QColor::HexArgb));
    qss.replace(QLatin1String("{{success_soft}}"), t.success_soft.name(QColor::HexArgb));
    qss.replace(QLatin1String("{{warn_soft}}"), t.warn_soft.name(QColor::HexArgb));
    qss.replace(QLatin1String("{{danger_soft}}"), t.danger_soft.name(QColor::HexArgb));
    // Shape values are substituted as bare numbers; the px unit stays in the
    // QSS template because Qt QSS length values require a unit.
    auto subn = [&qss](const char* placeholder, int value) {
        qss.replace(QLatin1String(placeholder), QString::number(value));
    };
    subn("{{radius_card}}", t.shape.radius_card);
    subn("{{radius_control}}", t.shape.radius_control);
    subn("{{radius_small}}", t.shape.radius_small);
    // Typography and spacing values come from ThemeTypography/ThemeSpacing,
    // with the px unit kept in the QSS template.
    subn("{{font_base}}", t.type.base);
    subn("{{font_secondary}}", t.type.secondary);
    subn("{{font_caption}}", t.type.caption);
    subn("{{font_heading}}", t.type.heading);
    subn("{{font_title}}", t.type.title);
    subn("{{font_display}}", t.type.display);
    subn("{{pad_control_y}}", t.spacing.control_pad_y);
    subn("{{pad_control_x}}", t.spacing.control_pad_x);
    // Resource paths select pre-generated SVG checkbox variants per family
    // and theme (12 variants; identical geometry, family-palette tinting).
    qss.replace(QLatin1String("{{checkbox_checked}}"), t.checkbox_checked);
    qss.replace(QLatin1String("{{checkbox_unchecked}}"), t.checkbox_unchecked);
    qss.replace(QLatin1String("{{combo_arrow}}"), t.combo_arrow);
    return qss;
}

/**
 * Native widgets not covered by QSS (menu arrows, dialog buttons, scroll
 * details) share the same token palette to avoid mixed color schemes.
 */
QPalette palette_for(const ThemeTokens& t)
{
    QPalette pal;
    pal.setColor(QPalette::Window, t.window);
    pal.setColor(QPalette::WindowText, t.text);
    pal.setColor(QPalette::Base, t.card);
    pal.setColor(QPalette::AlternateBase, t.window);
    pal.setColor(QPalette::Text, t.text);
    pal.setColor(QPalette::PlaceholderText, t.text_disabled);
    pal.setColor(QPalette::Button, t.card);
    pal.setColor(QPalette::ButtonText, t.text);
    pal.setColor(QPalette::BrightText, t.text);
    pal.setColor(QPalette::Highlight, t.accent);
    pal.setColor(QPalette::HighlightedText, t.accent_text);
    pal.setColor(QPalette::Link, t.accent);
    pal.setColor(QPalette::ToolTipBase, t.card);
    pal.setColor(QPalette::ToolTipText, t.text);
    pal.setColor(QPalette::Light, t.card);
    pal.setColor(QPalette::Midlight, t.divider);
    pal.setColor(QPalette::Mid, t.divider);
    pal.setColor(QPalette::Dark, t.divider);
    pal.setColor(QPalette::Disabled, QPalette::Window, t.window);
    pal.setColor(QPalette::Disabled, QPalette::WindowText, t.text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::Text, t.text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, t.text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::Base, t.window);
    return pal;
}

} // namespace

ThemeManager::ThemeManager(QObject* parent)
    : QObject(parent)
    // Default to the product default (Warm + Light) so current_theme_ and
    // current_mode_ agree before MainWindow applies QSettings.
    , current_theme_(ThemeType::Light)
    , current_family_(ThemeFamily::Warm)
    , current_mode_(ThemeMode::Light)
{
    // In System mode, platform theme changes arrive as ThemeChange events via
    // the qApp event filter; other modes skip re-resolution.
    if (QApplication* app = qApp) {
        app->installEventFilter(this);
        connect(app, &QApplication::focusChanged, this,
                [this](QWidget*, QWidget* current) { update_focus_ring(current); });
    }
}

ThemeManager::~ThemeManager()
{
    delete focus_ring_.data();
}

void ThemeManager::update_focus_ring(QWidget* focused)
{
    if (focus_ring_) {
        focus_ring_->retire();
        focus_ring_.clear();
    }
    if (auto* target = FocusRing::target(focused)) {
        focus_ring_ = new FocusRing(target, tokens_for(current_family_, current_theme_));
    }
}

void ThemeManager::set_theme(ThemeType theme)
{
    const bool changed = current_theme_ != theme;
    current_theme_ = theme;
    apply_stylesheet();
    if (changed) {
        emit theme_changed(theme);
    }
}

void ThemeManager::toggle_theme()
{
    set_theme(current_theme_ == ThemeType::Light ? ThemeType::Dark : ThemeType::Light);
}

void ThemeManager::set_theme_mode(ThemeMode mode)
{
    current_mode_ = mode;
    // Resolve the target theme and skip re-application when unchanged.
    const ThemeType resolved =
        mode == ThemeMode::System ? detect_system_theme()
                                  : (mode == ThemeMode::Dark ? ThemeType::Dark
                                                             : ThemeType::Light);
    if (resolved != current_theme_) {
        set_theme(resolved);
    }
}

ThemeType ThemeManager::detect_system_theme()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // Qt 6.5+ exposes the platform colorScheme (Windows/macOS/Linux).
    const QStyleHints* hints = QGuiApplication::styleHints();
    if (hints && hints->colorScheme() == Qt::ColorScheme::Dark) {
        return ThemeType::Dark;
    }
    return ThemeType::Light;
#else
    // Qt < 6.5 has no colorScheme: fall back to the system window luminance.
    return QApplication::palette().color(QPalette::Window).lightness() < 128
        ? ThemeType::Dark
        : ThemeType::Light;
#endif
}

bool ThemeManager::eventFilter(QObject* watched, QEvent* event)
{
    Q_UNUSED(watched)
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // System theme change: only re-resolve in System mode; set_theme updates
    // current_theme_ before apply_stylesheet so equal-value checks avoid recursion.
    if (event && event->type() == QEvent::ThemeChange &&
        current_mode_ == ThemeMode::System) {
        const ThemeType detected = detect_system_theme();
        if (detected != current_theme_) {
            set_theme(detected);
        }
    }
#endif
    return QObject::eventFilter(watched, event);
}

void ThemeManager::set_family(ThemeFamily family)
{
    const bool changed = current_family_ != family;
    if (!changed && !qApp->styleSheet().isEmpty() &&
        qApp->styleSheet() == stylesheet(current_theme_)) return;
    current_family_ = family;
    // Drop both theme caches when the family changes.
    light_cache_.clear();
    dark_cache_.clear();
    apply_stylesheet();
    if (changed) {
        emit family_changed(family);
    }
}

QString ThemeManager::stylesheet(ThemeType theme) const
{
    // One cache per theme; set_family() clears them on family changes.
    const char* qrc_path = theme == ThemeType::Light
                               ? ":/styles/fluent_light.qss"
                               : ":/styles/fluent_dark.qss";
    QString& cache = theme == ThemeType::Light ? light_cache_ : dark_cache_;
    if (cache.isEmpty()) {
        cache = render_qss(load_qss(QLatin1String(qrc_path)), tokens_for(current_family_, theme));
    }
    return cache;
}

void ThemeManager::apply_stylesheet()
{
    switch_timer_.begin();
    // Fusion base: consistent cross-platform widget rendering with QPalette tokens.
    // With QSS installed Qt exposes an unnamed QStyleSheetStyle proxy.
    // Reinstalling Fusion here would repolish every widget twice.
    if (qApp->styleSheet().isEmpty() &&
        qApp->style()->objectName().compare(QLatin1String("fusion"), Qt::CaseInsensitive) != 0) {
        qApp->setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    }
    const ThemeTokens tokens = tokens_for(current_family_, current_theme_);
    icons::set_current_theme(current_theme_);
    icons::set_current_family(current_family_);
    qApp->setPalette(palette_for(tokens));
    switch_timer_.mark_palette_done();
    semantic::set_current_tokens(tokens);
    const auto sheet = stylesheet(current_theme_);
    if (qApp->styleSheet() != sheet) {
        // Reset to a clean Fusion base before Qt rebuilds QStyleSheetStyle so
        // the popup proxy is installed exactly once between the stylesheet layers.
        qApp->setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
        qApp->setStyleSheet(sheet);
        ComboPopupStyle::install();
    }
    switch_timer_.mark_stylesheet_done();
    // Elevation shadows live outside QSS (no box-shadow support); recolor
    // every widget registered via elevation::apply() to the new tokens.
    elevation::sync_all(tokens);
    update_focus_ring(QApplication::focusWidget());
    last_switch_timing_ = switch_timer_.finish();
}

QString ThemeManager::theme_name(ThemeType theme)
{
    switch (theme) {
        case ThemeType::Light:
            return tr("亮色");
        case ThemeType::Dark:
            return tr("暗色");
    }
    return QString();
}

QString ThemeManager::family_name(ThemeFamily family)
{
    switch (family) {
        case ThemeFamily::Warm:
            return tr("暖橙（默认）");
        case ThemeFamily::Cold:
            return tr("冷蓝");
        case ThemeFamily::Graphite:
            return tr("石墨绿");
        case ThemeFamily::Violet:
            return tr("紫罗兰");
        case ThemeFamily::Teal:
            return tr("青碧");
        case ThemeFamily::Rose:
            return tr("玫红");
        case ThemeFamily::Amber:
            return tr("琥珀");
    }
    return QString();
}

QString ThemeManager::mode_name(ThemeMode mode)
{
    switch (mode) {
        case ThemeMode::Light:
            return tr("浅色");
        case ThemeMode::Dark:
            return tr("深色");
        case ThemeMode::System:
            return tr("跟随系统");
    }
    return QString();
}

} // namespace falcon::desktop
