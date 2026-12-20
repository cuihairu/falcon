/**
 * @file lan_resource_policy_test.cpp
 * @brief LAN-005：局域网资源页的发布/授权/撤权边界。
 *
 * 可见性判定必须同时满足：显式发布、同网段、未撤销、未过期、持有组或设备
 * 授权。本地文件存在、收藏、下载记录不构成发布；离组与撤权必须立即消失。
 */

#include <QCoreApplication>
#include <QSettings>
#include <QTemporaryDir>

#include <algorithm>

#include <gtest/gtest.h>

#include "services/local_store.hpp"

namespace falcon::desktop {
namespace {

LanResource make_resource(const QString& id, const QString& network,
                          const QStringList& groups = {},
                          const QStringList& devices = {})
{
    LanResource resource;
    resource.id = id;
    resource.title = QStringLiteral("设计资料");
    resource.path = QStringLiteral("/tmp/design.zip");
    resource.owner = QStringLiteral("owner-device");
    resource.network_id = network;
    resource.allowed_groups = groups;
    resource.allowed_devices = devices;
    resource.explicitly_published = true;
    resource.created_at = 1000;
    return resource;
}

LanResourceViewer make_viewer(const QString& network = QStringLiteral("lan-a"))
{
    LanResourceViewer viewer;
    viewer.network_id = network;
    viewer.device_id = QStringLiteral("viewer-device");
    viewer.profile_id = QStringLiteral("viewer-profile");
    viewer.now = 2000;
    return viewer;
}

} // namespace

TEST(LanResourcePolicy, OnlyExplicitPublishedAuthorizedResourcesAreVisible)
{
    auto viewer = make_viewer();
    viewer.group_ids = {QStringLiteral("group-1")};

    auto draft = make_resource(QStringLiteral("draft"), QStringLiteral("lan-a"));
    draft.explicitly_published = false;
    EXPECT_EQ(evaluate_lan_resource_access(draft, viewer),
              LanResourceAccess::NotPublished);

    auto other_network = make_resource(QStringLiteral("other"), QStringLiteral("lan-b"),
                                       {QStringLiteral("group-1")});
    EXPECT_EQ(evaluate_lan_resource_access(other_network, viewer),
              LanResourceAccess::WrongNetwork);

    auto no_grant = make_resource(QStringLiteral("no-grant"), QStringLiteral("lan-a"),
                                  {QStringLiteral("group-9")}, {QStringLiteral("device-9")});
    EXPECT_EQ(evaluate_lan_resource_access(no_grant, viewer),
              LanResourceAccess::NoGrant);

    auto group_grant = make_resource(QStringLiteral("group"), QStringLiteral("lan-a"),
                                     {QStringLiteral("group-1")});
    auto device_grant = make_resource(QStringLiteral("device"), QStringLiteral("lan-a"),
                                      {}, {QStringLiteral("viewer-device")});
    EXPECT_TRUE(is_lan_resource_visible(group_grant, viewer));
    EXPECT_TRUE(is_lan_resource_visible(device_grant, viewer));

    const auto visible = visible_lan_resources(
        {draft, other_network, no_grant, group_grant, device_grant}, viewer);
    ASSERT_EQ(visible.size(), 2);
    EXPECT_EQ(visible.at(0).id, QStringLiteral("group"));
    EXPECT_EQ(visible.at(1).id, QStringLiteral("device"));
}

TEST(LanResourcePolicy, LeavingGroupAndRevocationRemoveAccess)
{
    auto viewer = make_viewer();
    viewer.group_ids = {QStringLiteral("group-1")};
    auto resource = make_resource(QStringLiteral("revoked"), QStringLiteral("lan-a"),
                                  {QStringLiteral("group-1")});
    ASSERT_TRUE(is_lan_resource_visible(resource, viewer));

    viewer.group_ids.clear();
    EXPECT_EQ(evaluate_lan_resource_access(resource, viewer), LanResourceAccess::NoGrant);
    EXPECT_FALSE(is_lan_resource_visible(resource, viewer));

    viewer.group_ids = {QStringLiteral("group-1")};
    resource.revoked = true;
    EXPECT_EQ(evaluate_lan_resource_access(resource, viewer), LanResourceAccess::Revoked);
    EXPECT_FALSE(is_lan_resource_visible(resource, viewer));
}

TEST(LanResourcePolicy, ExpiryIsEnforcedWithoutSendingRemoteCommands)
{
    auto viewer = make_viewer();
    auto resource = make_resource(QStringLiteral("expired"), QStringLiteral("lan-a"),
                                  {}, {QStringLiteral("viewer-profile")});
    resource.expires_at = 2000;
    EXPECT_EQ(evaluate_lan_resource_access(resource, viewer), LanResourceAccess::Expired);

    resource.expires_at = 2001;
    EXPECT_TRUE(is_lan_resource_visible(resource, viewer));
}

TEST(LanResourcePolicy, StoreUpsertAndRevokeKeepTombstone)
{
    auto& store = LocalStore::instance();
    const QString id = QStringLiteral("lan-store-test");
    auto resource = make_resource(id, QStringLiteral("lan-a"),
                                  {QStringLiteral("group-1")});
    ASSERT_TRUE(store.upsert_lan_resource(resource));

    auto stored = store.lan_resources();
    auto found = std::find_if(stored.cbegin(), stored.cend(),
                              [&](const LanResource& item) { return item.id == id; });
    ASSERT_NE(found, stored.cend());
    EXPECT_TRUE(found->explicitly_published);
    EXPECT_FALSE(found->revoked);

    resource.title = QStringLiteral("设计资料 v2");
    ASSERT_TRUE(store.upsert_lan_resource(resource));
    stored = store.lan_resources();
    EXPECT_EQ(std::count_if(stored.cbegin(), stored.cend(),
                            [&](const LanResource& item) { return item.id == id; }), 1);

    ASSERT_TRUE(store.revoke_lan_resource(id));
    stored = store.lan_resources();
    found = std::find_if(stored.cbegin(), stored.cend(),
                         [&](const LanResource& item) { return item.id == id; });
    ASSERT_NE(found, stored.cend());
    EXPECT_TRUE(found->revoked);
    EXPECT_FALSE(is_lan_resource_visible(*found, make_viewer()));
}

} // namespace falcon::desktop

int main(int argc, char** argv)
{
    QTemporaryDir config_root;
    if (!config_root.isValid()) return 1;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("FalconTeam"));
    QCoreApplication::setApplicationName(QStringLiteral("LanResourcePolicyTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config_root.path());
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
