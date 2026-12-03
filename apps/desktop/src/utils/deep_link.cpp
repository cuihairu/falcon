/**
 * @file deep_link.cpp
 * @brief falcon:// 深链参数提取
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "deep_link.hpp"

#include <QUrl>
#include <QUrlQuery>

namespace falcon::desktop {

QString falcon_deep_link_url(const QString& falcon_url)
{
    const QUrl u(falcon_url);
    if (!u.isValid()) {
        return {};
    }
    const QUrlQuery q(u);
    return q.queryItemValue("url", QUrl::FullyDecoded);
}

}  // namespace falcon::desktop
