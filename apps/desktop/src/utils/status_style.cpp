/**
 * @file status_style.cpp
 * @brief Semantic status coloring seam implementation
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "status_style.hpp"

#include <QObject>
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

const ThemeTokens& tokens()
{
    return current_tokens();
}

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
    // 原型 .tag.* 角色色(ui-next 下载表):下载中=info 蓝 / 已暂停=中性灰 /
    // 失败=danger 红 / 已完成=success 绿。此函数只服务表格状态徽标(网格卡
    // 走 status_key + QSS 的 taskStatus 角色,两视图在原型里刻意不同:
    // 卡片「下载中」是纯文字、表格「下载中」是蓝徽标)。
    const ThemeTokens& t = current_tokens();
    switch (status) {
        case falcon::TaskStatus::Completed:
            return t.success;
        case falcon::TaskStatus::Failed:
            return t.danger;
        case falcon::TaskStatus::Paused:
        case falcon::TaskStatus::Cancelled:
            return t.text_secondary;
        case falcon::TaskStatus::Downloading:
            return t.info;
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
            // 原型 .tag.gray 底 = --hover-bg(不是 --track):原型里
            // 表格行悬停也用 --hover-bg,故暂停徽标在悬停行上与行底
            // 同色,是原型自身形态。
            return t.hover_bg;
        case falcon::TaskStatus::Downloading:
            return t.info_soft;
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
