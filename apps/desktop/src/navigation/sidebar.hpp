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

#include <QVector>

#include "../utils/icon_utils.hpp"

namespace falcon::desktop {

/**
 * @brief 侧边导航栏
 *
 * 结构：
 * - 我的下载（标签页：下载中/已完成）
 * - 发现与空间（资源发现、云盘空间、回收站、偏好设置）
 *
 * 全部 6 个导航钮同属一个 exclusive QButtonGroup——任意时刻有且仅有
 * 一个高亮,与内容页一一对应。
 */
class SideBar : public QWidget
{
    Q_OBJECT

public:
    explicit SideBar(QWidget* parent = nullptr);
    ~SideBar() override;

    /** 底部统计卡显示当前活跃任务数(DownloadService stats 推送) */
    void set_queue_count(int count);
    void set_stats_summary(const QString& speed, int active_tasks);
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

    /**
     * @brief Show or hide the whole account group (header + pages).
     *
     * The group covers account, friends, airdrop, share groups and share
     * records.
     */
    void set_account_features_visible(bool visible);

signals:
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
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void setup_ui();
    void dump_nav_geometry();
    void update_download_badge_geometry();
    bool nav_dumped_ = false;
    void create_download_section();
    void create_space_section();
    void create_device_section(QVBoxLayout* layout);
    void create_social_section(QVBoxLayout* layout);
    void create_web_section();
    QPushButton* create_nav_button(const QString& text, icons::Id icon,
                                   QWidget* parent = nullptr);

    // 主布局
    QVBoxLayout* main_layout_;

    // 唯一排他导航组(全部导航钮共用,替代旧的三组互不排他)
    QButtonGroup* nav_group_;

    QLabel* transfer_label_ = nullptr;
    QLabel* my_download_label_;
    QPushButton* downloading_tab_;
    QLabel* download_count_badge_ = nullptr;
    QPushButton* completed_tab_;
    QPushButton* sharing_tab_;

    // 发现与空间区域
    QPushButton* library_button_;
    QPushButton* third_party_button_;
    QPushButton* trash_button_;
    QPushButton* settings_button_;
    QPushButton* share_records_button_ = nullptr;

    // ui-next 新增两组导航按钮（按声明顺序对应 crossDeviceClicked..nasWebClicked）
    QVector<QPushButton*> extra_nav_buttons_;

    QWidget* footer_card_ = nullptr;
    QLabel* footer_value_ = nullptr;
    QLabel* footer_label_ = nullptr;

    // Group containers so a feature flag can hide a whole section, header
    // included, without leaving a bare label behind.
    QWidget* device_group_ = nullptr;
    QWidget* social_group_ = nullptr;
};

} // namespace falcon::desktop
