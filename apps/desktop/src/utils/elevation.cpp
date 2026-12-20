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

// Tier geometry from the prototype stylesheet box-shadow pool, tuned up
// to a visible float after the real-screenshot reviews (2026-12-05 third
// round: the literal --shadow "0 1px 3px" at alpha 0.07 reads as nothing
// under Qt's blur distribution; fourth round pushed blur/dy further after
// the enlarged tiers still read as flat in the six-shot capture):
//   Card    <- .q-swatch drag ghost "0 2px 12px" scaled up ~1.5x (blur 18
//              dy 3) so a single card floats off the page background
//   Raised  <- .modal "0 24px 60px" condensed for in-window heroes
//              (blur 60 dy 24 would clip at layout edges)
//   Popover <- --shadow-pop "0 12px 40px" scaled up (blur 56 dy 16)
ShadowSpec spec_for(Level level)
{
    switch (level) {
        case Level::Card:
            return {18, 3};
        case Level::Raised:
            return {36, 10};
        case Level::Popover:
            return {56, 16};
    }
    return {18, 3};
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
    // QGraphicsDropShadowEffect captures the widget's rendered source.  Plain
    // QWidget instances may otherwise keep the default rectangular backing
    // store even when their QSS background has rounded corners, which leaves
    // a square gray fringe below card corners.
    widget->setAttribute(Qt::WA_StyledBackground, true);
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
