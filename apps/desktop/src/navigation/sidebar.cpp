/**
 * @file sidebar.cpp
 * @brief Sidebar implementation (Fluent style)
 * @author Falcon Team
 * @date 2026-04-15
 */

#include "sidebar.hpp"

#include "utils/icon_utils.hpp"

#include <QSettings>
#include <QShowEvent>
#include <QScrollBar>
#include <QTimer>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QScrollArea>
#include <QButtonGroup>
#include <QFrame>
#include <QToolButton>

namespace falcon::desktop {

namespace {
constexpr int kSideBarWidth = 196;
void set_nav_icon(QPushButton* button, icons::Id icon, bool selected)
{
    const icons::ColorRole role = selected ? icons::ColorRole::Accent
                                           : icons::ColorRole::TextSecondary;
    button->setIcon(icons::themed(icon, role));
}
} // namespace

SideBar::SideBar(QWidget* parent)
    : QWidget(parent)
    , nav_group_(new QButtonGroup(this))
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
    using Id = icons::Id;
    setFixedWidth(kSideBarWidth);
    setObjectName("sideBar");
    // Plain QWidget does not paint stylesheet borders unless styled background
    // is enabled; the prototype's 1px sidebar divider depends on this attribute.
    setAttribute(Qt::WA_StyledBackground, true);
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 9, 1, 12);
    root->setSpacing(6);
    auto* scroll = new QScrollArea(this);
    scroll->setObjectName("sideBarScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidgetResizable(true);
    auto* navigation = new QWidget;
    navigation->setObjectName("sideBarNavigation");
    sections_ = new QVBoxLayout(navigation);
    sections_->setContentsMargins(12, 1, 12, 4);
    sections_->setSpacing(6);
    sections_->setAlignment(Qt::AlignTop);
    scroll->setWidget(navigation);
    root->addWidget(scroll, 1);

    auto* downloads = add_section("downloads", tr("我的下载"), true);
    add_item(downloads, "download-card", tr("下载任务"), Id::Download, &SideBar::downloadingTabClicked);
    add_item(downloads, "completed", tr("已完成"), Id::CheckCircle, &SideBar::completedTabClicked);

    // Asset view is a first-level group beside the download task flow.
    auto* resources = add_section("resources", tr("我的资源"), true);
    add_item(resources, "my-library", tr("全部资源"), Id::Folder);
    add_item(resources, "cinema", tr("片库海报墙"), Id::Play);

    auto* uploads = add_section("uploads", tr("我的上传"), true);
    add_item(uploads, "uploading", tr("上传任务"), Id::Upload, &SideBar::sharingTabClicked);
    add_item(uploads, "upload-history", tr("上传历史"), Id::History);

    shares_group_ = add_section("shares", tr("我的分享"), true);
    add_item(shares_group_, "share-management", tr("分享管理"), Id::Link);
    add_item(shares_group_, "airdrop", tr("隔空传送"), Id::QrCode, &SideBar::airdropClicked);
    add_item(shares_group_, "share-groups", tr("分享组"), Id::Users, &SideBar::shareGroupsClicked);
    add_item(shares_group_, "share-records", tr("分享记录"), Id::History, &SideBar::shareRecordsClicked);

    auto* space = add_section("space", tr("发现与空间"), true);
    add_item(space, "discovery", tr("资源搜索"), Id::Search, &SideBar::discoveryClicked);
    add_item(space, "sniff", tr("资源嗅探"), Id::Compass);
    add_item(space, "cloud", tr("云盘空间"), Id::Cloud, &SideBar::cloudClicked);

    device_group_ = add_section("devices", tr("设备与节点"), true);
    device_group_->setObjectName("sideBarDeviceGroup");
    add_item(device_group_, "nearby", tr("附近设备"), Id::Nearby);
    add_item(device_group_, "lan-resources", tr("局域网资源"), Id::Server);
    add_item(device_group_, "cross-device", tr("配对与同步"), Id::Devices, &SideBar::crossDeviceClicked);
    add_item(device_group_, "nas-nodes", tr("存储节点"), Id::Server, &SideBar::nasNodesClicked);

    // ui-next 分组顺序：我的账号 → 我的主页 → 我的关注 → 我的收藏 → 消息 → 我的好友
    social_group_ = add_section("social", tr("账号与社交"), false);
    social_group_->setObjectName("sideBarSocialGroup");
    add_item(social_group_, "account", tr("我的账号"), Id::User, &SideBar::accountClicked);
    add_item(social_group_, "profile", tr("我的主页"), Id::User);
    add_item(social_group_, "following", tr("我的关注"), Id::Users);
    add_item(social_group_, "favorites", tr("我的收藏"), Id::Star);
    add_item(social_group_, "messages", tr("消息"), Id::Message);
    add_item(social_group_, "friends", tr("我的好友"), Id::Users, &SideBar::friendsClicked);
    set_signed_in(false);

    // Utility entries stay pinned at the bottom, separated from primary navigation
    // by a horizontal rule and from each other by a thin vertical divider.
    auto* pinned = new QWidget(this);
    pinned->setObjectName("sideBarPinned");
    auto* bottom = new QVBoxLayout(pinned);
    bottom->setContentsMargins(12, 5, 12, 0);
    bottom->setSpacing(8);
    auto* pinned_row = new QWidget(pinned);
    pinned_row->setObjectName("sideBarPinnedRow");
    auto* pinned_layout = new QHBoxLayout(pinned_row);
    pinned_layout->setContentsMargins(0, 0, 0, 0);
    pinned_layout->setSpacing(2);
    add_item(pinned_row, "recycle", tr("回收站"), Id::Trash, &SideBar::trashClicked);
    auto* divider = new QFrame(pinned_row);
    divider->setObjectName("sideBarPinnedDivider");
    divider->setFrameShape(QFrame::VLine);
    divider->setFixedSize(1, 16);
    pinned_layout->addWidget(divider);
    add_item(pinned_row, "settings", tr("设置"), Id::Settings, &SideBar::settingsClicked);
    pinned_layout->setStretch(0, 1);
    pinned_layout->setStretch(2, 1);
    bottom->addWidget(pinned_row);
    footer_card_ = new QWidget(pinned);
    footer_card_->setObjectName("sideBarFooter");
    auto* rates = new QVBoxLayout(footer_card_);
    rates->setContentsMargins(0, 7, 0, 0);
    rates->setSpacing(0);
    const auto rate = [this, rates](bool upload) {
        auto* button = new QPushButton(upload ? tr("上传") : tr("下载"), footer_card_);
        button->setObjectName("transferRate");
        button->setIcon(icons::themed(upload ? Id::Upload : Id::Download,
            upload ? icons::ColorRole::Success : icons::ColorRole::Accent));
        button->setIconSize(QSize(15, 15));
        button->setToolTip(upload ? tr("调整上传限速") : tr("调整下载限速"));
        button->setCursor(Qt::PointingHandCursor);
        auto* row = new QHBoxLayout(button);
        row->setContentsMargins(0, 0, 8, 0);
        auto* value = new QLabel("0 B/s", button);
        value->setObjectName("rateValue");
        value->setAttribute(Qt::WA_TransparentForMouseEvents);
        row->addStretch();
        row->addWidget(value);
        rates->addWidget(button);
        connect(button, &QPushButton::clicked, this, [this, upload] { emit rateClicked(upload); });
        return value;
    };
    download_rate_ = rate(false);
    upload_rate_ = rate(true);
    // UIP-005: prototype speed-area context menu opens Appearance with the
    // status-position segmented control focused (prototype app.js:793).
    footer_card_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(footer_card_, &QWidget::customContextMenuRequested, this, [this](const QPoint&) {
        emit appearanceRequested();
    });
    bottom->addWidget(footer_card_);
    root->addWidget(pinned);
    items_.value("download-card")->setChecked(true);
}

QWidget* SideBar::add_section(const QString& key, const QString& title, bool open)
{
    auto* section = new QWidget;
    auto* layout = new QVBoxLayout(section);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* header = new QPushButton(title, section);
    header->setObjectName("navSection");
    header->setCheckable(true);
    header->setCursor(Qt::PointingHandCursor);
    const auto pref = QStringLiteral("desktop/nav/") + key;
    auto* arrow = new QToolButton(header);
    arrow->setObjectName("navSectionArrow");
    arrow->setAttribute(Qt::WA_TransparentForMouseEvents);
    arrow->setAutoRaise(true);
    arrow->setFixedSize(20, 20);
    arrow->setIconSize(QSize(14, 14));
    auto* row = new QHBoxLayout(header);
    row->setContentsMargins(0, 0, 10, 0);
    row->addStretch();
    row->addWidget(arrow);
    auto* entries = new QWidget(section);
    auto* list = new QVBoxLayout(entries);
    list->setContentsMargins(0, 0, 0, 0);
    list->setSpacing(0);
    layout->addWidget(header);
    layout->addWidget(entries);
    sections_->addWidget(section);
    const auto sync = [arrow, entries](bool expanded) {
        arrow->setIcon(icons::themed(expanded ? icons::Id::ChevronDown
                                              : icons::Id::ChevronRight,
                                     icons::ColorRole::TextSecondary));
        entries->setVisible(expanded);
    };
    header->setChecked(QSettings().value(pref, open).toBool());
    sync(header->isChecked());
    connect(header, &QPushButton::toggled, entries, sync);
    connect(header, &QPushButton::clicked, this, [pref](bool expanded) {
        QSettings().setValue(pref, expanded);
    });
    return section;
}

QPushButton* SideBar::add_item(QWidget* section, const QString& key, const QString& title,
                              icons::Id icon, void (SideBar::*action)())
{
    auto* header = section->findChild<QPushButton*>("navSection", Qt::FindDirectChildrenOnly);
    auto* host = header ? section->layout()->itemAt(1)->widget() : section;
    auto* button = new QPushButton(title, host);
    button->setObjectName("navTab");
    button->setProperty("screen", key);
    button->setCheckable(true);
    button->setCursor(Qt::PointingHandCursor);
    button->setIconSize(QSize(17, 17));
    set_nav_icon(button, icon, false);
    connect(button, &QPushButton::toggled, button, [button, icon](bool active) {
        set_nav_icon(button, icon, active);
    });
    if (key == "download-card" || key == "uploading" || key == "messages" ||
        key == "following" || key == "favorites") {
        auto* layout = new QHBoxLayout(button);
        layout->setContentsMargins(0, 0, 9, 0);
        auto* badge = new QLabel(button);
        badge->setObjectName("navBadge");
        badge->setAlignment(Qt::AlignCenter);
        badge->setMinimumWidth(20);
        badge->setFixedHeight(18);
        badge->setAttribute(Qt::WA_TransparentForMouseEvents);
        badge->hide();
        layout->addStretch();
        layout->addWidget(badge);
        badges_.insert(key, badge);
    }
    nav_group_->addButton(button);
    host->layout()->addWidget(button);
    items_.insert(key, button);
    if (action) connect(button, &QPushButton::clicked, this, action);
    else connect(button, &QPushButton::clicked, this, [this, key] { emit pageRequested(key); });
    return button;
}

void SideBar::select_page(const QString& key)
{
    auto* item = items_.value(key);
    if (key == "plugins" || (key == "messages" && (!account_enabled_ || !signed_in_))) {
        nav_group_->setExclusive(false);
        if (auto* checked = nav_group_->checkedButton()) checked->setChecked(false);
        nav_group_->setExclusive(true);
        return;
    }
    if (!item) return;
    if (auto* header = item->parentWidget()->parentWidget()->findChild<QPushButton*>(
            "navSection", Qt::FindDirectChildrenOnly)) {
        header->setChecked(true);
    }
    item->setChecked(true);
}

void SideBar::activate_page(const QString& key)
{
    auto* item = items_.value(key);
    if (!item) return;
    select_page(key);
    if (item->isVisibleTo(this)) item->click();
}

void SideBar::set_count(const QString& key, int count)
{
    auto* badge = badges_.value(key);
    if (!badge) return;
    badge->setText(QString::number(count));
    badge->setVisible(count > 0);
}

void SideBar::set_download_count(int count) { set_count("download-card", count); }
void SideBar::set_upload_count(int count) { set_count("uploading", count); }
void SideBar::set_unread_count(int count) { set_count("messages", count); }

void SideBar::set_rates(const QString& download, const QString& upload)
{
    download_rate_->setText(download);
    upload_rate_->setText(upload);
}

void SideBar::set_stats_bar_visible(bool visible) { footer_card_->setVisible(visible); }
void SideBar::set_active_download_tab(int mode)
{
    select_page(mode == 1 ? "completed" : mode == 2 ? "uploading" : "download-card");
}
void SideBar::activate_downloading_tab() { activate_page("download-card"); }
void SideBar::activate_discovery() { activate_page("discovery"); }
void SideBar::activate_cloud_page() { activate_page("cloud"); }
void SideBar::activate_devices_page() { activate_page("cross-device"); }
void SideBar::activate_nas_nodes_page() { activate_page("nas-nodes"); }
void SideBar::activate_share_records_page() { activate_page("share-records"); }
void SideBar::set_cross_device_visible(bool visible)
{
    // UIP-001: align prototype featDevices (app.js wireFeature only hides cross-device / nas-nodes),
    // nearby devices, LAN resources and group header stay visible (group container not hidden)
    device_group_->setVisible(true);
    if (auto* cross = items_.value("cross-device")) cross->setVisible(visible);
    if (auto* nas = items_.value("nas-nodes")) nas->setVisible(visible);
}
void SideBar::set_account_features_visible(bool visible)
{
    account_enabled_ = visible;
    // UIP-002: align prototype featAccount (app.js wireFeature) - keep My Shares group and Share Management,
    // only switch airdrop / share-groups / share-records three items
    shares_group_->setVisible(true);
    if (auto* airdrop = items_.value("airdrop")) airdrop->setVisible(visible);
    if (auto* groups = items_.value("share-groups")) groups->setVisible(visible);
    if (auto* records = items_.value("share-records")) records->setVisible(visible);
    // 关注与收藏位于「账号与社交」分组（组随登录态整体显隐），此处仅需
    // 在账号功能关闭但已登录的边界情形下兜底隐藏。
    if (auto* following = items_.value("following")) following->setVisible(visible);
    if (auto* favorites = items_.value("favorites")) favorites->setVisible(visible);
    social_group_->setVisible(visible && signed_in_);
}
void SideBar::set_signed_in(bool signed_in)
{
    signed_in_ = signed_in;
    social_group_->setVisible(account_enabled_ && signed_in_);
}

} // namespace falcon::desktop
