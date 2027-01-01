/**
 * @file device_pages.cpp
 * @brief ui-next 设备域页面实现（真实 LocalStore 数据）
 */

#include "device_pages.hpp"

#include "services/local_store.hpp"
#include "services/nas_console_policy.hpp"
#include "widgets/proto_widgets.hpp"
#include "widgets/ui_components.hpp"

#include <QCheckBox>
#include <QDesktopServices>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QTableWidget>
#include <QFrame>
#include <QMessageBox>
#include <QInputDialog>
#include <QSet>
#include <QSysInfo>
#include <QUrl>
#include <algorithm>

namespace falcon::desktop::proto {
namespace {

const char* kSyncKeyProperty = "falcon_sync_key";
const char* kIdProperty = "falcon_item_id";

/** NasNode → 云存储连接配置（NAS-004/005/008）。旧记录把 Bucket 逗号拼入
 *  region；读取时兼容旧格式，新记录优先使用独立的 bucket 字段。 */
CloudStorageConfig nas_node_to_config(const NasNode& node)
{
    CloudStorageConfig config;
    config.name = node.id;
    config.protocol = node.protocol.toLower();
    config.endpoint = node.endpoint;
    config.access_key = node.access_key;
    config.secret_key = node.secret_key;
    const QStringList legacy_region_bucket = node.region.split(QLatin1Char(','));
    config.region = legacy_region_bucket.value(0).trimmed();
    config.bucket = !node.bucket.trimmed().isEmpty()
                        ? node.bucket.trimmed()
                        : (legacy_region_bucket.size() > 1
                               ? legacy_region_bucket.value(1).trimmed()
                               : legacy_region_bucket.value(0).trimmed());
    if (config.protocol != QStringLiteral("s3")) {
        config.bucket.clear();
    }
    return config;
}

/** 一行带开关的同步项（key 用于写回 LocalStore） */
QWidget* sync_row(const QString& title, const QString& desc, bool on,
                  const QString& key, QWidget* parent)
{
    auto* toggle = new ui::SwitchButton(parent);
    toggle->setChecked(on);
    toggle->setProperty(kSyncKeyProperty, key);
    return setting_row(title, desc, toggle, parent);
}

/** 节点卡网格（自适应列数） */
QWidget* card_grid(const QVector<QWidget*>& cards, int columns, QWidget* parent)
{
    auto* grid = new QWidget(parent);
    auto* layout = new QGridLayout(grid);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    const int cols = columns > 0 ? columns : 2;
    for (int i = 0; i < cards.size(); ++i) {
        layout->addWidget(cards.at(i), i / cols, i % cols);
    }
    return grid;
}

/** 带删除按钮的节点卡（「移除」入卡内底部行，对齐原型 .n-foot） */
QWidget* removable_node_card(icons::Id icon, const QString& name,
                             const QString& subtitle, const QString& status, bool status_ok,
                             const QStringList& capabilities, const QString& footer,
                             const QString& id, QObject* receiver, const char* member,
                             QWidget* parent)
{
    auto* host = new QWidget(parent);
    auto* layout = new QVBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* remove = new QPushButton(QObject::tr("移除"), host);
    remove->setObjectName("nodeFootButton");
    remove->setProperty("dangerRole", true);
    remove->setProperty(kIdProperty, id);
    QObject::connect(remove, SIGNAL(clicked()), receiver, member);
    auto* actions = new QWidget(host);
    auto* actions_layout = new QHBoxLayout(actions);
    actions_layout->setContentsMargins(0, 0, 0, 0);
    actions_layout->addWidget(remove);
    layout->addWidget(node_card(icon, name, subtitle, status, status_ok,
                                capabilities, footer, host, actions));
    return host;
}

} // namespace

// ============================================================
// 跨设备
// ============================================================
CrossDevicePage::CrossDevicePage(QWidget* parent)
    : ProtoPage(parent)
{
    set_header(tr("配对与同步"), {});
    connect(add_header_button(tr("连接设备")), &QPushButton::clicked, this, &CrossDevicePage::on_pair_clicked);
    refresh();
}

void CrossDevicePage::refresh()
{
    clear_content();
    build_content();
}

void CrossDevicePage::set_paired_devices(const QVector<PairedDevice>& devices)
{
    paired_devices_ = devices;
    paired_devices_injected_ = true;
    refresh();
}

QVector<PairedDevice> CrossDevicePage::effective_paired_devices() const
{
    return paired_devices_injected_ ? paired_devices_ : LocalStore::instance().paired_devices();
}

void CrossDevicePage::build_content()
{
    const SyncSettings sync = LocalStore::instance().sync_settings();
    auto* content = content_layout();

    auto* sync_card = section_card(tr("同步内容"), this);
    auto* sync_layout = qobject_cast<QVBoxLayout*>(sync_card->layout());
    // Prototype order: friend messages / download history / cross-device
    // clipboard first; the remaining options collapse under "其他同步选项".
    sync_layout->addWidget(sync_row(tr("好友消息"), tr("端到端同步，不经过服务器"),
                                    sync.friend_messages, QStringLiteral("friend_messages"), sync_card));
    sync_layout->addWidget(sync_row(tr("下载记录"), tr("下载中/已完成列表在多设备保持一致"),
                                    sync.download_history, QStringLiteral("download_history"), sync_card));
    sync_layout->addWidget(sync_row(tr("跨设备剪贴板"), tr("在一台设备复制，另一台直接粘贴"),
                                    sync.clipboard, QStringLiteral("clipboard"), sync_card));
    auto* other_toggle = new QPushButton(tr("其他同步选项 ▸"), sync_card);
    other_toggle->setObjectName("syncOtherOptionsToggle");
    other_toggle->setCheckable(true);
    other_toggle->setFlat(true);
    other_toggle->setCursor(Qt::PointingHandCursor);
    auto* other_body = new QWidget(sync_card);
    other_body->setObjectName("syncOtherOptionsBody");
    auto* other_layout = new QVBoxLayout(other_body);
    other_layout->setContentsMargins(0, 0, 0, 0);
    other_layout->setSpacing(12);
    other_layout->addWidget(sync_row(tr("个人词库"), tr("输入习惯与自定义词条跨设备共享"),
                                     sync.dictionary, QStringLiteral("dictionary"), other_body));
    other_layout->addWidget(sync_row(tr("常用语"), tr("常用短语与快捷回复同步"),
                                     sync.phrases, QStringLiteral("phrases"), other_body));
    // Qt-only Airdrop switch sits at the bottom of the collapsed area.
    other_layout->addWidget(sync_row(tr("隔空传送"), tr("在设备间快速传文件与链接"),
                                     sync.airdrop, QStringLiteral("airdrop"), other_body));
    other_body->setVisible(false);
    connect(other_toggle, &QPushButton::toggled, this,
            [other_toggle, other_body](bool on) {
                other_body->setVisible(on);
                other_toggle->setText(on ? tr("其他同步选项 ▾") : tr("其他同步选项 ▸"));
            });
    sync_layout->addWidget(other_toggle);
    sync_layout->addWidget(other_body);
    // 统一连接同步开关（用 property 区分，避免五个重复槽）
    for (QCheckBox* box : sync_card->findChildren<QCheckBox*>()) {
        connect(box, &QCheckBox::toggled, this, &CrossDevicePage::on_sync_toggled);
    }


    auto* devices_card = section_card(tr("设备配对"), this);
    auto* devices_layout = qobject_cast<QVBoxLayout*>(devices_card->layout());
    QVector<QWidget*> device_cards;

    // 本机卡（用真实平台信息，非假数据）
    const QString platform = QSysInfo::productType() == QStringLiteral("windows")
        ? tr("Windows")
        : QSysInfo::productType() == QStringLiteral("osx")
            ? tr("macOS") : tr("Linux");
    device_cards << node_card(icons::Id::Devices, tr("本机 · %1").arg(platform),
                              tr("当前设备 · Falcon 0.1.0"), tr("在线"), true, {},
                              tr("匹配码在「展示传送码」中生成"), devices_card);

    const QVector<PairedDevice> devices = effective_paired_devices();
    if (devices.isEmpty()) {
        auto* empty = new QLabel(tr("暂无已配对设备，点击页头「匹配码配对」添加。"), devices_card);
        empty->setObjectName("summaryCaption");
        devices_layout->addWidget(empty);
    } else {
        for (const PairedDevice& device : devices) {
            device_cards << removable_node_card(
                icons::Id::User, device.name,
                device.platform.isEmpty() ? tr("配对设备") : device.platform,
                device.online ? tr("在线") : tr("离线"), device.online,
                {}, format_timestamp(device.paired_at), device.id,
                this, SLOT(on_remove_device()), devices_card);
        }
    }
    devices_layout->addWidget(card_grid(device_cards, 2, devices_card));
    auto* show_code = new QPushButton(tr("展示配对码"), devices_card);
    show_code->setObjectName("downloadBatchButton");
    connect(show_code, &QPushButton::clicked, this, &CrossDevicePage::on_generate_code);
    devices_layout->addWidget(show_code, 0, Qt::AlignLeft);
    content->addWidget(devices_card);
    content->addWidget(sync_card);

    auto* airdrop_card = section_card(tr("隔空传送 · 与跨设备共用同一串码"), this);
    auto* airdrop_layout = qobject_cast<QVBoxLayout*>(airdrop_card->layout());
    auto* grid = new QGridLayout();
    grid->setSpacing(12);
    // 同 airdrop 页发送卡：走主题图标版 action_card（40×40 accent-soft 图标盘 +
    // 尾端 chevron），字符 glyph ▦/⌗ 是退役前形态
    grid->addWidget(action_card(icons::Id::QrCode, tr("生成传送码"),
                                tr("展示二维码 + 6 位码，对方扫一下即可收文件"),
                                airdrop_card, this, SLOT(on_generate_code())), 0, 0);
    grid->addWidget(action_card(icons::Id::Scan, tr("扫码 / 输入对方的码"),
                                tr("扫二维码更快，或手动输入对方给的 6 位码"),
                                airdrop_card, this, SLOT(on_pair_clicked())), 0, 1);
    airdrop_layout->addLayout(grid);
    content->addWidget(airdrop_card);
    content->addWidget(notice(tr("配对记录与同步选项保存在本机，尚未连接跨设备同步服务。"), this));
}

void CrossDevicePage::on_generate_code() { emit show_code_requested(); }
void CrossDevicePage::on_pair_clicked() { emit pair_code_requested(); }

void CrossDevicePage::set_account_state(bool enabled, bool signed_in)
{
    account_enabled_ = enabled;
    account_signed_in_ = signed_in;
}

void CrossDevicePage::on_sync_toggled(bool checked)
{
    auto* box = qobject_cast<QCheckBox*>(sender());
    if (!box) {
        return;
    }
    const QString key = box->property(kSyncKeyProperty).toString();
    if (key == QLatin1String("friend_messages") && checked
        && !(account_enabled_ && account_signed_in_)) {
        // README: friend-message sync stays off until sign-in plus explicit
        // opt-in, so revert the switch and surface the login flow.
        const QSignalBlocker blocker(box);
        box->setChecked(false);
        emit login_requested();
        return;
    }
    if (!key.isEmpty()) {
        LocalStore::instance().set_sync_enabled(key, checked);
    }
}

void CrossDevicePage::on_remove_device()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button) {
        return;
    }
    const QString id = button->property(kIdProperty).toString();
    // UIP-027: delegate to MainWindow when external handler enabled so daemon
    // mode calls falcon.pairRemoveDevice instead of local-only fake removal.
    if (property("externalRemoveHandler").toBool()) {
        emit remove_device_requested(id);
    } else {
        LocalStore::instance().remove_paired_device(id);
    }
    refresh();
}

QString CrossDevicePage::sync_key_for(QObject* sender) const
{
    auto* box = qobject_cast<QCheckBox*>(sender);
    return box ? box->property(kSyncKeyProperty).toString() : QString();
}

// ============================================================
// NAS 与路由
// ============================================================
NasNodesPage::NasNodesPage(QWidget* parent,
                           QSharedPointer<StorageService> storage_service)
    : ProtoPage(parent)
    , storage_service_(storage_service
                           ? storage_service
                           : QSharedPointer<StorageService>(new StorageService(this)))
{
    set_header(tr("存储节点"), {});
    // Only one primary header action (prototype); the web console entry is a
    // secondary button.
    connect(add_header_small_button(tr("Web 管理"), icons::Id::Globe), &QPushButton::clicked, this, &NasNodesPage::web_requested);
    auto* add_button = add_header_button(tr("添加节点"), icons::Id::Plus);
    connect(add_button, &QPushButton::clicked, this, &NasNodesPage::on_add_node_clicked);
    // 真实连接测试回传（NAS-004/005）：结论入 test_results_，卡片状态回显
    connect(storage_service_.get(), &StorageService::connection_tested,
            this, &NasNodesPage::on_connection_tested);
    refresh();
}

void NasNodesPage::refresh()
{
    clear_content();
    build_content();
}

void NasNodesPage::build_content()
{
    auto* content = content_layout();
    auto* nodes_card = section_card(QString(), this);
    auto* nodes_layout = qobject_cast<QVBoxLayout*>(nodes_card->layout());
    const QVector<NasNode> nodes = LocalStore::instance().nas_nodes();
    if (nodes.isEmpty()) {
        auto* empty = new QLabel(tr("暂无节点，点击右上角「添加节点」创建。"), nodes_card);
        empty->setObjectName("summaryCaption");
        nodes_layout->addWidget(empty);
    } else {
        // 连接测试结论 → 卡片状态文案（NAS-004/005）
        auto status_display = [this](const NasNode& node) -> QPair<QString, bool> {
            const QString result = test_results_.value(node.id);
            if (result == QStringLiteral("connected")) {
                return {tr("连接成功"), true};
            }
            if (result == QStringLiteral("auth_rejected")) {
                return {tr("认证失败"), false};
            }
            if (result == QStringLiteral("unreachable")) {
                return {tr("不可达/超时"), false};
            }
            if (result == QStringLiteral("failed")) {
                return {tr("测试失败"), false};
            }
            if (result == QStringLiteral("testing")) {
                return {tr("测试中…"), true};
            }
            return {node.online ? tr("在线") : tr("未连接"), node.online};
        };

        QVector<QWidget*> cards;
        for (const NasNode& node : nodes) {
            const QPair<QString, bool> status = status_display(node);
            auto* host = new QWidget(nodes_card);
            auto* layout = new QVBoxLayout(host);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(8);
            // 原型 .n-foot：操作钮并入卡内底部行左端，「添加于」落右端
            auto* actions_row = new QWidget;
            auto* actions = new QHBoxLayout(actions_row);
            actions->setContentsMargins(0, 0, 0, 0);
            actions->setSpacing(6);
            auto* browse = new QPushButton(tr("打开目录"), actions_row);
            browse->setObjectName("nodeFootButton");
            browse->setProperty(kIdProperty, node.id);
            browse->setEnabled(storage_service_->test_connection_supported(node.protocol));
            if (browse->isEnabled()) {
                connect(browse, &QPushButton::clicked,
                        this, &NasNodesPage::on_browse_node);
            }
            browse->setToolTip(browse->isEnabled()
                                   ? tr("跳转云盘页浏览该节点远端目录")
                                   : tr("该协议暂不支持目录浏览（当前支持 WebDAV/S3/SFTP/SMB）"));
            actions->addWidget(browse);
            if (node.protocol.compare(QLatin1String("FalconDaemon"),
                                      Qt::CaseInsensitive) == 0) {
                // Falcon Daemon 节点：下发任务由节点侧 daemon 执行
                auto* dispatch = new QPushButton(tr("下发任务"), actions_row);
                dispatch->setObjectName("nodeFootButton");
                dispatch->setProperty(kIdProperty, node.id);
                connect(dispatch, &QPushButton::clicked,
                        this, &NasNodesPage::on_dispatch_node);
                dispatch->setToolTip(tr("向该节点下发下载任务（URL + 保存目录），"
                                        "由节点侧 daemon 执行，桌面退出不中断"));
                actions->addWidget(dispatch);
                auto* tasks = new QPushButton(tr("任务面板"), actions_row);
                tasks->setObjectName("nodeFootButton");
                tasks->setProperty(kIdProperty, node.id);
                connect(tasks, &QPushButton::clicked,
                        this, &NasNodesPage::on_open_tasks_node);
                tasks->setToolTip(tr("查看/暂停/继续/移除该节点上的任务；"
                                     "每次请求携带本机设备签名声明，"
                                     "未授权设备将被远端拒绝"));
                actions->addWidget(tasks);
                auto* console = new QPushButton(tr("打开控制台"), actions_row);
                console->setObjectName("nodeFootButton");
                console->setProperty(kIdProperty, node.id);
                connect(console, &QPushButton::clicked, this, &NasNodesPage::web_requested);
                actions->addWidget(console);
            }
            auto* test = new QPushButton(tr("测试连接"), actions_row);
            test->setObjectName("nodeFootButton");
            test->setProperty(kIdProperty, node.id);
            test->setEnabled(storage_service_->test_connection_supported(node.protocol));
            if (test->isEnabled()) {
                connect(test, &QPushButton::clicked,
                        this, &NasNodesPage::on_test_node_connection);
            }
            test->setToolTip(test->isEnabled()
                                 ? tr("对配置执行真实连接探活（成功/认证失败/超时可区分）")
                                 : tr("该协议暂不支持真实连接测试（当前支持 WebDAV/S3/SFTP/SMB）"));
            actions->addWidget(test);
            auto* remove = new QPushButton(tr("移除"), actions_row);
            remove->setObjectName("nodeFootButton");
            remove->setProperty("dangerRole", true);
            remove->setProperty(kIdProperty, node.id);
            connect(remove, &QPushButton::clicked, this, &NasNodesPage::on_remove_node);
            actions->addWidget(remove);
            actions->addStretch();
            layout->addWidget(node_card(
                icons::Id::Server, node.name,
                node.protocol.isEmpty() ? tr("存储节点") : node.protocol + (node.endpoint.isEmpty() ? QString() : QStringLiteral(" · ") + node.endpoint),
                status.first, status.second,
                node.capabilities, tr("添加于 %1").arg(format_timestamp(node.added_at)),
                host, actions_row));
            cards << host;
        }
        // 原型 .node-grid = auto-fill minmax(240px,1fr)，桌面宽 3 列；但实卡
        // 底行是 4 个操作钮 + 「添加于」说明（最小宽 ~400px），3 列会横向
        // 溢出（原型卡只带 1-2 个钮），故生产固定 2 列——todo 差异 22 已记
        nodes_layout->addWidget(card_grid(cards, 2, nodes_card));
    }
    content->addWidget(nodes_card);

    auto* native_card = section_card(tr("原生安装（后续阶段）"), this);
    auto* native_layout = qobject_cast<QVBoxLayout*>(native_card->layout());
    auto* desc = new QLabel(tr("Falcon 可直接装到 NAS / 路由，作为常驻节点："
                               "飞牛 / 群晖用 Docker Compose，OpenWrt 用 opkg + LuCI 入口。"
                               "Web 管理界面先做「任务 + 存储 + 配对」最小集，默认只监听局域网。"), native_card);
    desc->setObjectName("summaryCaption");
    desc->setWordWrap(true);
    native_layout->addWidget(desc);
    native_layout->addWidget(flow_steps(
        QStringList() << tr("桌面端下发任务") << tr("NAS 版 Falcon 落盘到本地硬盘") << tr("桌面端关机仍持续下载"),
        native_card));
    content->addWidget(native_card);
}

void NasNodesPage::on_add_node_clicked() { emit add_node_requested(); }

void NasNodesPage::on_remove_node()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button) {
        return;
    }
    LocalStore::instance().remove_nas_node(button->property(kIdProperty).toString());
    test_results_.remove(button->property(kIdProperty).toString());
    refresh();
}

void NasNodesPage::on_test_node_connection()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button) {
        return;
    }
    const QString id = button->property(kIdProperty).toString();
    NasNode node;
    for (const NasNode& entry : LocalStore::instance().nas_nodes()) {
        if (entry.id == id) {
            node = entry;
            break;
        }
    }
    if (node.id.isEmpty()) {
        return;
    }

    const CloudStorageConfig config = nas_node_to_config(node);

    test_results_[id] = QStringLiteral("testing");
    refresh();
    storage_service_->test_connection(config);
}

void NasNodesPage::on_browse_node()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button == nullptr) {
        return;
    }
    const QString id = button->property(kIdProperty).toString();
    for (const NasNode& entry : LocalStore::instance().nas_nodes()) {
        if (entry.id == id) {
            // 主窗口切云盘页直连并浏览该节点远端目录（NAS-008）
            emit browse_node_requested(nas_node_to_config(entry));
            return;
        }
    }
}

void NasNodesPage::on_dispatch_node()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button == nullptr) {
        return;
    }
    const QString id = button->property(kIdProperty).toString();
    for (const NasNode& entry : LocalStore::instance().nas_nodes()) {
        if (entry.id == id) {
            // 主窗口弹下发对话框并经 RPC 提交该节点 daemon（NAS-009）
            emit dispatch_task_requested(entry);
            return;
        }
    }
}

void NasNodesPage::on_open_tasks_node()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (button == nullptr) {
        return;
    }
    const QString id = button->property(kIdProperty).toString();
    for (const NasNode& entry : LocalStore::instance().nas_nodes()) {
        if (entry.id == id) {
            // Open the node task panel (NAS-014)
            emit open_tasks_requested(entry);
            return;
        }
    }
}

void NasNodesPage::on_connection_tested(const QString& config_name,
                                        const QString& status,
                                        const QString& message)
{
    if (!test_results_.contains(config_name)) {
        return;  // 非本页发起的测试（添加节点对话框等）
    }
    test_results_[config_name] = status;
    refresh();
    if (status != QStringLiteral("connected") && !message.isEmpty()) {
        QMessageBox::warning(this, tr("测试连接"),
                             tr("测试结论：%1").arg(message));
    }
}

// ============================================================
// 隔空传送
// ============================================================
AirdropPage::AirdropPage(QWidget* parent)
    : ProtoPage(parent)
{
    set_header(tr("隔空传送"), {});
    auto* records = add_header_button(tr("查看分享记录"));
    records->setObjectName("downloadBatchButton");
    connect(records, &QPushButton::clicked, this, &AirdropPage::on_records_clicked);
    refresh();
}

void AirdropPage::refresh()
{
    clear_content();
    build_content();
}

void AirdropPage::build_content()
{
    auto* content = content_layout();
    auto* send_card = section_card(tr("临时传送"), this);
    auto* send_layout = qobject_cast<QVBoxLayout*>(send_card->layout());
    auto* grid = new QGridLayout();
    grid->setSpacing(12);
    grid->addWidget(action_card(icons::Id::QrCode, tr("生成传送码"),
                                tr("展示二维码 + 6 位码，对方扫一下即可收文件"),
                                send_card, this, SLOT(on_generate_code())), 0, 0);
    grid->addWidget(action_card(icons::Id::Scan, tr("扫码 / 输入对方的码"),
                                tr("扫二维码更快，或手动输入对方给的 6 位码"),
                                send_card, this, SLOT(on_pair_clicked())), 0, 1);
    send_layout->addLayout(grid);


    // 附近候选卡头右侧带「查看全部设备 ›」ghost 入口（原型跳 nearby 页）
    auto* nearby_card = section_card({}, this);
    auto* nearby_layout = qobject_cast<QVBoxLayout*>(nearby_card->layout());
    auto* nearby_header = new QHBoxLayout();
    auto* nearby_title = new QLabel(tr("附近候选 · 尚未配对"), nearby_card);
    nearby_title->setObjectName("sectionTitle");
    nearby_header->addWidget(nearby_title, 1);
    auto* view_all = new QPushButton(tr("查看全部设备 ›"), nearby_card);
    view_all->setObjectName("viewAllDevicesButton");
    view_all->setCursor(Qt::PointingHandCursor);
    view_all->setFlat(true);
    connect(view_all, &QPushButton::clicked, this, [this] {
        emit view_all_devices_requested();
    });
    nearby_header->addWidget(view_all);
    nearby_layout->addLayout(nearby_header);
    nearby_layout->addWidget(new QLabel(
        tr("发现结果只代表局域网公告，不能授予信任。请先完成配对，或使用一次性会话。"),
        nearby_card));
    if (nearby_candidates_.isEmpty()) {
        auto* empty = new QLabel(tr("暂无未配对的附近设备。"), nearby_card);
        empty->setObjectName("summaryCaption");
        nearby_layout->addWidget(empty);
    } else {
        for (const auto& candidate : nearby_candidates_) {
            auto* row = new QWidget(nearby_card);
            auto* line = new QHBoxLayout(row);
            line->setContentsMargins(0, 4, 0, 4);
            auto* name = new QLabel(candidate.name.isEmpty() ? tr("Falcon 设备") : candidate.name, row);
            name->setObjectName("rowLabel");
            line->addWidget(name, 1);
            line->addWidget(new QLabel(candidate.platform + " · " + candidate.addresses.join("  "), row));
            auto* pair = new QPushButton(tr("发起配对"), row);
            pair->setObjectName("downloadBatchButton");
            pair->setEnabled(candidate.compatible && !candidate.addresses.isEmpty());
            pair->setProperty("candidateName", candidate.name);
            pair->setProperty("candidateEndpoint", candidate.addresses.first());
            connect(pair, &QPushButton::clicked, this, [this, pair] {
                emit pair_candidate_requested(pair->property("candidateName").toString(),
                                              pair->property("candidateEndpoint").toString());
            });
            line->addWidget(pair);
            nearby_layout->addWidget(row);
        }
    }
    content->addWidget(nearby_card);

    // 一次性会话（UI-SEND-002）：未登录双方经一次性码连接；一码一次、
    // 120 秒内有效；连上即作废，不生成好友或配对关系
    auto* session_card = section_card(tr("一次性会话"), this);
    auto* session_layout = qobject_cast<QVBoxLayout*>(session_card->layout());
    session_layout->addWidget(new QLabel(
        tr("未登录也可用：对方出示 6 位一次性码即可连接，120 秒内有效、"
           "连上即作废；不建立好友或配对关系。"), session_card), 0, Qt::AlignLeft);
    auto* session_actions = new QHBoxLayout();
    auto* issue_button = new QPushButton(tr("生成一次性码"), session_card);
    connect(issue_button, &QPushButton::clicked,
            this, &AirdropPage::on_issue_session_code);
    auto* connect_button = new QPushButton(tr("用码连接对方"), session_card);
    connect(connect_button, &QPushButton::clicked,
            this, &AirdropPage::on_connect_session_clicked);
    session_actions->addWidget(issue_button);
    session_actions->addWidget(connect_button);
    session_actions->addStretch(1);
    session_layout->addLayout(session_actions);
    for (const OneTimeSession& session : LocalStore::instance().one_time_sessions()) {
        session_layout->addWidget(new QLabel(
            tr("◉ 已连接 · %1 · %2").arg(session.peer_label,
                                        format_timestamp(session.created_at)),
            session_card), 0, Qt::AlignLeft);
    }


    // 发送文件：接收方单选行与发送钮同卡（原型 index.html 主发送区）
    auto* transfer_card = section_card(tr("发送文件"), this);
    auto* transfer_layout = qobject_cast<QVBoxLayout*>(transfer_card->layout());
    const QVector<PairedDevice> devices = effective_paired_devices();
    if (devices.isEmpty()) {
        auto* empty = new QLabel(tr("暂无已配对设备——去「跨设备」页生成传送码，"
                                    "或在另一台设备上扫码配对。"), transfer_card);
        empty->setObjectName("summaryCaption");
        empty->setWordWrap(true);
        transfer_layout->addWidget(empty);
    } else {
        // 刷新后选中仍有效：选中的设备已被移除则清空选中
        bool selected_alive = false;
        for (const PairedDevice& device : devices) {
            if (device.id == selected_device_id_) {
                selected_alive = true;
            }
        }
        if (!selected_alive) {
            selected_device_id_.clear();
        }
        for (const PairedDevice& device : devices) {
            auto* row = new QPushButton(transfer_card);
            row->setCheckable(true);
            row->setChecked(device.id == selected_device_id_);
            row->setText(QStringLiteral("▣  %1 · %2").arg(device.name, device.platform)
                         + (device.online ? tr("　在线") : tr("　离线")));
            row->setObjectName("deviceRow");
            row->setProperty(kIdProperty, device.id);
            connect(row, &QPushButton::clicked, this, &AirdropPage::on_device_selected);
            transfer_layout->addWidget(row);
        }
    }
    send_button_ = new QPushButton(tr("选择文件和接收设备"), transfer_card);
    connect(send_button_, &QPushButton::clicked, this, &AirdropPage::on_send_file_clicked);
    transfer_layout->addWidget(send_button_);
    transfer_layout->addWidget(new QLabel(
        tr("发送文件时请选择在线设备。链接和一次性会话仅在本机预览。"), transfer_card), 0, Qt::AlignLeft);

    // 链接传送（UI-SEND-005）：完整原链接发给选中设备；收到的链接可新建下载
    auto* link_row = new QHBoxLayout();
    link_input_ = new QLineEdit(transfer_card);
    link_input_->setObjectName(QStringLiteral("linkInput"));
    link_input_->setPlaceholderText(
        tr("粘贴完整链接（http/https/ftp/magnet 等）"));
    send_link_button_ = new QPushButton(tr("把链接发给选中设备"), transfer_card);
    send_link_button_->setObjectName(QStringLiteral("sendLinkButton"));
    connect(send_link_button_, &QPushButton::clicked,
            this, &AirdropPage::on_send_link_clicked);
    link_row->addWidget(link_input_, 1);
    link_row->addWidget(send_link_button_);
    transfer_layout->addLayout(link_row);

    // UI-SEND-006：进行中传送的进度行 + 取消（仅 sending 态出现取消钮）
    if (!progress_text_.isEmpty()) {
        progress_label_ = new QLabel(progress_text_, transfer_card);
        progress_label_->setObjectName(QStringLiteral("transferProgress"));
        transfer_layout->addWidget(progress_label_);
    }
    if (!active_record_id_.isEmpty()) {
        cancel_button_ = new QPushButton(tr("取消传送"), transfer_card);
        cancel_button_->setObjectName(QStringLiteral("transferCancelButton"));
        connect(cancel_button_, &QPushButton::clicked,
                this, &AirdropPage::on_transfer_cancel_clicked);
        transfer_layout->addWidget(cancel_button_, 0, Qt::AlignLeft);
    }

    // 收到的链接：会话内存（不落盘，记录属 UI-SEND-006）；新建下载交主窗口
    if (incoming_links_.isEmpty()) {
        auto* none = new QLabel(
            tr("收到的链接：暂无（对方发来的链接会出现在这里，可一键新建下载）。"),
            transfer_card);
        none->setObjectName("summaryCaption");
        none->setWordWrap(true);
        transfer_layout->addWidget(none);
    } else {
        for (const QString& url : incoming_links_) {
            auto* row_widget = new QWidget(transfer_card);
            auto* row = new QHBoxLayout(row_widget);
            row->setContentsMargins(0, 0, 0, 0);
            auto* label = new QLabel(url, row_widget);
            label->setWordWrap(true);
            label->setTextInteractionFlags(Qt::TextSelectableByMouse);
            auto* download = new QPushButton(tr("新建下载"), row_widget);
            download->setObjectName(QStringLiteral("receivedLinkDownload"));
            download->setProperty(kIdProperty, url);
            connect(download, &QPushButton::clicked,
                    this, &AirdropPage::on_new_download_clicked);
            auto* dismiss = new QPushButton(tr("忽略"), row_widget);
            dismiss->setObjectName(QStringLiteral("receivedLinkDismiss"));
            dismiss->setProperty(kIdProperty, url);
            connect(dismiss, &QPushButton::clicked,
                    this, &AirdropPage::on_dismiss_link_clicked);
            row->addWidget(label, 1);
            row->addWidget(download);
            row->addWidget(dismiss);
            transfer_layout->addWidget(row_widget);
        }
    }
    content->addWidget(transfer_card);
    content->addWidget(send_card);
    content->addWidget(session_card);
    update_send_enabled();

    auto* recent_card = section_card(tr("最近传送"), this);
    auto* recent_layout = qobject_cast<QVBoxLayout*>(recent_card->layout());
    const QVector<ShareRecord> records = LocalStore::instance().share_records();
    QVector<DataTableRow> rows;
    for (const ShareRecord& record : records) {
        DataTableBadgeRole status_role = DataTableBadgeRole::Muted;
        if (record.status == QLatin1String(share_status::kSending)) {
            status_role = DataTableBadgeRole::Info;
        } else if (record.status == QLatin1String(share_status::kCompleted)) {
            status_role = DataTableBadgeRole::Success;
        } else if (record.status == QLatin1String(share_status::kFailed)) {
            status_role = DataTableBadgeRole::Danger;
        }
        rows.append({
            DataTableCell::title_with_detail(record.content, record.size),
            DataTableCell::text(record.target),
            DataTableCell::badge(record.method, DataTableBadgeRole::Accent),
            DataTableCell::text(format_timestamp(record.created_at)),
            DataTableCell::badge(share_status_label(record.status), status_role),
        });
    }
    if (rows.isEmpty()) {
        rows.append({DataTableCell::text(tr("暂无传送记录")),
                     DataTableCell::text(QStringLiteral("—")),
                     DataTableCell::text(QStringLiteral("—")),
                     DataTableCell::text(QStringLiteral("—")),
                     DataTableCell::text(QStringLiteral("—"))});
    }
    recent_layout->addWidget(data_table(
        QStringList() << tr("内容") << tr("对象") << tr("方式") << tr("时间") << tr("状态"),
        rows, recent_card));
    auto* more = new QPushButton(tr("查看全部分享记录"), recent_card);
    more->setObjectName("toolButton");
    connect(more, &QPushButton::clicked, this, &AirdropPage::on_records_clicked);
    recent_layout->addWidget(more, 0, Qt::AlignRight);
    content->addWidget(recent_card);
}

void AirdropPage::on_generate_code() { emit show_code_requested(); }
void AirdropPage::on_pair_clicked() { emit pair_code_requested(); }
void AirdropPage::on_records_clicked() { emit share_records_requested(); }

void AirdropPage::set_paired_devices(const QVector<PairedDevice>& devices)
{
    paired_devices_ = devices;
    paired_devices_injected_ = true;
    refresh();
}

QVector<PairedDevice> AirdropPage::effective_paired_devices() const
{
    return paired_devices_injected_ ? paired_devices_ : LocalStore::instance().paired_devices();
}

void AirdropPage::select_device(const QString& id)
{
    selected_device_id_.clear();
    if (!id.isEmpty()) {
        for (const auto& device : effective_paired_devices()) {
            if (device.id == id) {
                selected_device_id_ = id;
                break;
            }
        }
    }
    refresh();
}

void AirdropPage::on_device_selected()
{
    // 单选语义：点击的设备成为唯一选中（重复点击不取消）
    auto* row = qobject_cast<QPushButton*>(sender());
    if (!row) {
        return;
    }
    selected_device_id_ = row->property(kIdProperty).toString();
    for (auto* sibling : findChildren<QPushButton*>()) {
        if (sibling->objectName() == QStringLiteral("deviceRow")) {
            sibling->setChecked(sibling->property(kIdProperty).toString()
                                == selected_device_id_);
        }
    }
    update_send_enabled();
}

void AirdropPage::update_send_enabled()
{
    if (!send_button_) {
        return;
    }
    send_button_->setEnabled(file_sending_available_);
    send_button_->setToolTip(file_sending_available_ ? QString() : tr("发送本机文件需要本机 daemon"));
    if (send_link_button_) {
        send_link_button_->setEnabled(!selected_device().id.isEmpty());
    }
}

void AirdropPage::set_file_sending_available(bool available)
{
    file_sending_available_ = available;
    update_send_enabled();
}

void AirdropPage::set_nearby_candidates(const QList<NearbyDevice>& candidates)
{
    nearby_candidates_ = candidates;
    refresh();
}

PairedDevice AirdropPage::selected_device() const
{
    for (const PairedDevice& device : effective_paired_devices()) {
        if (device.id == selected_device_id_) {
            return device;
        }
    }
    return {};
}

QString AirdropPage::send_transfer_request(const QString& file_path)
{
    const QFileInfo info(file_path);
    if (!info.isFile()) {
        return QString();
    }
    const PairedDevice target = selected_device();
    if (target.id.isEmpty()) {
        return QString();
    }
    // 传输请求只发给选中的接收方：一条记录、目标=选中设备（无广播）；
    // 记录 id 预生成——传输事件（UI-SEND-006）按 id 回写状态
    ShareRecord record;
    record.id = make_id(QStringLiteral("tx_"));
    record.content = info.fileName();
    record.size = QLocale::c().formattedDataSize(info.size());
    record.target = target.name;
    record.method = tr("隔空传送");
    record.status = QString::fromLatin1(share_status::kSending);
    LocalStore::instance().add_share_record(record);
    active_record_id_ = record.id;
    progress_text_ = tr("发送中 · 0%");
    refresh();
    return target.name;
}

QString AirdropPage::send_link_request(const QString& url)
{
    const QString link = url.trimmed();
    if (link.isEmpty()) {
        return QString();
    }
    const PairedDevice target = selected_device();
    if (target.id.isEmpty()) {
        return QString();
    }
    ShareRecord record;
    record.id = make_id(QStringLiteral("tx_"));
    record.content = link;  // 完整原链接入记录（非文件名、无 size）
    record.target = target.name;
    record.method = tr("隔空传送");
    record.status = QString::fromLatin1(share_status::kSending);
    LocalStore::instance().add_share_record(record);
    active_record_id_ = record.id;
    progress_text_ = tr("发送中 · 0%");
    refresh();
    return target.name;
}

bool AirdropPage::report_transfer_progress(qint64 confirmed_bytes,
                                           qint64 total_bytes)
{
    if (active_record_id_.isEmpty() || total_bytes <= 0 || confirmed_bytes < 0) {
        return false;
    }
    const int percent = static_cast<int>(
        qBound<qint64>(qint64(0), confirmed_bytes * 100 / total_bytes,
                       qint64(100)));
    progress_text_ = tr("发送中 · %1%").arg(percent);
    if (progress_label_) {
        progress_label_->setText(progress_text_);
    }
    return true;
}

bool AirdropPage::transfer_finished(bool ok, const QString& reason)
{
    if (active_record_id_.isEmpty()) {
        return false;
    }
    const bool written = LocalStore::instance().update_share_record_status(
        active_record_id_,
        QString::fromLatin1(ok ? share_status::kCompleted
                               : share_status::kFailed));
    active_record_id_.clear();
    progress_text_ = ok ? tr("传送完成") : tr("传送失败：%1").arg(reason);
    refresh();
    return written;
}

bool AirdropPage::transfer_canceled()
{
    if (active_record_id_.isEmpty()) {
        return false;
    }
    const bool written = LocalStore::instance().update_share_record_status(
        active_record_id_, QString::fromLatin1(share_status::kCanceled));
    active_record_id_.clear();
    progress_text_ = tr("已取消");
    emit transfer_cancel_requested();
    refresh();
    return written;
}

bool AirdropPage::deliver_incoming_link(const QString& url)
{
    const QString link = url.trimmed();
    if (link.isEmpty()) {
        return false;
    }
    incoming_links_ << link;
    while (incoming_links_.size() > 8) {
        incoming_links_.removeFirst();  // 只留最近 8 条（会话内存）
    }
    refresh();
    return true;
}

void AirdropPage::on_send_link_clicked()
{
    if (!link_input_) {
        return;
    }
    const QString target = send_link_request(link_input_->text());
    if (!target.isEmpty()) {
        QMessageBox::information(this, tr("隔空传送"),
                                 tr("已在本机记录发给 %1 的链接。跨设备链接发送尚未接通。").arg(target));
    }
}

void AirdropPage::on_new_download_clicked()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button) {
        return;
    }
    emit create_download_requested(button->property(kIdProperty).toString());
}

void AirdropPage::on_dismiss_link_clicked()
{
    auto* button = qobject_cast<QPushButton*>(sender());
    if (!button) {
        return;
    }
    incoming_links_.removeOne(button->property(kIdProperty).toString());
    refresh();
}

void AirdropPage::on_transfer_cancel_clicked()
{
    transfer_canceled();
}

QString AirdropPage::issue_session_code()
{
    return LocalStore::instance().issue_code(QStringLiteral("session"), 120);
}

QString AirdropPage::connect_session_by_code(const QString& code)
{
    // 一次性码连接（UI-SEND-002，纯逻辑测试缝）：成功=对方标识，
    // 码无效 / 过期 / 已用返回空；store 侧保证不写好友 / 配对表
    const QString peer = tr("一次性会话对方");
    if (!LocalStore::instance().connect_one_time_session(code.trimmed(), peer)) {
        return QString();
    }
    refresh();
    return peer;
}

void AirdropPage::on_issue_session_code()
{
    emit session_code_requested();
}

void AirdropPage::on_connect_session_clicked()
{
    const QString code = QInputDialog::getText(
        this, tr("一次性会话"), tr("输入对方展示的 6 位一次性码")).trimmed();
    if (code.isEmpty()) {
        return;
    }
    const QString peer = connect_session_by_code(code);
    if (peer.isEmpty()) {
        QMessageBox::warning(this, tr("一次性会话"),
                             tr("码无效或已过期（一次性码 120 秒内有效）。"));
    } else {
        QMessageBox::information(this, tr("一次性会话"),
                                 tr("已与 %1 建立一次性会话；未生成好友或配对关系。")
                                     .arg(peer));
    }
}

void AirdropPage::on_send_file_clicked()
{
    if (file_sending_available_) {
        emit choose_local_file_requested(selected_device_id_);
    }
}

// ============================================================
// NAS / 路由版 Web 管理
// ============================================================
NasWebPage::NasWebPage(QWidget* parent)
    : ProtoPage(parent)
{
    set_header(tr("设备控制台"),
               tr("最小集：任务 + 存储 + 配对 · 默认只监听局域网（本地预览）。"),
               tr("Web 端"));
    connect(add_header_small_button(tr("返回我的设备"), icons::Id::ArrowUp), &QPushButton::clicked,
            this, &NasWebPage::back_to_nodes_requested);
    refresh();
}

void NasWebPage::refresh()
{
    clear_content();
    build_content();
}

void NasWebPage::set_paired_devices(const QVector<PairedDevice>& devices)
{
    paired_devices_ = devices;
    paired_devices_injected_ = true;
    refresh();
}

QVector<PairedDevice> NasWebPage::effective_paired_devices() const
{
    return paired_devices_injected_ ? paired_devices_ : LocalStore::instance().paired_devices();
}

void NasWebPage::build_content()
{
    auto* content = content_layout();
    content->addWidget(notice(
        tr("在浏览器中打开 Falcon daemon 控制台，管理该节点的任务、存储和配对。"),
        this, true));

    const QVector<NasNode> nodes = LocalStore::instance().nas_nodes();
    auto* stats = new QWidget(this);
    auto* stats_layout = new QHBoxLayout(stats);
    stats_layout->setSpacing(12);
    stats_layout->addWidget(stat_card(QString::number(nodes.size()), tr("存储节点"), stats), 1);
    stats_layout->addWidget(stat_card(QString::number(effective_paired_devices().size()),
                                      tr("已配对设备"), stats), 1);
    stats_layout->addWidget(stat_card(tr("局域网"), tr("监听范围"), stats), 1);
    content->addWidget(stats);

    auto* tasks = section_card(tr("存储节点"), this);
    QStringList rows;
    for (const NasNode& node : nodes) {
        rows << node.name + QStringLiteral("\t") + node.protocol + QStringLiteral("\t")
             + node.endpoint + QStringLiteral("\t")
             + (node.online ? tr("在线") : tr("未连接"));
    }
    if (rows.isEmpty()) {
        rows << tr("暂无节点\t—\t—\t—");
    }
    qobject_cast<QVBoxLayout*>(tasks->layout())->addWidget(data_table(
        QStringList() << tr("名称") << tr("协议") << tr("端点") << tr("状态"), rows, tasks));
    content->addWidget(tasks);

    for (const NasNode& node : nodes) {
        const auto kind = nas_console_policy::classify(node.protocol.toStdString(),
                                                       node.endpoint.toStdString());
        const bool is_daemon = node.protocol.compare(QStringLiteral("FalconDaemon"),
                                                     Qt::CaseInsensitive) == 0;
        if (kind != nas_console_policy::ConsoleKind::OpenWrtLuCI && !is_daemon) {
            continue;
        }
        QUrl url = QUrl::fromUserInput(node.endpoint.trimmed());
        if (url.host().isEmpty() || (url.scheme() != QStringLiteral("http") &&
                                    url.scheme() != QStringLiteral("https"))) {
            continue;
        }
        if (kind == nas_console_policy::ConsoleKind::OpenWrtLuCI) {
            url.setPath(QStringLiteral("/cgi-bin/luci/admin/services/falcon/panel"));
        } else {
            auto path = url.path();
            if (path.endsWith(QStringLiteral("/jsonrpc/"))) path.chop(1);
            if (path.endsWith(QStringLiteral("/jsonrpc"))) {
                path.chop(8);
            } else if (path.endsWith('/')) {
                path.chop(1);
            }
            url.setPath(path + QStringLiteral("/web"));
        }
        url.setUserInfo(QString());
        url.setQuery(QString());
        url.setFragment(QString());
        std::string normalized;
        if (!nas_console_policy::validate_console_endpoint(url.toString().toStdString(),
                                                           &normalized)) {
            continue;
        }
        const QString kind_label =
            kind == nas_console_policy::ConsoleKind::OpenWrtLuCI ? tr("OpenWrt LuCI")
                                                                 : tr("Falcon 节点");
        auto* badge = new QLabel(QStringLiteral("%1 · %2").arg(kind_label, tr("真实 RPC")), tasks);
        badge->setObjectName(QStringLiteral("nasConsoleKindBadge"));
        tasks->layout()->addWidget(badge);
        const QUrl safe_url = QUrl::fromUserInput(QString::fromStdString(normalized));
        auto* open = new QPushButton(tr("打开 %1 的 Web 控制台").arg(node.name), tasks);
        connect(open, &QPushButton::clicked, this,
                [safe_url]() { QDesktopServices::openUrl(safe_url); });
        tasks->layout()->addWidget(open);
    }

    // UI-UX-010：真实链路与原型演示边界，桌面端不伪造设备侧配置写入
    auto* boundary = section_card(tr("控制台真实链路与演示边界"), this);
    boundary->setObjectName(QStringLiteral("nasConsoleBoundary"));
    auto* boundary_layout = qobject_cast<QVBoxLayout*>(boundary->layout());
    const auto uci_fields = nas_console_policy::uci_fields();
    const auto uci_groups = nas_console_policy::uci_groups();
    QStringList group_labels;
    for (const auto& group : uci_groups) {
        const int count = static_cast<int>(
            std::count_if(uci_fields.begin(), uci_fields.end(),
                          [&group](const nas_console_policy::UciField& field) {
                              return field.group == group;
                          }));
        group_labels << QString::fromStdString(group) + QStringLiteral(" %1").arg(count);
    }
    boundary_layout->addWidget(new QLabel(
        tr("真实 RPC：下载任务 / 历史记录 / 文件浏览 / 设备配对（节点控制台侧执行）。"), boundary));
    boundary_layout->addWidget(new QLabel(
        tr("OpenWrt LuCI 服务设置：%1 共 %2 个 UCI 字段；请在设备 LuCI 页面读写，桌面端不写入设备配置。")
            .arg(group_labels.join(QStringLiteral(" · ")))
            .arg(uci_fields.size()), boundary));
    boundary_layout->addWidget(new QLabel(
        tr("运行日志筛选随设备日志源提供；Docker Compose 首次部署仅为静态说明，不创建容器。"),
        boundary));
    content->addWidget(boundary);
}

} // namespace falcon::desktop::proto
