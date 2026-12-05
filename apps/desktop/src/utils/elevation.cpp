/**
 * @file elevation.cpp
 * @brief Elevation shadow system implementation
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "elevation.hpp"

#include <QApplication>
#include <QGraphicsDropShadowEffect>
#include <QVariant>
#include <QWidget>

namespace falcon::desktop::elevation {

namespace {

// Dynamic property marking widgets that carry an elevation tier; lets
// sync_all() find them via QApplication::allWidgets() without keeping a
// registry that would leak stale QPointers as pages/cards are rebuilt.
constexpr const char* kLevelProperty = "falconElevationLevel";

struct ShadowSpec {
    int blur_radius;
    int y_offset;
};

// Geometry converts the prototype stylesheet box-shadow values 1:1
// (CSS "x-offset y-offset blur-radius" -> Qt blurRadius/x/y):
//   Card    <- --shadow      "0 1px 3px"   (layer 1 of the two-layer card shadow)
//   Raised  <- .modal        "0 24px 60px"
//   Popover <- --shadow-pop  "0 12px 40px"
ShadowSpec spec_for(Level level)
{
    switch (level) {
        case Level::Card:
            return {3, 1};
        case Level::Raised:
            return {60, 24};
        case Level::Popover:
            return {40, 12};
    }
    return {3, 1};
}

QColor color_for(Level level, const ThemeTokens& tokens)
{
    switch (level) {
        case Level::Card:
            return tokens.shadow_card;
        case Level::Raised:
            return tokens.shadow_raised;
        case Level::Popover:
            return tokens.shadow_pop;
    }
    return tokens.shadow_card;
}

// Tokens of the most recent theme application; apply() uses them so a
// widget constructed between theme switches (grid cards are rebuilt on
// every refresh) still gets the current tint, not a startup default.
ThemeTokens& current_tokens()
{
    static ThemeTokens tokens = tokens_for(ThemeType::Light);
    return tokens;
}

} // namespace

void apply(QWidget* widget, Level level)
{
    if (widget == nullptr) {
        return;
    }
    widget->setProperty(kLevelProperty, static_cast<int>(level));

    auto* effect = new QGraphicsDropShadowEffect(widget);
    const ShadowSpec spec = spec_for(level);
    effect->setBlurRadius(spec.blur_radius);
    effect->setXOffset(0);
    effect->setYOffset(spec.y_offset);
    effect->setColor(color_for(level, current_tokens()));
    widget->setGraphicsEffect(effect);
}

void sync_all(const ThemeTokens& tokens)
{
    current_tokens() = tokens;
    const QWidgetList widgets = QApplication::allWidgets();
    for (QWidget* widget : widgets) {
        const QVariant level = widget->property(kLevelProperty);
        if (!level.isValid()) {
            continue;
        }
        auto* effect =
            qobject_cast<QGraphicsDropShadowEffect*>(widget->graphicsEffect());
        if (effect != nullptr) {
            effect->setColor(color_for(static_cast<Level>(level.toInt()), tokens));
        }
    }
}

} // namespace falcon::desktop::elevation
