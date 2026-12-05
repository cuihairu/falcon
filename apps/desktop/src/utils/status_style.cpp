/**
 * @file status_style.cpp
 * @brief Semantic status coloring seam implementation
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "status_style.hpp"

#include <QVariant>

namespace falcon::desktop::semantic {

namespace {

// Snapshot of the last theme application; status_color() reads it so a
// status painted between theme switches still gets the current tint.
ThemeTokens& current_tokens()
{
    static ThemeTokens tokens = tokens_for(ThemeType::Light);
    return tokens;
}

} // namespace

QString status_key(falcon::TaskStatus status)
{
    switch (status) {
        case falcon::TaskStatus::Completed:
            return QStringLiteral("done");
        case falcon::TaskStatus::Failed:
            return QStringLiteral("failed");
        case falcon::TaskStatus::Paused:
        case falcon::TaskStatus::Cancelled:
            return QStringLiteral("warn");
        case falcon::TaskStatus::Downloading:
            return QStringLiteral("running");
        case falcon::TaskStatus::Pending:
        case falcon::TaskStatus::Preparing:
            break;
    }
    return QStringLiteral("idle");
}

QColor status_color(falcon::TaskStatus status)
{
    const ThemeTokens& t = current_tokens();
    switch (status) {
        case falcon::TaskStatus::Completed:
            return t.success;
        case falcon::TaskStatus::Failed:
            return t.danger;
        case falcon::TaskStatus::Paused:
        case falcon::TaskStatus::Cancelled:
            return t.warn;
        case falcon::TaskStatus::Downloading:
            return t.accent;
        case falcon::TaskStatus::Pending:
        case falcon::TaskStatus::Preparing:
            break;
    }
    return t.text_secondary;
}

QColor status_soft_color(falcon::TaskStatus status)
{
    const ThemeTokens& t = current_tokens();
    switch (status) {
        case falcon::TaskStatus::Completed:
            return t.success_soft;
        case falcon::TaskStatus::Failed:
            return t.danger_soft;
        case falcon::TaskStatus::Paused:
        case falcon::TaskStatus::Cancelled:
            return t.warn_soft;
        case falcon::TaskStatus::Downloading:
            return t.accent_soft;
        case falcon::TaskStatus::Pending:
        case falcon::TaskStatus::Preparing:
            break;
    }
    return t.track;
}

falcon::TaskStatus status_from_variant(const QVariant& value)
{
    bool ok = false;
    const int raw = value.toInt(&ok);
    if (!ok || raw < 0 || raw > static_cast<int>(falcon::TaskStatus::Cancelled)) {
        return falcon::TaskStatus::Pending;
    }
    return static_cast<falcon::TaskStatus>(raw);
}

void set_current_tokens(const ThemeTokens& tokens)
{
    current_tokens() = tokens;
}

} // namespace falcon::desktop::semantic
