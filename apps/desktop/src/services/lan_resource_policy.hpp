#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

namespace falcon::desktop {

/** 局域网资源公告的本地镜像。
 *
 * LAN-005 的核心不变式：只有 explicitly_published 且未撤销、未过期，
 * 并且当前浏览身份位于同一网段且持有明确授权的资源才可见。
 * 「存在本地文件」本身不构成发布；收藏、下载记录、分享记录也不构成授权。
 */
struct LanResource {
    QString id;
    QString title;
    QString path;
    QString url;
    QString owner;
    QString network_id;
    QStringList allowed_groups;
    QStringList allowed_devices;
    bool explicitly_published = false;
    bool revoked = false;
    qint64 expires_at = 0;
    qint64 created_at = 0;
};

/** 当前浏览身份。device_id / profile_id 都可以命中设备授权；
 *  group_ids 必须来自当前仍在组内的有效成员关系。 */
struct LanResourceViewer {
    QString network_id;
    QString device_id;
    QString profile_id;
    QStringList group_ids;
    qint64 now = 0;
};

enum class LanResourceAccess {
    Visible,
    NotPublished,
    Revoked,
    WrongNetwork,
    Expired,
    NoGrant,
};

LanResourceAccess evaluate_lan_resource_access(const LanResource& resource,
                                               const LanResourceViewer& viewer);
bool is_lan_resource_visible(const LanResource& resource,
                             const LanResourceViewer& viewer);
QVector<LanResource> visible_lan_resources(const QVector<LanResource>& resources,
                                           const LanResourceViewer& viewer);
QString lan_resource_access_label(LanResourceAccess access);

} // namespace falcon::desktop
