/**
 * @file sidebar.cpp
 * @brief Sidebar implementation (Fluent style)
 * @author Falcon Team
 * @date 2026-04-15
 */

#include "sidebar.hpp"

#include "../utils/icon_utils.hpp"

#include <QShowEvent>
#include <QTimer>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QScrollArea>
#include <QButtonGroup>
#include <QFrame>

namespace falcon::desktop {

namespace {
constexpr int kSideBarWidth = 196;
constexpr int kSectionSpacing = 6;
constexpr int kItemSpacing = 0;

QWidget* create_tagged_section_label(const QString& title, const QString& tag,
                                     QWidget* parent)
{
    auto* header = new QWidget(parent);
    auto* layout = new QHBoxLayout(header);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto* title_label = new QLabel(title, header);
    title_label->setObjectName("sectionLabel");
    layout->addWidget(title_label);

    auto* tag_label = new QLabel(tag, header);
    tag_label->setObjectName("sectionTag");
    tag_label->setAlignment(Qt::AlignCenter);
    layout->addWidget(tag_label);
    layout->addStretch(1);
    return header;
}

void set_nav_icon(QPushButton* button, icons::Id icon, bool selected)
{
    const icons::ColorRole role = selected ? icons::ColorRole::Accent
                                           : icons::ColorRole::TextSecondary;
    button->setIcon(icons::themed(icon, role));
}
} // namespace

SideBar::SideBar(QWidget* parent)
    : QWidget(parent)
    , main_layout_(nullptr)
    , nav_group_(new QButtonGroup(this))
    , downloading_tab_(nullptr)
    , completed_tab_(nullptr)
    , library_button_(nullptr)
    , third_party_button_(nullptr)
    , trash_button_(nullptr)
    , settings_button_(nullptr)
{
    nav_group_->setExclusive(true);
    setup_ui();
}

void SideBar::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // UI 审计/截图自动化的坐标调试口：FALCON_NAV_DUMP=1 时首展后延时打印
    // 每个导航按钮的窗口坐标，供 xdotool 精确点击。延时因首展时刻布局
    // 尚未 polish（QSS 字号/尺寸未落地），同步读几何会拿到过期值
    if (!nav_dumped_ && qEnvironmentVariableIsSet("FALCON_NAV_DUMP")) {
        nav_dumped_ = true;
        QTimer::singleShot(600, this, &SideBar::dump_nav_geometry);
    }
}

void SideBar::dump_nav_geometry()
{
    for (QPushButton* button : findChildren<QPushButton*>()) {
        if (button->objectName() != QLatin1String("navTab")) {
            continue;
        }
        const QRect rect = button->rect();
        const QPoint top_left = button->mapTo(window(), rect.topLeft());
        qInfo("NAVDUMP %s %d %d", qPrintable(button->text()),
              top_left.x() + rect.width() / 2, top_left.y() + rect.height() / 2);
    }
}

SideBar::~SideBar() = default;

void SideBar::setup_ui()
{
    setFixedWidth(kSideBarWidth);
    setObjectName("sideBar");

    auto* sidebar_layout = new QVBoxLayout(this);
    sidebar_layout->setContentsMargins(0, 0, 1, 0);
    sidebar_layout->setSpacing(0);
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName("sideBarScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidgetResizable(true);
    auto* navigation = new QWidget(scroll);
    navigation->setObjectName("sideBarNavigation");
    main_layout_ = new QVBoxLayout(navigation);
    main_layout_->setContentsMargins(12, 14, 12, 8);
    scroll->setWidget(navigation);
    sidebar_layout->addWidget(scroll, 1);
    main_layout_->setSpacing(kSectionSpacing);

    create_download_section();
    main_layout_->addSpacing(8);

    transfer_label_ = new QLabel(tr("发现与空间"), this);
    transfer_label_->setObjectName("sectionLabel");
    main_layout_->addWidget(transfer_label_);

    create_space_section();

    device_group_ = new QWidget(this);
    device_group_->setObjectName(QStringLiteral("sideBarDeviceGroup"));
    auto* device_group_layout = new QVBoxLayout(device_group_);
    device_group_layout->setContentsMargins(0, 0, 0, 0);
    device_group_layout->setSpacing(0);
    // Leading spacing lives INSIDE the group so hiding the group collapses
    // its gap too — no doubled spacing or orphan gaps stay behind.
    device_group_layout->addSpacing(8);
    device_group_layout->addWidget(
        create_tagged_section_label(tr("跨设备与节点"), tr("物"), device_group_));
    create_device_section(device_group_layout);
    main_layout_->addWidget(device_group_);

    social_group_ = new QWidget(this);
    social_group_->setObjectName(QStringLiteral("sideBarSocialGroup"));
    auto* social_group_layout = new QVBoxLayout(social_group_);
    social_group_layout->setContentsMargins(0, 0, 0, 0);
    social_group_layout->setSpacing(0);
    social_group_layout->addSpacing(8);
    social_group_layout->addWidget(
        create_tagged_section_label(tr("账号与分享"), tr("人"), social_group_));
    create_social_section(social_group_layout);
    main_layout_->addWidget(social_group_);

    main_layout_->addSpacing(8);
    auto* system_label = new QLabel(tr("系统"), this);
    system_label->setObjectName("sectionLabel");
    main_layout_->addWidget(system_label);
    settings_button_ = create_nav_button(tr("偏好设置"), icons::Id::Settings);
    main_layout_->addWidget(settings_button_);
    connect(settings_button_, &QPushButton::clicked, this,
            &SideBar::settingsClicked);

    main_layout_->addSpacing(8);
    auto* web_label = new QLabel(tr("Web 端"), this);
    web_label->setObjectName("sectionLabel");
    main_layout_->addWidget(web_label);
    create_web_section();

    main_layout_->addStretch();

    auto* footer_button = new QPushButton(this);
    footer_card_ = footer_button;
    footer_card_->setObjectName("sideBarFooter");
    footer_button->setFlat(true);
    footer_button->setCursor(Qt::PointingHandCursor);
    footer_button->setFocusPolicy(Qt::NoFocus);
    connect(footer_button, &QPushButton::clicked, this, &SideBar::statsClicked);
    auto* footer_layout = new QVBoxLayout(footer_card_);
    footer_layout->setContentsMargins(10, 9, 10, 8);
    footer_layout->setSpacing(4);

    footer_value_ = new QLabel(tr("0"), footer_card_);
    footer_value_->setObjectName("sidebarStatValue");
    footer_layout->addWidget(footer_value_);

    footer_label_ = new QLabel(tr("当前活跃任务"), footer_card_);
    footer_label_->setObjectName("sidebarStatLabel");
    footer_layout->addWidget(footer_label_);

    main_layout_->addWidget(footer_card_);
}

void SideBar::set_queue_count(int count)
{
    if (footer_value_) {
        footer_value_->setText(QString::number(count));
    }
}

void SideBar::set_stats_summary(const QString& speed, int active_tasks)
{
    if (footer_value_) {
        footer_value_->setText(speed);
    }
    if (footer_label_) {
        footer_label_->setText(tr("%1 个活跃任务").arg(active_tasks));
    }
}

void SideBar::set_stats_bar_visible(bool visible)
{
    if (footer_card_) {
        footer_card_->setVisible(visible);
    }
}

void SideBar::set_download_count(int count)
{
    if (!download_count_badge_) {
        return;
    }
    download_count_badge_->setText(QString::number(std::max(0, count)));
    download_count_badge_->setVisible(count > 0);
    update_download_badge_geometry();
}

void SideBar::update_download_badge_geometry()
{
    if (!downloading_tab_ || !download_count_badge_) {
        return;
    }
    download_count_badge_->move(
        downloading_tab_->width() - download_count_badge_->width() - 8,
        (downloading_tab_->height() - download_count_badge_->height()) / 2);
}

bool SideBar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == downloading_tab_ && event->type() == QEvent::Resize) {
        update_download_badge_geometry();
    }
    return QWidget::eventFilter(watched, event);
}

void SideBar::set_active_download_tab(int mode)
{
    if (!downloading_tab_ || !completed_tab_ || !sharing_tab_) {
        return;
    }
    // QSignalBlocker + 双向显式 setChecked：程序化高亮不触发 clicked
    // （本类两个信号源），不回流 MainWindow；两个都显式设置，不依赖
    // QButtonGroup 排他行为在信号阻断下的具体实现
    const QSignalBlocker block_downloading(downloading_tab_);
    const QSignalBlocker block_completed(completed_tab_);
    const QSignalBlocker block_sharing(sharing_tab_);
    downloading_tab_->setChecked(mode == 0);
    completed_tab_->setChecked(mode == 1);
    sharing_tab_->setChecked(mode == 2);
    set_nav_icon(downloading_tab_, icons::Id::Download, mode == 0);
    set_nav_icon(completed_tab_, icons::Id::CheckCircle, mode == 1);
    set_nav_icon(sharing_tab_, icons::Id::Upload, mode == 2);
}

void SideBar::activate_downloading_tab()
{
    if (downloading_tab_) {
        downloading_tab_->click();
    }
}

void SideBar::activate_discovery()
{
    if (library_button_) {
        library_button_->click();
    }
}

void SideBar::activate_cloud_page()
{
    if (third_party_button_) {
        third_party_button_->click();
    }
}

void SideBar::activate_devices_page()
{
    if (extra_nav_buttons_.size() > 0) {
        extra_nav_buttons_.at(0)->click();
    }
}

void SideBar::activate_nas_nodes_page()
{
    if (extra_nav_buttons_.size() > 1) {
        extra_nav_buttons_.at(1)->click();
    }
}

void SideBar::activate_share_records_page()
{
    if (share_records_button_) {
        share_records_button_->click();
    }
}

QPushButton* SideBar::create_nav_button(const QString& text, icons::Id icon,
                                        QWidget* parent)
{
    auto* button = new QPushButton(text, parent != nullptr ? parent : this);
    button->setObjectName("navTab");
    button->setCheckable(true);
    button->setIconSize(QSize(17, 17));
    set_nav_icon(button, icon, false);
    connect(button, &QPushButton::toggled, button, [button, icon](bool selected) {
        set_nav_icon(button, icon, selected);
    });
    nav_group_->addButton(button);
    return button;
}

void SideBar::create_download_section()
{
    my_download_label_ = new QLabel(tr("我的下载"), this);
    my_download_label_->setObjectName("sectionLabel");
    main_layout_->addWidget(my_download_label_);

    auto* tabs_layout = new QVBoxLayout();
    tabs_layout->setSpacing(kItemSpacing);
    main_layout_->addLayout(tabs_layout);

    downloading_tab_ = create_nav_button(tr("下载中"), icons::Id::Download);
    download_count_badge_ = new QLabel(QStringLiteral("0"), downloading_tab_);
    download_count_badge_->setObjectName("navBadge");
    download_count_badge_->setAlignment(Qt::AlignCenter);
    download_count_badge_->setFixedSize(20, 18);
    download_count_badge_->setAttribute(Qt::WA_TransparentForMouseEvents);
    downloading_tab_->installEventFilter(this);
    downloading_tab_->setChecked(true);
    tabs_layout->addWidget(downloading_tab_);
    connect(downloading_tab_, &QPushButton::clicked, this, &SideBar::downloadingTabClicked);

    completed_tab_ = create_nav_button(tr("已完成"), icons::Id::CheckCircle);
    tabs_layout->addWidget(completed_tab_);
    connect(completed_tab_, &QPushButton::clicked, this, &SideBar::completedTabClicked);

    sharing_tab_ = create_nav_button(tr("分享中"), icons::Id::Upload);
    tabs_layout->addWidget(sharing_tab_);
    connect(sharing_tab_, &QPushButton::clicked, this, &SideBar::sharingTabClicked);
}

void SideBar::create_space_section()
{
    auto* tools_layout = new QVBoxLayout();
    tools_layout->setSpacing(kItemSpacing);
    main_layout_->addLayout(tools_layout);

    library_button_ = create_nav_button(tr("资源发现"), icons::Id::Compass);
    tools_layout->addWidget(library_button_);
    connect(library_button_, &QPushButton::clicked, this, &SideBar::discoveryClicked);

    third_party_button_ = create_nav_button(tr("云盘空间"), icons::Id::Cloud);
    tools_layout->addWidget(third_party_button_);
    connect(third_party_button_, &QPushButton::clicked, this, &SideBar::cloudClicked);

    trash_button_ = create_nav_button(tr("回收站"), icons::Id::Trash);
    tools_layout->addWidget(trash_button_);
    connect(trash_button_, &QPushButton::clicked, this, &SideBar::trashClicked);
}

void SideBar::create_device_section(QVBoxLayout* layout)
{
    auto* cross = create_nav_button(tr("跨设备"), icons::Id::Devices, device_group_);
    layout->addWidget(cross);
    extra_nav_buttons_ << cross;
    connect(cross, &QPushButton::clicked, this, &SideBar::crossDeviceClicked);

    auto* nas = create_nav_button(tr("NAS 与路由"), icons::Id::Server,
                                  device_group_);
    layout->addWidget(nas);
    extra_nav_buttons_ << nas;
    connect(nas, &QPushButton::clicked, this, &SideBar::nasNodesClicked);
}

void SideBar::create_social_section(QVBoxLayout* layout)
{
    auto* account = create_nav_button(tr("账号"), icons::Id::User, social_group_);
    layout->addWidget(account);
    extra_nav_buttons_ << account;
    connect(account, &QPushButton::clicked, this, &SideBar::accountClicked);

    auto* friends = create_nav_button(tr("好友"), icons::Id::Users, social_group_);
    layout->addWidget(friends);
    extra_nav_buttons_ << friends;
    connect(friends, &QPushButton::clicked, this, &SideBar::friendsClicked);

    auto* airdrop = create_nav_button(tr("隔空传送"), icons::Id::QrCode,
                                      social_group_);
    layout->addWidget(airdrop);
    extra_nav_buttons_ << airdrop;
    connect(airdrop, &QPushButton::clicked, this, &SideBar::airdropClicked);

    auto* groups = create_nav_button(tr("分享组"), icons::Id::Users,
                                      social_group_);
    layout->addWidget(groups);
    extra_nav_buttons_ << groups;
    connect(groups, &QPushButton::clicked, this, &SideBar::shareGroupsClicked);

    share_records_button_ = create_nav_button(tr("分享记录"), icons::Id::History,
                                              social_group_);
    layout->addWidget(share_records_button_);
    extra_nav_buttons_ << share_records_button_;
    connect(share_records_button_, &QPushButton::clicked, this,
            &SideBar::shareRecordsClicked);
}

void SideBar::create_web_section()
{
    auto* nas_web = create_nav_button(tr("NAS Web 管理"), icons::Id::Server,
                                      device_group_);
    // NAS Web 管理 belongs to the 跨设备与节点 feature group (it opens the
    // NAS admin surface), so hiding the group hides it too. Reparent the
    // button into the group container the same way as the sections above.
    if (device_group_ != nullptr) {
        if (auto* group_layout = device_group_->layout()) {
            // QLayout has no addSpacing(); use a concrete QWidget spacer.
            auto* gap = new QWidget(device_group_);
            gap->setFixedHeight(8);
            group_layout->addWidget(gap);
            group_layout->addWidget(nas_web);
        }
    } else {
        main_layout_->addWidget(nas_web);
    }
    extra_nav_buttons_ << nas_web;
    connect(nas_web, &QPushButton::clicked, this, &SideBar::nasWebClicked);
}

void SideBar::set_cross_device_visible(bool visible)
{
    if (device_group_ != nullptr) {
        device_group_->setVisible(visible);
    }
}

void SideBar::set_account_features_visible(bool visible)
{
    if (social_group_ != nullptr) {
        social_group_->setVisible(visible);
    }
}

} // namespace falcon::desktop
