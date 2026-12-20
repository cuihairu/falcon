#include "lan_resource_policy.hpp"

#include <QDateTime>
#include <QSet>
#include <algorithm>

namespace falcon::desktop {
namespace {

bool contains_identity(const QStringList& values, const QString& value)
{
    return !value.isEmpty() && values.contains(value);
}

bool has_grant(const LanResource& resource, const LanResourceViewer& viewer)
{
    // Owner is an implicit grant, but only after publication / network /
    // revocation / expiry gates have passed.
    if (!viewer.device_id.isEmpty() && resource.owner == viewer.device_id) return true;
    if (!viewer.profile_id.isEmpty() && resource.owner == viewer.profile_id) return true;

    const QSet<QString> viewer_groups(viewer.group_ids.cbegin(), viewer.group_ids.cend());
    for (const auto& group : resource.allowed_groups) {
        if (viewer_groups.contains(group)) return true;
    }
    if (contains_identity(resource.allowed_devices, viewer.device_id)) return true;
    if (contains_identity(resource.allowed_devices, viewer.profile_id)) return true;
    return false;
}

} // namespace

LanResourceAccess evaluate_lan_resource_access(const LanResource& resource,
                                               const LanResourceViewer& viewer)
{
    if (!resource.explicitly_published) return LanResourceAccess::NotPublished;
    if (resource.revoked) return LanResourceAccess::Revoked;

    const QString network = resource.network_id.trimmed();
    const QString viewer_network = viewer.network_id.trimmed();
    if (network.isEmpty() || viewer_network.isEmpty() || network != viewer_network) {
        return LanResourceAccess::WrongNetwork;
    }

    const qint64 now = viewer.now > 0 ? viewer.now : QDateTime::currentSecsSinceEpoch();
    if (resource.expires_at > 0 && now >= resource.expires_at) {
        return LanResourceAccess::Expired;
    }

    return has_grant(resource, viewer) ? LanResourceAccess::Visible
                                       : LanResourceAccess::NoGrant;
}

bool is_lan_resource_visible(const LanResource& resource,
                             const LanResourceViewer& viewer)
{
    return evaluate_lan_resource_access(resource, viewer) == LanResourceAccess::Visible;
}

QVector<LanResource> visible_lan_resources(const QVector<LanResource>& resources,
                                           const LanResourceViewer& viewer)
{
    QVector<LanResource> out;
    out.reserve(resources.size());
    for (const auto& resource : resources) {
        if (is_lan_resource_visible(resource, viewer)) out.append(resource);
    }
    return out;
}

QString lan_resource_access_label(LanResourceAccess access)
{
    switch (access) {
    case LanResourceAccess::Visible: return QStringLiteral("可访问");
    case LanResourceAccess::NotPublished: return QStringLiteral("未显式发布");
    case LanResourceAccess::Revoked: return QStringLiteral("已撤权");
    case LanResourceAccess::WrongNetwork: return QStringLiteral("跨网段");
    case LanResourceAccess::Expired: return QStringLiteral("已过期");
    case LanResourceAccess::NoGrant: return QStringLiteral("无访问权限");
    }
    return QStringLiteral("不可访问");
}

} // namespace falcon::desktop
