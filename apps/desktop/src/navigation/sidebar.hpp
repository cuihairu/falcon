/**
 * @file sidebar.hpp
 * @brief 侧边导航栏组件（Fluent 风格,单排他导航组）
 * @author Falcon Team
 * @date 2026-04-15
 */

#pragma once

#include <QWidget>
#include <QPushButton>
#include <QLabel>
#include <QVBoxLayout>
#include <QButtonGroup>

#include <QHash>

#include "../utils/icon_utils.hpp"

namespace falcon::desktop {

// Collapsible sections share one exclusive group. Settings and rates stay pinned.
class SideBar : public QWidget
{
    Q_OBJECT

public:
    explicit SideBar(QWidget* parent = nullptr);
    ~SideBar() override;

    void set_rates(const QString& download, const QString& upload);
    void set_upload_count(int count);
    void set_unread_count(int count);
    void set_signed_in(bool signed_in);
    void set_count(const QString& key, int count);
    void select_page(const QString& key);
    void activate_page(const QString& key);
    void set_download_count(int count);
    void set_stats_bar_visible(bool visible);

    /**
     * 下载页签高亮跟随（B20 双向联动：页签 → 侧栏方向）
     * 程序化设置「下载中/已完成」高亮（不触发 clicked，不回流）；
     * @param completed true=高亮「已完成」，false=高亮「下载中」
     */
    void set_active_download_tab(int mode);
    /// Activate the downloading navigation item through its existing page-change signal.
    void activate_downloading_tab();

    /// Activate the resource discovery navigation item through its existing signal.
    void activate_discovery();
    void activate_cloud_page();
    void activate_devices_page();
    void activate_nas_nodes_page();
    void activate_share_records_page();

    /**
     * @brief Show or hide the whole cross-device group (header + pages).
     *
     * The group covers cross-device, NAS and router, and NAS web admin. When
     * hidden, every member is removed from layout so the sidebar collapses
     * the space instead of leaving an empty gap with an orphan header.
     */
    void set_cross_device_visible(bool visible);

    void set_account_features_visible(bool visible);

signals:
    void pageRequested(const QString& key);
    void rateClicked(bool upload);
    /// Right-click on the sidebar rate footer: open Appearance + status position focus (UIP-005)
    void appearanceRequested();
    void cloudClicked();
    void discoveryClicked();
    void trashClicked();
    void settingsClicked();
    void downloadingTabClicked();
    void completedTabClicked();
    void sharingTabClicked();

    // ui-next 新增页面（跨设备与节点 / 账号与分享）
    void crossDeviceClicked();
    void nasNodesClicked();
    void airdropClicked();
    void accountClicked();
    void friendsClicked();
    void shareGroupsClicked();
    void shareRecordsClicked();
    void nasWebClicked();
    void statsClicked();

protected:
    /**
     * 首展后（布局已激活）按需 dump 导航按钮几何——UI 审计/截图自动化的
     * 坐标调试口（FALCON_NAV_DUMP=1），与 FALCON_PROTO_GEOM_DEBUG 同模式，
     * 默认零开销
     */
    void showEvent(QShowEvent* event) override;

private:
    void setup_ui();
    void dump_nav_geometry();
    bool nav_dumped_ = false;
    QWidget* add_section(const QString& key, const QString& title, bool open);
    QPushButton* add_item(QWidget* section, const QString& key, const QString& title,
                          icons::Id icon, void (SideBar::*action)() = nullptr);


    QVBoxLayout* sections_ = nullptr;
    QButtonGroup* nav_group_ = nullptr;
    QHash<QString, QPushButton*> items_;
    QHash<QString, QLabel*> badges_;
    QWidget* footer_card_ = nullptr;
    QLabel* download_rate_ = nullptr;
    QLabel* upload_rate_ = nullptr;
    QWidget* device_group_ = nullptr;
    QWidget* social_group_ = nullptr;
    QWidget* shares_group_ = nullptr;
    bool signed_in_ = false;
    bool account_enabled_ = true;
};

} // namespace falcon::desktop
