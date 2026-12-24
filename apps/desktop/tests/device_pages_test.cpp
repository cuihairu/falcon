#include <QClipboard>
#include "services/group_key_service.hpp"
/**
 * @file device_pages_test.cpp
 * @brief falcon::desktop::proto::NasNodesPage 节点卡「打开目录」链路回归测试（todo NAS-008）
 *
 * 节点卡按钮 → browse_node_requested 信号，CloudStorageConfig 换算
 * （协议归一小写 / 区域字段拆 Bucket / 非 S3 清 Bucket）逐一钉住；
 * 云盘页侧（open_storage_config 直连列目录）见 cloud_page_test。
 * LocalStore 落盘经 XDG_CONFIG_HOME 指到临时目录，与真实用户配置隔离。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "pages/device_pages.hpp"
#include "pages/social_pages.hpp"
#include "dialogs/flow_dialogs.hpp"
#include "services/account_client.hpp"
#include "services/local_store.hpp"
#include "services/nearby_browser.hpp"
#include "services/storage_service.hpp"
#include "support/fake_accountd.hpp"
#include "utils/qr_code.hpp"
#include "widgets/proto_widgets.hpp"
#include "widgets/tray_menu.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCheckBox>
#include "../src/widgets/ui_components.hpp"
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QHash>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QProgressBar>
#include <QPushButton>
#include <QSet>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QSettings>
#include <QTimer>
#include <QVector>
#include <QWidgetAction>

#include <algorithm>
#include <memory>
#include <vector>

namespace falcon::desktop {

using proto::NasNodesPage;

TEST(ProtoPageLayoutTest, HeaderHasConsistentPageGuttersAcrossDeviceAndSocialPages)
{
    std::vector<std::unique_ptr<proto::ProtoPage>> pages;
    pages.push_back(std::make_unique<proto::CrossDevicePage>());
    pages.push_back(std::make_unique<proto::NasNodesPage>());
    pages.push_back(std::make_unique<proto::AirdropPage>());
    pages.push_back(std::make_unique<proto::NasWebPage>());
    pages.push_back(std::make_unique<proto::AccountPage>());
    pages.push_back(std::make_unique<proto::FriendsPage>());
    pages.push_back(std::make_unique<proto::ShareGroupsPage>());
    pages.push_back(std::make_unique<proto::ShareRecordsPage>());

    for (const auto& page : pages) {
        page->resize(1000, 700);
        page->show();
        QApplication::processEvents();

        auto* header = page->findChild<QWidget*>(QStringLiteral("protoPageHeader"));
        ASSERT_NE(header, nullptr);
        EXPECT_GE(header->geometry().left(), 24);
        EXPECT_GE(page->width() - header->geometry().right() - 1, 24);
        page->hide();
    }
}

// 账号页测试共用的假 accountd 面（见 support/fake_accountd.hpp）
using falcon::desktop::test::error_result;
using falcon::desktop::test::FakeAccountd;
using falcon::desktop::test::RecordedRequest;
using falcon::desktop::test::ScriptResult;
using falcon::desktop::test::json_result;
using falcon::desktop::test::spin_until;
using falcon::desktop::test::verify_ok;

namespace {

/// 本地 NAS 节点样本（endpoint 指到不可回环端口：本套用例零网络，
/// 只钉换算与信号，不发起连接）
NasNode make_node(const QString& id, const QString& protocol,
                  const QString& region = QStringLiteral("us-east-1,bkt"))
{
    NasNode node;
    node.id = id;
    node.name = id;
    node.protocol = protocol;
    node.endpoint = QStringLiteral("http://127.0.0.1:1");
    node.access_key = QStringLiteral("ak");
    node.secret_key = QStringLiteral("sk");
    node.region = region;
    node.added_at = 1;
    return node;
}

} // namespace

class NasNodesBrowseTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        service_ = QSharedPointer<StorageService>::create();
        page_ = std::make_unique<falcon::desktop::proto::NasNodesPage>(nullptr, service_);
    }

    void TearDown() override
    {
        for (const NasNode& node : LocalStore::instance().nas_nodes()) {
            LocalStore::instance().remove_nas_node(node.id);
        }
    }

    static QPushButton* find_button(const falcon::desktop::proto::NasNodesPage& page,
                                    const QString& text)
    {
        for (auto* button : page.findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button;
            }
        }
        return nullptr;
    }

    QSharedPointer<StorageService> service_;
    std::unique_ptr<falcon::desktop::proto::NasNodesPage> page_;
};

TEST_F(NasNodesBrowseTest, BrowseButtonEmitsConvertedConfig)
{
    ASSERT_TRUE(LocalStore::instance().add_nas_node(make_node("dav1", "WebDAV")));
    page_->refresh();

    auto* browse = find_button(*page_, QStringLiteral("打开目录"));
    ASSERT_NE(browse, nullptr);
    ASSERT_TRUE(browse->isEnabled());

    QVector<CloudStorageConfig> received;
    QObject::connect(page_.get(), &falcon::desktop::proto::NasNodesPage::browse_node_requested,
                     page_.get(),
                     [&received](const CloudStorageConfig& config) {
                         received.append(config);
                     });
    browse->click();

    ASSERT_EQ(received.size(), 1);
    const CloudStorageConfig& config = received.first();
    EXPECT_EQ(config.protocol, QStringLiteral("webdav"));  // 归一小写
    EXPECT_EQ(config.endpoint, QStringLiteral("http://127.0.0.1:1"));
    EXPECT_EQ(config.access_key, QStringLiteral("ak"));
    EXPECT_EQ(config.secret_key, QStringLiteral("sk"));
    EXPECT_EQ(config.region, QStringLiteral("us-east-1"));  // 「区域, Bucket」拆分
    EXPECT_TRUE(config.bucket.isEmpty());  // 非 S3 清 Bucket
}

TEST_F(NasNodesBrowseTest, BrowseButtonDisabledForUnsupportedProtocol)
{
    ASSERT_TRUE(LocalStore::instance().add_nas_node(make_node("nfs1", "NFS")));
    page_->refresh();

    auto* browse = find_button(*page_, QStringLiteral("打开目录"));
    ASSERT_NE(browse, nullptr);
    // 工厂尚无 NFS 浏览器：置灰 + tooltip 说明，点击不发信号
    EXPECT_FALSE(browse->isEnabled());
}

TEST_F(NasNodesBrowseTest, S3UsesIndependentRegionAndBucketFields)
{
    NasNode node = make_node("s3-explicit", "S3", QStringLiteral("eu-west-1"));
    node.bucket = QStringLiteral("falcon-archive");
    ASSERT_TRUE(LocalStore::instance().add_nas_node(node));

    const auto stored = LocalStore::instance().nas_nodes();
    const auto saved = std::find_if(stored.cbegin(), stored.cend(), [](const NasNode& candidate) {
        return candidate.id == QStringLiteral("s3-explicit");
    });
    ASSERT_NE(saved, stored.cend());
    EXPECT_EQ(saved->region, QStringLiteral("eu-west-1"));
    EXPECT_EQ(saved->bucket, QStringLiteral("falcon-archive"));

    page_->refresh();
    QVector<CloudStorageConfig> received;
    QObject::connect(page_.get(), &falcon::desktop::proto::NasNodesPage::browse_node_requested,
                     page_.get(), [&received](const CloudStorageConfig& config) {
                         received.append(config);
                     });
    auto* browse = find_button(*page_, QStringLiteral("打开目录"));
    ASSERT_NE(browse, nullptr);
    browse->click();
    ASSERT_EQ(received.size(), 1);
    EXPECT_EQ(received.first().region, QStringLiteral("eu-west-1"));
    EXPECT_EQ(received.first().bucket, QStringLiteral("falcon-archive"));
}

TEST_F(NasNodesBrowseTest, LegacyS3RegionBucketRecordRemainsReadable)
{
    ASSERT_TRUE(LocalStore::instance().add_nas_node(
        make_node("s3-legacy", "S3", QStringLiteral("ap-east-1,legacy-bucket"))));
    page_->refresh();

    QVector<CloudStorageConfig> received;
    QObject::connect(page_.get(), &falcon::desktop::proto::NasNodesPage::browse_node_requested,
                     page_.get(), [&received](const CloudStorageConfig& config) {
                         received.append(config);
                     });
    auto* browse = find_button(*page_, QStringLiteral("打开目录"));
    ASSERT_NE(browse, nullptr);
    browse->click();
    ASSERT_EQ(received.size(), 1);
    EXPECT_EQ(received.first().region, QStringLiteral("ap-east-1"));
    EXPECT_EQ(received.first().bucket, QStringLiteral("legacy-bucket"));
}

TEST_F(NasNodesBrowseTest, DaemonNodeGetsDispatchButtonButNoBrowse)
{
    // todo NAS-009：FalconDaemon 协议节点卡出现「下发任务」；存储浏览/
    // 连接测试按钮照常置灰（无对应浏览器）
    ASSERT_TRUE(LocalStore::instance().add_nas_node(
        make_node("dmon", "FalconDaemon", QString())));
    page_->refresh();

    auto* dispatch = find_button(*page_, QStringLiteral("下发任务"));
    ASSERT_NE(dispatch, nullptr);
    EXPECT_TRUE(dispatch->isEnabled());

    QVector<NasNode> received;
    QObject::connect(page_.get(),
                     &falcon::desktop::proto::NasNodesPage::dispatch_task_requested,
                     page_.get(),
                     [&received](const NasNode& node) { received.append(node); });
    dispatch->click();

    ASSERT_EQ(received.size(), 1);
    EXPECT_EQ(received.first().id, QStringLiteral("dmon"));
    EXPECT_EQ(received.first().protocol, QStringLiteral("FalconDaemon"));

    // 存储动作按钮在 daemon 节点上不启用（无存储浏览器）
    auto* browse = find_button(*page_, QStringLiteral("打开目录"));
    ASSERT_NE(browse, nullptr);
    EXPECT_FALSE(browse->isEnabled());
}

TEST_F(NasNodesBrowseTest, StorageNodeHasNoDispatchButton)
{
    ASSERT_TRUE(LocalStore::instance().add_nas_node(make_node("dav2", "WebDAV")));
    page_->refresh();
    EXPECT_EQ(find_button(*page_, QStringLiteral("下发任务")), nullptr);
}

// ============================================================
// UI-RD-002 差异 19/20/21：节点卡对齐原型 .node-card——
// 状态/能力 = .tag 软底徽标；操作钮并入卡内底部行；图标位图主题着色
// ============================================================

namespace {

/// 控件向上找到最近的 #summaryCard 祖先（原型 .node-card 卡体）
const QWidget* ancestor_card(const QWidget& widget)
{
    const QWidget* it = widget.parentWidget();
    while (it != nullptr && it->objectName() != QStringLiteral("summaryCard")) {
        it = it->parentWidget();
    }
    return it;
}

} // namespace

TEST_F(NasNodesBrowseTest, StatusRendersTagChips)
{
    // 差异 19：状态原为纯文本角色，现为 .tag.ok / .tag.warn 软底徽标
    NasNode on = make_node("online1", "WebDAV");
    on.online = true;
    ASSERT_TRUE(LocalStore::instance().add_nas_node(on));
    ASSERT_TRUE(LocalStore::instance().add_nas_node(make_node("offline1", "WebDAV")));
    page_->refresh();

    int ok_count = 0;
    int warn_count = 0;
    const auto tags = page_->findChildren<QLabel*>();
    for (auto* tag : tags) {
        if (tag->objectName() != QStringLiteral("nodeTag")) {
            continue;
        }
        const QString role = tag->property("tagRole").toString();
        if (role == QStringLiteral("ok")) {
            EXPECT_EQ(tag->text(), QStringLiteral("在线"));
            ++ok_count;
        } else if (role == QStringLiteral("warn")) {
            EXPECT_EQ(tag->text(), QStringLiteral("未连接"));
            ++warn_count;
        }
    }
    EXPECT_EQ(ok_count, 1);
    EXPECT_EQ(warn_count, 1);
}

TEST_F(NasNodesBrowseTest, CapabilitiesRenderMutedChips)
{
    // 差异 20：能力从纯文本改为 .tag.gray 灰底徽标
    NasNode node = make_node("caps1", "WebDAV");
    node.capabilities = QStringList() << QStringLiteral("SMB3")
                                      << QStringLiteral("原生包");
    ASSERT_TRUE(LocalStore::instance().add_nas_node(node));
    page_->refresh();

    QStringList chip_texts;
    const auto tags = page_->findChildren<QLabel*>();
    for (auto* tag : tags) {
        if (tag->objectName() == QStringLiteral("nodeTag")
            && tag->property("tagRole").toString() == QStringLiteral("cap-muted")) {
            chip_texts << tag->text();
        }
    }
    EXPECT_EQ(chip_texts.size(), 2);
    EXPECT_TRUE(chip_texts.contains(QStringLiteral("SMB3")));
    EXPECT_TRUE(chip_texts.contains(QStringLiteral("原生包")));
}

TEST_F(NasNodesBrowseTest, NodeActionsLiveInsideCard)
{
    // 差异 21：操作钮原在卡外追加行，原型 .n-foot 要求并入卡内底部行，
    // 「添加于」说明落同一行右端
    ASSERT_TRUE(LocalStore::instance().add_nas_node(make_node("foot1", "WebDAV")));
    page_->refresh();

    auto* browse = find_button(*page_, QStringLiteral("打开目录"));
    ASSERT_NE(browse, nullptr);
    const QWidget* card = ancestor_card(*browse);
    ASSERT_NE(card, nullptr);

    // 四个操作钮 + 底部说明都在同一张卡里
    const auto card_buttons = card->findChildren<QPushButton*>();
    QStringList texts;
    for (auto* button : card_buttons) {
        texts << button->text();
    }
    EXPECT_TRUE(texts.contains(QStringLiteral("打开目录")));
    EXPECT_TRUE(texts.contains(QStringLiteral("测试连接")));
    EXPECT_TRUE(texts.contains(QStringLiteral("移除")));

    bool footer_in_card = false;
    const auto card_labels = card->findChildren<QLabel*>();
    for (auto* label : card_labels) {
        if (label->text().startsWith(QStringLiteral("添加于"))) {
            footer_in_card = true;
        }
    }
    EXPECT_TRUE(footer_in_card);
}

TEST_F(NasNodesBrowseTest, NodeCardUsesThemedPixmap)
{
    // 差异 19 前置：.n-ico 34×34 accent-soft 底内为 Lucide 主题图标位图
    ASSERT_TRUE(LocalStore::instance().add_nas_node(make_node("ico1", "WebDAV")));
    page_->refresh();

    const auto boxes = page_->findChildren<QLabel*>(QStringLiteral("nodeIconBox"));
    ASSERT_EQ(boxes.size(), 1);
    // 位图挂在盒内 glyph 标签上（盒本体只有 QSS 底色）
    const auto glyphs = boxes.first()->findChildren<QLabel*>();
    ASSERT_EQ(glyphs.size(), 1);
    EXPECT_FALSE(glyphs.first()->pixmap().isNull());
}

// ============================================================
// UI-RD-002：NAS Web 管理页（屏 23）本地预览形态钉住
// ============================================================

class NasWebPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        for (const NasNode& node : LocalStore::instance().nas_nodes()) {
            LocalStore::instance().remove_nas_node(node.id);
        }
        page_ = std::make_unique<falcon::desktop::proto::NasWebPage>();
    }

    void TearDown() override
    {
        for (const NasNode& node : LocalStore::instance().nas_nodes()) {
            LocalStore::instance().remove_nas_node(node.id);
        }
    }

    static QLabel* find_label(const QWidget& page, const QString& text)
    {
        for (auto* label : page.findChildren<QLabel*>()) {
            if (label->text() == text) {
                return label;
            }
        }
        return nullptr;
    }

    static bool has_label_containing(const QWidget& page, const QString& part)
    {
        for (auto* label : page.findChildren<QLabel*>()) {
            if (label->text().contains(part)) {
                return true;
            }
        }
        return false;
    }

    static QPushButton* find_button(const QWidget& page, const QString& text)
    {
        for (auto* button : page.findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button;
            }
        }
        return nullptr;
    }

    /// 同 AirdropSendTest::refresh_page：clear_content 走 deleteLater，
    /// offscreen 无事件循环，须显式冲掉待删控件再 findChildren
    void refresh_page()
    {
        page_->refresh();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    std::unique_ptr<falcon::desktop::proto::NasWebPage> page_;
};

TEST_F(NasWebPageTest, LocalPreviewFormAndConsoleLauncher)
{
    // 生产形态=本地预览：页头逐字 + 通知条 + 节点/配对统计 + 节点表 +
    // FalconDaemon 节点的「打开 Web 控制台」启动钮；原型浏览器框控制台
    // mock（任务统计/任务表 demo 数据）按 18 逻辑不本地伪造（差异 57/58）
    NasNode rt1 = make_node("rt1", "FalconDaemon");
    rt1.online = true;
    ASSERT_TRUE(LocalStore::instance().add_nas_node(rt1));
    ASSERT_TRUE(LocalStore::instance().add_nas_node(make_node("dav1", "WebDAV")));
    refresh_page();

    // 页头（title / sub / badge）与通知条
    EXPECT_NE(find_label(*page_, QStringLiteral("NAS / 路由版 Web 管理")), nullptr);
    EXPECT_TRUE(has_label_containing(*page_, QStringLiteral("最小集：任务 + 存储 + 配对")));
    EXPECT_TRUE(has_label_containing(*page_, QStringLiteral("本地预览")));
    EXPECT_NE(find_label(*page_, QStringLiteral("Web 端")), nullptr);
    EXPECT_TRUE(has_label_containing(
        *page_, QStringLiteral("在浏览器中打开 Falcon daemon 控制台")));

    // 统计卡：节点数 / 配对数 / 监听范围（隔离存储：2 节点 0 配对）
    EXPECT_NE(find_label(*page_, QStringLiteral("存储节点")), nullptr);
    EXPECT_NE(find_label(*page_, QStringLiteral("已配对设备")), nullptr);
    EXPECT_NE(find_label(*page_, QStringLiteral("监听范围")), nullptr);
    EXPECT_NE(find_label(*page_, QStringLiteral("2")), nullptr);
    EXPECT_NE(find_label(*page_, QStringLiteral("0")), nullptr);

    // 节点表：列头逐字 + 行状态文本
    const auto tables = page_->findChildren<QTableWidget*>();
    ASSERT_EQ(tables.size(), 1);
    QTableWidget* table = tables.first();
    ASSERT_EQ(table->columnCount(), 4);
    ASSERT_EQ(table->rowCount(), 2);
    EXPECT_EQ(table->horizontalHeaderItem(0)->text(), QStringLiteral("名称"));
    EXPECT_EQ(table->horizontalHeaderItem(1)->text(), QStringLiteral("协议"));
    EXPECT_EQ(table->horizontalHeaderItem(2)->text(), QStringLiteral("端点"));
    EXPECT_EQ(table->horizontalHeaderItem(3)->text(), QStringLiteral("状态"));
    EXPECT_EQ(table->item(0, 0)->text(), QStringLiteral("rt1"));
    EXPECT_EQ(table->item(0, 3)->text(), QStringLiteral("在线"));
    EXPECT_EQ(table->item(1, 0)->text(), QStringLiteral("dav1"));
    EXPECT_EQ(table->item(1, 3)->text(), QStringLiteral("未连接"));

    // 启动钮：仅 FalconDaemon + http(s) 端点节点（rt1）；WebDAV 无
    EXPECT_NE(find_button(*page_, QStringLiteral("打开 rt1 的 Web 控制台")), nullptr);
    EXPECT_EQ(find_button(*page_, QStringLiteral("打开 dav1 的 Web 控制台")), nullptr);

    // 18 逻辑钉住：不本地伪造原型控制台内容（任务统计/任务表/品牌头）
    EXPECT_EQ(find_label(*page_, QStringLiteral("下载任务")), nullptr);
    EXPECT_EQ(find_label(*page_, QStringLiteral("当前速度")), nullptr);
    EXPECT_EQ(find_label(*page_, QStringLiteral("落盘目录")), nullptr);
    EXPECT_EQ(find_label(*page_, QStringLiteral("Falcon NAS")), nullptr);
    EXPECT_TRUE(page_->findChildren<QProgressBar*>().isEmpty());
}

// ============================================================
// UI-SEND-001：隔空传送可选接收设备——传输请求只发给选中的接收方
// ============================================================

class AirdropSendTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        page_ = std::make_unique<falcon::desktop::proto::AirdropPage>();
    }

    void TearDown() override
    {
        for (const PairedDevice& device : LocalStore::instance().paired_devices()) {
            LocalStore::instance().remove_paired_device(device.id);
        }
        LocalStore::instance().clear_share_records();
    }

    static PairedDevice make_device(const QString& id, const QString& name,
                                    const QString& platform)
    {
        PairedDevice device;
        device.id = id;
        device.name = name;
        device.platform = platform;
        device.code = QStringLiteral("123456");
        device.paired_at = 1;
        device.online = true;
        return device;
    }

    /// clear_content 走 deleteLater（proto_page.cpp）：offscreen 测试无事件
    /// 循环，DeferredDelete 不会自动执行——refresh 后显式冲掉待删控件，
    /// findChildren 只见活控件（否则拿到上一轮 refresh 的失效按钮）
    static void refresh_page(AirdropSendTest& self)
    {
        self.page_->refresh();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    static QPushButton* find_device_row(const QWidget& page, const QString& id)
    {
        for (auto* button : page.findChildren<QPushButton*>()) {
            if (button->objectName() == QStringLiteral("deviceRow") &&
                button->property("falcon_item_id") == id) {
                return button;
            }
        }
        return nullptr;
    }

    static QPushButton* find_button(const QWidget& page, const QString& text)
    {
        for (auto* button : page.findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button;
            }
        }
        return nullptr;
    }

    /// 临时源文件（每用例新建，析构自清理）
    QString make_source_file()
    {
        const QString path = temp_dir_.filePath(QStringLiteral("src.bin"));
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly)) {
            return QString();
        }
        file.write("falcon-airdrop-sample");
        file.close();
        return path;
    }

    QTemporaryDir temp_dir_;
    std::unique_ptr<falcon::desktop::proto::AirdropPage> page_;
};

TEST_F(AirdropSendTest, TwoDevicesRequestGoesOnlyToSelectedOne)
{
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-a", QStringLiteral("书房台式机"), QStringLiteral("Linux"))));
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-b", QStringLiteral("客厅笔记本"), QStringLiteral("Windows"))));
    refresh_page(*this);

    // 两台都出现在接收方，初始无选中、发送不可用
    ASSERT_NE(find_device_row(*page_, "dev-a"), nullptr);
    ASSERT_NE(find_device_row(*page_, "dev-b"), nullptr);
    auto* send = find_button(*page_, QStringLiteral("选择文件和接收设备"));
    ASSERT_NE(send, nullptr);
    EXPECT_FALSE(send->isEnabled());

    // The local selection remains single-select and does not enable live sending.
    find_device_row(*page_, "dev-a")->click();
    EXPECT_TRUE(find_device_row(*page_, "dev-a")->isChecked());
    EXPECT_FALSE(find_device_row(*page_, "dev-b")->isChecked());
    EXPECT_FALSE(send->isEnabled());

    const QString path = make_source_file();
    ASSERT_EQ(page_->send_transfer_request(path),
              QStringLiteral("书房台式机"));

    const QVector<ShareRecord> records = LocalStore::instance().share_records();
    ASSERT_EQ(records.size(), 1);  // 恰一条——无广播
    EXPECT_EQ(records.first().target, QStringLiteral("书房台式机"));
    EXPECT_EQ(records.first().method, QStringLiteral("隔空传送"));
    EXPECT_EQ(records.first().content, QStringLiteral("src.bin"));
    EXPECT_EQ(records.first().target.indexOf(QStringLiteral("客厅笔记本")), -1);
}

TEST_F(AirdropSendTest, FileSendOpensTheLivePickerOnlyWhenAvailable)
{
    auto* send = find_button(*page_, QStringLiteral("选择文件和接收设备"));
    ASSERT_NE(send, nullptr);
    int requests = 0;
    QObject::connect(page_.get(), &proto::AirdropPage::choose_local_file_requested,
                     page_.get(), [&requests]() { ++requests; });
    send->click();
    EXPECT_EQ(requests, 0);
    page_->set_file_sending_available(true);
    send->click();
    EXPECT_EQ(requests, 1);
    EXPECT_TRUE(LocalStore::instance().share_records().isEmpty());
}

TEST_F(AirdropSendTest, SendFileRequestCarriesSelectedDeviceId)
{
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-send-1", QStringLiteral("书房台式机"), QStringLiteral("Linux"))));
    page_->refresh();
    page_->select_device(QStringLiteral("dev-send-1"));
    page_->set_file_sending_available(true);

    QString got_preferred = QStringLiteral("unset");
    QObject::connect(page_.get(), &proto::AirdropPage::choose_local_file_requested,
                     [&got_preferred](const QString& pref) { got_preferred = pref; });
    ASSERT_TRUE(QMetaObject::invokeMethod(page_.get(), "on_send_file_clicked", Qt::DirectConnection));
    EXPECT_EQ(got_preferred, QStringLiteral("dev-send-1"));

    page_->select_device(QString());  // when no device selected, carries empty string
    got_preferred = QStringLiteral("unset");
    ASSERT_TRUE(QMetaObject::invokeMethod(page_.get(), "on_send_file_clicked", Qt::DirectConnection));
    EXPECT_TRUE(got_preferred.isEmpty());
}
TEST_F(AirdropSendTest, SwitchingSelectionRetargetsRequest)
{
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-a", QStringLiteral("书房台式机"), QStringLiteral("Linux"))));
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-b", QStringLiteral("客厅笔记本"), QStringLiteral("Windows"))));
    refresh_page(*this);

    // 换选 dev-b 后重发：目标随之只指向 dev-b
    find_device_row(*page_, "dev-b")->click();
    const QString path = make_source_file();
    ASSERT_EQ(page_->send_transfer_request(path),
              QStringLiteral("客厅笔记本"));

    const QVector<ShareRecord> records = LocalStore::instance().share_records();
    ASSERT_EQ(records.size(), 1);
    EXPECT_EQ(records.first().target, QStringLiteral("客厅笔记本"));
    EXPECT_EQ(records.first().target.indexOf(QStringLiteral("书房台式机")), -1);
}

TEST_F(AirdropSendTest, NoSelectionMeansNoRequest)
{
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-a", QStringLiteral("书房台式机"), QStringLiteral("Linux"))));
    refresh_page(*this);

    const QString path = make_source_file();
    EXPECT_TRUE(page_->send_transfer_request(path).isEmpty());
    EXPECT_TRUE(LocalStore::instance().share_records().isEmpty());
}

TEST_F(AirdropSendTest, SelectionDiesWithDeviceRemoval)
{
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-a", QStringLiteral("书房台式机"), QStringLiteral("Linux"))));
    refresh_page(*this);
    find_device_row(*page_, "dev-a")->click();

    // Removing a locally recorded receiver invalidates the local request.
    LocalStore::instance().remove_paired_device("dev-a");
    refresh_page(*this);
    auto* send = find_button(*page_, QStringLiteral("选择文件和接收设备"));
    ASSERT_NE(send, nullptr);
    EXPECT_FALSE(send->isEnabled());
    EXPECT_TRUE(page_->send_transfer_request(make_source_file()).isEmpty());
}

TEST_F(AirdropSendTest, SelectionSurvivesRefresh)
{
    page_->set_file_sending_available(true);
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-a", QStringLiteral("书房台式机"), QStringLiteral("Linux"))));
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-b", QStringLiteral("客厅笔记本"), QStringLiteral("Windows"))));
    refresh_page(*this);
    find_device_row(*page_, "dev-a")->click();
    refresh_page(*this);

    EXPECT_TRUE(find_device_row(*page_, "dev-a")->isChecked());
    EXPECT_FALSE(find_device_row(*page_, "dev-b")->isChecked());
    EXPECT_TRUE(find_button(*page_, QStringLiteral("选择文件和接收设备"))->isEnabled());
}

// ============================================================
// UI-SEND-005：链接传送——完整原链接发选中设备；收到的链接可新建下载
// ============================================================

// 发送双卡走原型 .airdrop-card 完整形态：40×40 accent-soft 图标盘内嵌
// 主题位图 + 尾端 chevron 箭头（字符 glyph ▦/⌗ 已退役）
TEST_F(AirdropSendTest, SendCardsUseThemedIconPlatesAndArrow)
{
    QList<const QLabel*> boxes;
    for (const QLabel* box : page_->findChildren<QLabel*>(
             QStringLiteral("aIconBox"))) {
        boxes << box;
    }
    ASSERT_EQ(boxes.size(), 2);
    for (const QLabel* box : boxes) {
        // 位图挂内层 glyph 标签（与 nodeIconBox 同构），外盒只有 QSS 底
        const QList<QLabel*> glyphs = box->findChildren<QLabel*>();
        ASSERT_EQ(glyphs.size(), 1);
        EXPECT_FALSE(glyphs.first()->pixmap().isNull());
        EXPECT_EQ(glyphs.first()->pixmap().size(), QSize(20, 20));
    }
    // 尾端箭头：每卡一枚 16px 位图
    const QList<QLabel*> arrows =
        page_->findChildren<QLabel*>(QStringLiteral("aArrow"));
    ASSERT_EQ(arrows.size(), 2);
    for (const QLabel* arrow : arrows) {
        EXPECT_FALSE(arrow->pixmap().isNull());
        EXPECT_EQ(arrow->pixmap().size(), QSize(16, 16));
    }
}

// ============================================================
// 跨设备页：隔空传送双卡与 airdrop 页同一形态（原型 .airdrop-card），
// 以及「我的设备」本机卡 foot 的生产真值口径（UI-RD-002 对照轮）
// ============================================================

class CrossDevicePageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        for (const PairedDevice& device : LocalStore::instance().paired_devices()) {
            LocalStore::instance().remove_paired_device(device.id);
        }
        page_ = std::make_unique<falcon::desktop::proto::CrossDevicePage>();
    }

    void TearDown() override
    {
        for (const PairedDevice& device : LocalStore::instance().paired_devices()) {
            LocalStore::instance().remove_paired_device(device.id);
        }
    }

    /// 同 AirdropSendTest::refresh_page：clear_content 走 deleteLater，
    /// offscreen 无事件循环，须显式冲掉待删控件再 findChildren
    void refresh_page()
    {
        page_->refresh();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    std::unique_ptr<falcon::desktop::proto::CrossDevicePage> page_;
};

static QPushButton* find_card_button(const QWidget& page, const QString& text)
{
    for (auto* button : page.findChildren<QPushButton*>()) {
        if (button->text() == text) {
            return button;
        }
    }
    return nullptr;
}

// 双卡走主题图标盘（QrCode / Scan）+ 尾端 chevron，与 airdrop 页同形态；
// 字符 glyph ▦/⌗ 是退役前形态，不得回归。点击双卡分别发
// show_code_requested / pair_code_requested（同原型 data-go 跳屏）。
TEST_F(CrossDevicePageTest, AirdropCardsUseThemedIconPlatesAndArrow)
{
    const QList<QLabel*> boxes =
        page_->findChildren<QLabel*>(QStringLiteral("aIconBox"));
    ASSERT_EQ(boxes.size(), 2);
    for (const QLabel* box : boxes) {
        // 位图挂内层 glyph 标签，外盒只有 QSS 底（同 AirdropSendTest 先例）
        const QList<QLabel*> glyphs = box->findChildren<QLabel*>();
        ASSERT_EQ(glyphs.size(), 1);
        EXPECT_FALSE(glyphs.first()->pixmap().isNull());
        EXPECT_EQ(glyphs.first()->pixmap().size(), QSize(20, 20));
    }
    const QList<QLabel*> arrows =
        page_->findChildren<QLabel*>(QStringLiteral("aArrow"));
    ASSERT_EQ(arrows.size(), 2);
    for (const QLabel* arrow : arrows) {
        EXPECT_FALSE(arrow->pixmap().isNull());
        EXPECT_EQ(arrow->pixmap().size(), QSize(16, 16));
    }

    // 双卡文案逐字 + 无退役 glyph 字符盘
    const QStringList titles = {QStringLiteral("生成传送码"),
                                QStringLiteral("扫码 / 输入对方的码")};
    for (const QString& text : titles) {
        bool saw = false;
        for (auto* label : page_->findChildren<QLabel*>()) {
            if (label->text() == text) {
                saw = true;
                break;
            }
        }
        EXPECT_TRUE(saw) << qPrintable(text);
    }
    for (auto* label : page_->findChildren<QLabel*>()) {
        EXPECT_NE(label->text(), QStringLiteral("▦"));
        EXPECT_NE(label->text(), QStringLiteral("⌗"));
    }

    // 点击双卡发请求：QGridLayout 序 0/1 = 生成传送码 / 扫码输入
    int shown = 0;
    int paired = 0;
    QObject::connect(page_.get(),
                     &falcon::desktop::proto::CrossDevicePage::show_code_requested,
                     page_.get(), [&shown]() { ++shown; });
    QObject::connect(page_.get(),
                     &falcon::desktop::proto::CrossDevicePage::pair_code_requested,
                     page_.get(), [&paired]() { ++paired; });
    const auto cards = page_->findChildren<QPushButton*>(QStringLiteral("navTab"));
    ASSERT_EQ(cards.size(), 2);
    cards.first()->click();
    cards.last()->click();
    EXPECT_EQ(shown, 1);
    EXPECT_EQ(paired, 1);
}

// 本机卡 foot 为生产真值：码由「展示传送码」按需生成（原型展示的是演示码
// 482 913），生产不得把假码写进卡片（18 逻辑同 NasWebPage 先例）。
TEST_F(CrossDevicePageTest, MachineCardFootIsProductionTruth)
{
    bool saw_foot = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("匹配码在「展示传送码」中生成")) {
            saw_foot = true;
        }
        EXPECT_NE(label->text(), QStringLiteral("482 913"));
    }
    EXPECT_TRUE(saw_foot);
    // 原型 n-foot 的「查看匹配码」按钮：生产码按需生成，不摆死按钮（18 逻辑）
    EXPECT_EQ(find_card_button(*page_, QStringLiteral("查看匹配码")), nullptr);
}

// 好友信息卡文案对齐原型（tag.warn 后续阶段 · foot 好友之间可直接传送）
TEST_F(AirdropSendTest, FileAndRecordActionsRemainAccessible)
{
    ASSERT_NE(find_button(*page_, QStringLiteral("选择文件和接收设备")), nullptr);
    auto* records = find_button(*page_, QStringLiteral("查看分享记录"));
    ASSERT_NE(records, nullptr);
    int opened = 0;
    QObject::connect(page_.get(), &proto::AirdropPage::share_records_requested,
                     [&opened] { ++opened; });
    records->click();
    EXPECT_EQ(opened, 1);
}

TEST_F(AirdropSendTest, LinkSendGoesToSelectedDeviceWithCompleteUrl)
{
    // 未选中设备：链接请求拒绝（与文件请求同门）
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-a", QStringLiteral("书房台式机"), QStringLiteral("Linux"))));
    const QString url = QStringLiteral(
        "https://example.com/pkg.tar.zst?a=1&b=%E4%B8%8B%E8%BD%BD#sha256");
    EXPECT_EQ(page_->send_link_request(url), QString());

    refresh_page(*this);
    find_device_row(*page_, "dev-a")->click();
    auto* send_link = find_button(*page_, QStringLiteral("把链接发给选中设备"));
    ASSERT_NE(send_link, nullptr);
    EXPECT_TRUE(send_link->isEnabled());

    ASSERT_EQ(page_->send_link_request(url), QStringLiteral("书房台式机"));
    const QVector<ShareRecord> records = LocalStore::instance().share_records();
    ASSERT_EQ(records.size(), 1);
    EXPECT_EQ(records.first().content, url);  // 完整原链接逐字节入记录
    EXPECT_EQ(records.first().target, QStringLiteral("书房台式机"));

    // 空链接拒收
    EXPECT_EQ(page_->send_link_request(QStringLiteral("   ")), QString());
}

TEST_F(AirdropSendTest, ReceivedLinkOffersNewDownload)
{
    const QString url = QStringLiteral(
        "https://mirror.example.com/falcon-1.0.tar.zst?sig=abc&mirror=cn");
    EXPECT_FALSE(page_->deliver_incoming_link(QStringLiteral("   ")));  // 空拒收
    ASSERT_TRUE(page_->deliver_incoming_link(url));
    refresh_page(*this);

    // 收到的链接完整呈现 + 新建下载按钮发出完整原链接
    auto* download = find_button(*page_, QStringLiteral("新建下载"));
    ASSERT_NE(download, nullptr);
    QString emitted;
    QObject::connect(page_.get(),
                     &falcon::desktop::proto::AirdropPage::create_download_requested,
                     [&](const QString& link) { emitted = link; });
    download->click();
    EXPECT_EQ(emitted, url);

    // 忽略移除该行
    auto* dismiss = find_button(*page_, QStringLiteral("忽略"));
    ASSERT_NE(dismiss, nullptr);
    dismiss->click();
    refresh_page(*this);
    EXPECT_EQ(find_button(*page_, QStringLiteral("新建下载")), nullptr);
}

TEST_F(AirdropSendTest, TransferRecordLifecycleDistinctStates)
{
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-a", QStringLiteral("书房台式机"), QStringLiteral("Linux"))));
    refresh_page(*this);
    find_device_row(*page_, "dev-a")->click();

    const QString url = QStringLiteral("https://example.com/a.bin");
    ASSERT_EQ(page_->send_link_request(url), QStringLiteral("书房台式机"));

    // 发送中：记录落 sending，进度行出现，取消钮可见
    QVector<ShareRecord> records = LocalStore::instance().share_records();
    ASSERT_EQ(records.size(), 1);
    EXPECT_EQ(records.last().status, QStringLiteral("sending"));
    auto* progress = page_->findChild<QLabel*>(
        QStringLiteral("transferProgress"));
    ASSERT_NE(progress, nullptr);
    EXPECT_TRUE(progress->text().contains(QStringLiteral("0%")));
    EXPECT_NE(find_button(*page_, QStringLiteral("取消传送")), nullptr);
    EXPECT_FALSE(page_->report_transfer_progress(1, 0));   // 非法 total
    EXPECT_TRUE(page_->report_transfer_progress(50, 100));
    EXPECT_TRUE(progress->text().contains(QStringLiteral("50%")));

    // 完成：记录落 completed，取消钮随 sending 态消失
    EXPECT_TRUE(page_->transfer_finished(true));
    EXPECT_FALSE(page_->transfer_finished(true));  // 无进行中传送
    records = LocalStore::instance().share_records();
    EXPECT_EQ(records.last().status, QStringLiteral("completed"));
    refresh_page(*this);
    EXPECT_EQ(find_button(*page_, QStringLiteral("取消传送")), nullptr);

    // 失败：failed 可区分，原因进进度行（refresh 走 deleteLater，先冲再找）
    ASSERT_EQ(page_->send_link_request(url), QStringLiteral("书房台式机"));
    EXPECT_TRUE(page_->transfer_finished(false, QStringLiteral("digest")));
    records = LocalStore::instance().share_records();
    EXPECT_EQ(records.last().status, QStringLiteral("failed"));
    refresh_page(*this);
    EXPECT_TRUE(page_->findChild<QLabel*>(QStringLiteral("transferProgress"))
                  ->text()
                  .contains(QStringLiteral("digest")));

    // 取消：canceled 可区分并发出取消信号
    ASSERT_EQ(page_->send_link_request(url), QStringLiteral("书房台式机"));
    QString cancel_signal = QStringLiteral("unset");
    QObject::connect(page_.get(),
                     &falcon::desktop::proto::AirdropPage::transfer_cancel_requested,
                     [&] { cancel_signal = QStringLiteral("fired"); });
    EXPECT_TRUE(page_->transfer_canceled());
    EXPECT_FALSE(page_->transfer_canceled());  // 幂等：无进行中即 false
    records = LocalStore::instance().share_records();
    EXPECT_EQ(cancel_signal, QStringLiteral("fired"));
    EXPECT_EQ(records.size(), 3);
    EXPECT_EQ(records[0].status, QStringLiteral("completed"));
    EXPECT_EQ(records[1].status, QStringLiteral("failed"));
    EXPECT_EQ(records[2].status, QStringLiteral("canceled"));
}

TEST_F(AirdropSendTest, ShareRecordNeverStoresOneTimeCode)
{
    const QString code = LocalStore::instance().issue_code(
        QStringLiteral("session"));
    EXPECT_FALSE(code.isEmpty());
    const int before = LocalStore::instance().share_records().size();

    ShareRecord leak;
    leak.content = code;  // 码原文「123 456」形
    EXPECT_FALSE(LocalStore::instance().add_share_record(leak));
    ShareRecord leak_compact;
    leak_compact.content = code;  // 无空格规范形同样命中
    leak_compact.content.remove(QLatin1Char(' '));
    EXPECT_FALSE(LocalStore::instance().add_share_record(leak_compact));
    ShareRecord leak_target;
    leak_target.target = code;  // target 字段也在守卫面
    leak_target.content = QStringLiteral("x.bin");
    EXPECT_FALSE(LocalStore::instance().add_share_record(leak_target));
    EXPECT_EQ(LocalStore::instance().share_records().size(), before);

    // 良性记录不受误伤（含数字子串但非码本身）
    ShareRecord benign;
    benign.content = QStringLiteral("https://example.com/d?n=432198");
    EXPECT_TRUE(LocalStore::instance().add_share_record(benign));
    EXPECT_EQ(LocalStore::instance().share_records().size(), before + 1);

    // 显示映射：canonical 键可区分，旧自由文本透传
    EXPECT_EQ(share_status_label(QStringLiteral("sending")),
              QObject::tr("发送中"));
    EXPECT_EQ(share_status_label(QStringLiteral("completed")),
              QObject::tr("已完成"));
    EXPECT_EQ(share_status_label(QStringLiteral("canceled")),
              QObject::tr("已取消"));
    EXPECT_EQ(share_status_label(QStringLiteral("failed")), QObject::tr("失败"));
    EXPECT_EQ(share_status_label(QStringLiteral("本机演示")),
              QStringLiteral("本机演示"));
}

TEST_F(AirdropSendTest, RecentTransferTableShowsFileSizeAndStatusBadge)
{
    ASSERT_TRUE(LocalStore::instance().add_paired_device(
        make_device("dev-table", QStringLiteral("书房台式机"), QStringLiteral("Linux"))));
    refresh_page(*this);
    auto* row = find_device_row(*page_, QStringLiteral("dev-table"));
    ASSERT_NE(row, nullptr);
    row->click();

    const QString path = make_source_file();
    ASSERT_FALSE(path.isEmpty());
    ASSERT_EQ(page_->send_transfer_request(path), QStringLiteral("书房台式机"));
    refresh_page(*this);

    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 1);
    auto* content_cell = table->cellWidget(0, 0);
    ASSERT_NE(content_cell, nullptr);
    const auto labels = content_cell->findChildren<QLabel*>();
    ASSERT_EQ(labels.size(), 2);
    EXPECT_EQ(labels.at(0)->text(), QStringLiteral("src.bin"));
    EXPECT_FALSE(labels.at(1)->text().isEmpty());
    auto* status_cell = table->cellWidget(0, 4);
    ASSERT_NE(status_cell, nullptr);
    auto* status = status_cell->findChild<QLabel*>(QStringLiteral("tableBadge"));
    ASSERT_NE(status, nullptr);
    EXPECT_EQ(status->text(), QStringLiteral("发送中"));
    EXPECT_EQ(status->property("badgeRole").toString(), QStringLiteral("info"));
}

// ============================================================
// UI-SEND-007：桌面二维码扫描——屏上展示码直读，与手输同流程
// ============================================================

TEST(QrScanTest, DecodeRoundTripsDisplayedCode)
{
    // 展示端编码什么、扫描端就原样读出什么；两档渲染密度都要读得出
    for (const int scale : {4, 8}) {
        const QImage image = make_qr_image(QStringLiteral("314 159"), 2, scale);
        ASSERT_FALSE(image.isNull());
        EXPECT_EQ(decode_qr_image(image), QStringLiteral("314 159"));
    }
}

TEST(QrScanTest, DecodeReturnsEmptyWithoutQr)
{
    QImage plain(200, 200, QImage::Format_Grayscale8);
    plain.fill(0xFF);
    EXPECT_TRUE(decode_qr_image(plain).isEmpty());
    EXPECT_TRUE(decode_qr_image(QImage()).isEmpty());
}

TEST(QrScanTest, ScanCodeEditIsVisibleAndEditableAfterPasteOrScan)
{
    proto::PairCodeDialog dialog;
    dialog.show();
    dialog.apply_scanned_code(QStringLiteral("482913"));
    auto* scan_edit = dialog.findChild<QLineEdit*>(QStringLiteral("scanCodeEdit"));
    ASSERT_NE(scan_edit, nullptr);
    EXPECT_FALSE(scan_edit->isHidden());
    EXPECT_TRUE(scan_edit->isVisibleTo(&dialog));
    EXPECT_EQ(scan_edit->text(), QStringLiteral("482913"));

    QClipboard* clip = QApplication::clipboard();
    const QString old_clip = clip->text();
    clip->setText(QStringLiteral("111 222"));
    QPushButton* paste_btn = nullptr;
    QPushButton* connect_btn = nullptr;
    for (auto* b : dialog.findChildren<QPushButton*>()) {
        if (b->text() == QStringLiteral("从剪贴板粘贴配对码")) paste_btn = b;
        if (b->text() == QStringLiteral("连接")) connect_btn = b;
    }
    ASSERT_NE(paste_btn, nullptr);
    ASSERT_NE(connect_btn, nullptr);
    paste_btn->click();
    EXPECT_TRUE(scan_edit->isVisibleTo(&dialog));
    EXPECT_EQ(scan_edit->text(), QStringLiteral("111 222"));

    // after user edits code in visible box and clicks connect, submits the edited code
    scan_edit->setText(QStringLiteral("333444"));
    QString got_code;
    QObject::connect(&dialog, &proto::PairCodeDialog::connect_requested,
                     [&](const QString& c, const QString&) { got_code = c; });
    connect_btn->click();
    EXPECT_EQ(got_code, QStringLiteral("333444"));
    clip->setText(old_clip);
}

TEST(QrScanTest, ScannedCodeFollowsManualPairingFlow)
{
    const QString code = LocalStore::instance().issue_code(
        QStringLiteral("airdrop"), 120);

    // 扫描缝把码送进对话框：两框同填（任一模式下都走同一条 emit_connect）
    proto::PairCodeDialog dialog;
    dialog.show();
    dialog.apply_scanned_code(code);
    auto* scan_edit = dialog.findChild<QLineEdit*>(QStringLiteral("scanCodeEdit"));
    auto* manual_edit = dialog.findChild<QLineEdit*>(QStringLiteral("codeEdit"));
    ASSERT_NE(scan_edit, nullptr);
    ASSERT_NE(manual_edit, nullptr);
    EXPECT_EQ(scan_edit->text(), code);
    EXPECT_EQ(manual_edit->text(), code);

    // 与手输完全相同：点同一个「连接」按钮 → 同一非空粗检 → 同一信号
    QPushButton* connect_button = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("连接")) {
            connect_button = button;
        }
    }
    ASSERT_NE(connect_button, nullptr);
    QString requested_code;
    QString requested_endpoint;
    QObject::connect(&dialog, &proto::PairCodeDialog::connect_requested,
                     [&](const QString& got_code, const QString& endpoint) {
                         requested_code = got_code;
                         requested_endpoint = endpoint;
                     });
    connect_button->click();
    QString digits = code;
    digits.remove(QLatin1Char(' '));
    EXPECT_EQ(requested_code, digits);  // 归一后的码进真实配对流程
    // DDC-004a：对端端点随信号带出（默认 127.0.0.1:6800）
    auto* endpoint_edit =
        dialog.findChild<QLineEdit*>(QStringLiteral("peerEndpointEdit"));
    ASSERT_NE(endpoint_edit, nullptr);
    EXPECT_EQ(endpoint_edit->text(), QStringLiteral("127.0.0.1:6800"));
    EXPECT_EQ(requested_endpoint, endpoint_edit->text());
    EXPECT_NE(dialog.result(), QDialog::Accepted) << "点连接后须等异步结果，不立即关窗";
    EXPECT_TRUE(dialog.isVisible());
}

/// DDC-004a 展示码码源缝：注入 provider 后走真实取码（pairStart），
/// 失败置空码 + 错误文案（不落假码）
TEST(QrScanTest, ShowCodeStartsAt120AndExpiresWithoutCopy)
{
    proto::ShowCodeDialog dialog;
    dialog.set_code_provider([](QString*) { return QStringLiteral("482913"); });
    dialog.refresh_code();

    auto labels = dialog.findChildren<QLabel*>();
    QLabel* countdown_label = nullptr;
    QLabel* code_label = nullptr;
    QLabel* qr_label = nullptr;
    for (auto* l : labels) {
        if (l->text().contains(QStringLiteral("秒后失效"))) countdown_label = l;
        if (l->text() == QStringLiteral("482913")) code_label = l;
        if (l->width() >= 150 && l->height() >= 150 && !l->text().contains(QStringLiteral("传送码"))) qr_label = l;
    }
    // more stable lookup: countdown has objectName sectionLabel and text containing seconds
    if (!countdown_label) {
        for (auto* l : labels) if (l->text().contains(QStringLiteral("秒后"))) countdown_label = l;
    }
    ASSERT_NE(countdown_label, nullptr);
    EXPECT_EQ(countdown_label->text(), QStringLiteral("120 秒后失效"));

    EXPECT_TRUE(QMetaObject::invokeMethod(&dialog, "tick_countdown", Qt::DirectConnection));
    EXPECT_EQ(countdown_label->text(), QStringLiteral("119 秒后失效"));
    for (int i = 1; i < 120; ++i) {
        QMetaObject::invokeMethod(&dialog, "tick_countdown", Qt::DirectConnection);
    }

    EXPECT_EQ(countdown_label->text(), QStringLiteral("已失效 · 请刷新"));
    bool saw_expired = false;
    for (auto* l : dialog.findChildren<QLabel*>()) {
        if (l->text() == QStringLiteral("已过期")) saw_expired = true;
    }
    EXPECT_TRUE(saw_expired);

    auto* copy_btn = dialog.findChild<QPushButton*>("showCodeCopyButton");
    ASSERT_NE(copy_btn, nullptr);
    EXPECT_FALSE(copy_btn->isEnabled());

    QClipboard* clip = QApplication::clipboard();
    const QString old_clip = clip->text();
    clip->setText(QStringLiteral("KEEP-CLIP-SENTINEL"));
    EXPECT_TRUE(QMetaObject::invokeMethod(&dialog, "copy_code", Qt::DirectConnection));
    EXPECT_EQ(clip->text(), QStringLiteral("KEEP-CLIP-SENTINEL"));
    clip->setText(old_clip);

    dialog.refresh_code();
    EXPECT_TRUE(copy_btn->isEnabled());
    EXPECT_EQ(countdown_label->text(), QStringLiteral("120 秒后失效"));
    EXPECT_EQ(dialog.current_code(), QStringLiteral("482913"));
}

TEST(QrScanTest, ShowCodeDialogProviderInjection)
{
    proto::ShowCodeDialog dialog;
    dialog.show();
    dialog.set_code_provider([](QString* error) -> QString {
        Q_UNUSED(error);
        return QStringLiteral("FLCN-23456-789AB");
    });
    dialog.refresh_code();
    EXPECT_EQ(dialog.current_code(), QStringLiteral("FLCN-23456-789AB"));

    proto::ShowCodeDialog failed;
    failed.show();
    failed.set_code_provider([](QString* error) -> QString {
        if (error) *error = QStringLiteral("daemon down");
        return {};
    });
    failed.refresh_code();
    EXPECT_TRUE(failed.current_code().isEmpty());
}

/// 屏18 pair-tabs 分段形态：扫码/手输走 segmented_control（checkable
/// 按钮组 + 隐藏 model），高亮跟随程序化切换（apply_scanned_code 路径）
TEST(QrScanTest, PairTabsUseSegmentedControl)
{
    proto::PairCodeDialog dialog;
    dialog.show();

    auto* segmented = dialog.findChild<QWidget*>(QStringLiteral("viewSegmented"));
    ASSERT_NE(segmented, nullptr);
    auto buttons = dialog.findChildren<QPushButton*>(QStringLiteral("viewSegmentButton"));
    ASSERT_EQ(buttons.size(), 2);
    EXPECT_EQ(buttons.at(0)->text(), QStringLiteral("扫码"));
    EXPECT_EQ(buttons.at(1)->text(), QStringLiteral("手动输入"));
    // 初建即对齐 model 当前档：扫码在先
    EXPECT_TRUE(buttons.at(0)->isChecked());
    EXPECT_FALSE(buttons.at(1)->isChecked());
    // model combo 只是同步缝，不落可见
    auto combos = dialog.findChildren<QComboBox*>();
    ASSERT_EQ(combos.size(), 1);
    EXPECT_FALSE(combos.front()->isVisible());

    auto* scan_edit = dialog.findChild<QLineEdit*>(QStringLiteral("scanCodeEdit"));
    auto* manual_edit = dialog.findChild<QLineEdit*>(QStringLiteral("codeEdit"));
    ASSERT_NE(scan_edit, nullptr);
    ASSERT_NE(manual_edit, nullptr);
    EXPECT_TRUE(scan_edit->parentWidget()->isVisible());
    EXPECT_FALSE(manual_edit->parentWidget()->isVisible());

    // 点手输段：双 pane 翻转 + 高亮跟随
    buttons.at(1)->click();
    EXPECT_FALSE(scan_edit->parentWidget()->isVisible());
    EXPECT_TRUE(manual_edit->parentWidget()->isVisible());
    EXPECT_TRUE(buttons.at(1)->isChecked());
    EXPECT_FALSE(buttons.at(0)->isChecked());

    // 程序化切回（apply_scanned_code → set_scan_mode → model）：高亮跟随，
    // 不是只翻 pane——旧裸按钮实现没有这一档
    dialog.apply_scanned_code(QStringLiteral("482 913"));
    EXPECT_TRUE(scan_edit->parentWidget()->isVisible());
    EXPECT_FALSE(manual_edit->parentWidget()->isVisible());
    EXPECT_TRUE(buttons.at(0)->isChecked());
    EXPECT_FALSE(buttons.at(1)->isChecked());
}

/// 登录弹层结构：原型 .logo 居中（22×22 mark 盒 + Falcon 标题）、手机号/
/// 验证码两行（码行 = 输入 + 获取验证码钮）、登录 / 注册 primary 全宽
TEST(QrScanTest, PairConnectStaysOpenShowsErrorAndCancelCloses)
{
    proto::PairCodeDialog dialog;
    dialog.show();
    dialog.apply_scanned_code(QStringLiteral("482913"));
    QPushButton* connect_btn = nullptr;
    QPushButton* cancel_btn = nullptr;
    for (auto* b : dialog.findChildren<QPushButton*>()) {
        if (b->text() == QStringLiteral("连接")) connect_btn = b;
        if (b->text() == QStringLiteral("取消")) cancel_btn = b;
    }
    ASSERT_NE(connect_btn, nullptr);
    ASSERT_NE(cancel_btn, nullptr);
    auto* status = dialog.findChild<QLabel*>(QStringLiteral("pairStatusLabel"));
    ASSERT_NE(status, nullptr);

    int signal_count = 0;
    QObject::connect(&dialog, &proto::PairCodeDialog::connect_requested,
                     [&](const QString&, const QString&) { ++signal_count; });
    connect_btn->click();
    EXPECT_EQ(signal_count, 1);
    EXPECT_TRUE(dialog.isVisible()) << "点连接后弹窗必须保持可见";
    EXPECT_NE(dialog.result(), QDialog::Accepted);

    dialog.set_connecting(true);
    EXPECT_FALSE(connect_btn->isEnabled()) << "连接进行中连接钮禁用防重复提交";

    // drive failure callback: after show_pair_error original dialog stays visible with error text in place and retry enabled
    dialog.set_connecting(false);
    dialog.show_pair_error(QStringLiteral("配对失败：配对码错误或已过期"));
    EXPECT_TRUE(dialog.isVisible());
    EXPECT_TRUE(status->isVisibleTo(&dialog));
    EXPECT_TRUE(status->text().contains(QStringLiteral("配对码错误或已过期")));
    EXPECT_TRUE(connect_btn->isEnabled());

    // Cancel always closes
    cancel_btn->click();
    QApplication::processEvents();
    EXPECT_EQ(dialog.result(), QDialog::Rejected);
    EXPECT_FALSE(dialog.isVisible());
}

TEST(QrScanTest, LoginDialogMatchesPrototypeForm)
{
    proto::LoginDialog dialog;
    dialog.show();

    auto* mark = dialog.findChild<QLabel*>(QStringLiteral("loginMark"));
    ASSERT_NE(mark, nullptr);
    EXPECT_FALSE(mark->pixmap().isNull());
    EXPECT_EQ(mark->width(), 22);
    EXPECT_EQ(mark->height(), 22);

    auto* title = dialog.findChild<QLabel*>(QStringLiteral("heroTitle"));
    ASSERT_NE(title, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("Falcon"));

    auto edits = dialog.findChildren<QLineEdit*>();
    ASSERT_EQ(edits.size(), 2);
    EXPECT_EQ(edits.at(0)->placeholderText(), QStringLiteral("请输入手机号"));
    EXPECT_EQ(edits.at(1)->placeholderText(), QStringLiteral("请输入 6 位验证码"));
    EXPECT_EQ(edits.at(1)->maxLength(), 7);

    QPushButton* request = nullptr;
    QPushButton* login = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("获取验证码")) {
            request = button;
        }
        if (button->text() == QStringLiteral("登录 / 注册")) {
            login = button;
        }
    }
    ASSERT_NE(request, nullptr);
    ASSERT_NE(login, nullptr);
    EXPECT_EQ(login->objectName(), QStringLiteral("primaryButton"));
    // 登录钮全宽（原型 width:100%）：与弹层同宽减边距
    EXPECT_GE(login->width(), 360);
}

/// 编辑资料弹层：头像换 .avatar.lg 大盘（60×60 accent-soft 盘 + 首字母，
/// 同账号页资料行）、ID 说明挂 muted caption、ID 只读
TEST(QrScanTest, EditProfileAvatarUsesLargePlate)
{
    proto::EditProfileDialog dialog;
    dialog.show();

    const QString nickname = LocalStore::instance().profile().nickname;
    auto* avatar = dialog.findChild<QLabel*>(QStringLiteral("avatarPlate"));
    ASSERT_NE(avatar, nullptr);
    EXPECT_TRUE(avatar->property("avatarLg").toBool());
    EXPECT_EQ(avatar->width(), 60);
    EXPECT_EQ(avatar->height(), 60);
    EXPECT_EQ(avatar->text(),
              nickname.isEmpty() ? QStringLiteral("?")
                                 : nickname.left(1).toUpper());

    auto edits = dialog.findChildren<QLineEdit*>();
    ASSERT_EQ(edits.size(), 2);
    EXPECT_EQ(edits.at(0)->text(), nickname);
    EXPECT_TRUE(edits.at(1)->isReadOnly());
    EXPECT_EQ(edits.at(1)->text(), LocalStore::instance().profile().id);

    auto* id_note = dialog.findChild<QLabel*>(QStringLiteral("summaryCaption"));
    ASSERT_NE(id_note, nullptr);
    EXPECT_EQ(id_note->text(), QStringLiteral("ID 由系统生成，不可修改"));

    QPushButton* save = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("保存")) {
            save = button;
        }
    }
    ASSERT_NE(save, nullptr);
    EXPECT_EQ(save->objectName(), QStringLiteral("primaryButton"));
}

// ============================================================
// UI-RD-002 好友屏对照：.avatar 首字母头像盘、.friend-row 行形态
// （.btn.sm 行内钮、行分隔线末行免除）、节头两行（h3 + tiny 副行）
// ============================================================

class FriendsPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        LocalStore& store = LocalStore::instance();
        FriendRequest request;
        request.id = QStringLiteral("req-lin");
        request.name = QStringLiteral("lin");
        request.message = QStringLiteral("通过匹配码请求添加");
        request.created_at = 1760000000;
        ASSERT_TRUE(store.add_friend_request(request));
        ASSERT_TRUE(store.add_friend(
            make_friend(QStringLiteral("fr-zhang"), QStringLiteral("zhang"), 2,
                        QStringLiteral("最近传送 3 天前"))));
        ASSERT_TRUE(store.add_friend(
            make_friend(QStringLiteral("fr-wang"), QStringLiteral("wang"), 1,
                        QStringLiteral("最近传送 昨天"))));
        ASSERT_TRUE(store.add_friend(
            make_friend(QStringLiteral("fr-chen"), QStringLiteral("chen"), 3,
                        QStringLiteral("在 1 个分享组中"))));
        page_ = std::make_unique<falcon::desktop::proto::FriendsPage>();
    }

    void TearDown() override
    {
        LocalStore& store = LocalStore::instance();
        for (const Friend& item : store.friends()) {
            store.remove_friend(item.id);
        }
        for (const FriendRequest& request : store.friend_requests()) {
            store.resolve_friend_request(request.id, false);
        }
    }

    static Friend make_friend(const QString& id, const QString& name,
                              int device_count, const QString& note)
    {
        Friend item;
        item.id = id;
        item.name = name;
        item.device_count = device_count;
        item.note = note;
        item.added_at = 1760000000;
        return item;
    }

    static QWidget* find_row_by_button(const QWidget& page, const QString& text)
    {
        for (auto* button : page.findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button->parentWidget();
            }
        }
        return nullptr;
    }

    std::unique_ptr<falcon::desktop::proto::FriendsPage> page_;
};

TEST_F(FriendsPageTest, LocalTransferEmitsSignalWithoutFakeShareRecord)
{
    int transfer_sig = 0;
    QString got_id, got_name;
    QObject::connect(page_.get(), &proto::FriendsPage::transfer_to_friend_requested,
                     [&](const QString& id, const QString& name) {
                         ++transfer_sig; got_id = id; got_name = name;
                     });
    QPushButton* transfer = nullptr;
    for (auto* b : page_->findChildren<QPushButton*>()) {
        if (b->text() == QStringLiteral("传送文件")
            && b->property("falcon_item_id").toString() == QStringLiteral("fr-zhang")) {
            transfer = b;
        }
    }
    ASSERT_NE(transfer, nullptr);
    EXPECT_TRUE(transfer->isEnabled()) << "本地好友 presence 未知不强制禁用";
    const int records_before = LocalStore::instance().share_records().size();

    // inline button order: Message then Send file
    QWidget* actions = transfer->parentWidget();
    ASSERT_NE(actions, nullptr);
    QStringList order;
    for (int i = 0; i < actions->layout()->count(); ++i) {
        if (auto* w = actions->layout()->itemAt(i)->widget()) {
            if (auto* b = qobject_cast<QPushButton*>(w)) order << b->text();
        }
    }
    ASSERT_GE(order.size(), 2);
    EXPECT_EQ(order.at(0), QStringLiteral("发消息"));
    EXPECT_EQ(order.at(1), QStringLiteral("传送文件"));

    transfer->click();
    EXPECT_EQ(transfer_sig, 1);
    EXPECT_EQ(got_id, QStringLiteral("fr-zhang"));
    EXPECT_EQ(got_name, QStringLiteral("zhang"));
    EXPECT_EQ(LocalStore::instance().share_records().size(), records_before)
        << "点传送文件不再写「本机演示」假分享记录";
}

TEST_F(FriendsPageTest, AvatarPlatesUseFirstLetterRoundForm)
{
    const auto plates = page_->findChildren<QLabel*>(QStringLiteral("avatarPlate"));
    ASSERT_EQ(plates.size(), 4); // 1 请求 + 3 好友
    QSet<QString> letters;
    for (const QLabel* plate : plates) {
        ASSERT_EQ(plate->size(), QSize(36, 36));
        letters.insert(plate->text());
    }
    // 原型 .avatar 首字母：lin/zhang/wang/chen → L/Z/W/C（此前 ◉/F 固定字符）
    EXPECT_TRUE(letters.contains(QStringLiteral("L")));
    EXPECT_TRUE(letters.contains(QStringLiteral("Z")));
    EXPECT_TRUE(letters.contains(QStringLiteral("W")));
    EXPECT_TRUE(letters.contains(QStringLiteral("C")));
}

TEST_F(FriendsPageTest, RequestRowButtonsUseSmallForms)
{
    QPushButton* reject = nullptr;
    QPushButton* accept = nullptr;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("忽略")) {
            reject = button;
        }
        if (button->text() == QStringLiteral("接受")) {
            accept = button;
        }
    }
    ASSERT_NE(reject, nullptr);
    ASSERT_NE(accept, nullptr);
    // 原型 .friend-row：忽略 = .btn.sm、接受 = .btn.sm.primary（小号主钮）
    EXPECT_EQ(reject->objectName(), QStringLiteral("smButton"));
    EXPECT_EQ(accept->objectName(), QStringLiteral("primaryButton"));
    EXPECT_TRUE(accept->property("btnSm").toBool());
}

TEST_F(FriendsPageTest, FriendRowsCarryInlineTransferAndDelete)
{
    int transfer = 0;
    int remove = 0;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("传送文件")) {
            EXPECT_EQ(button->objectName(), QStringLiteral("smButton"));
            ++transfer;
        }
        if (button->text() == QStringLiteral("删除")) {
            // 生产自有本地 CRUD（原型无此动作）：并入行内，ghost danger 形态
            EXPECT_EQ(button->objectName(), QStringLiteral("smButton"));
            EXPECT_TRUE(button->property("dangerRole").toBool());
            ++remove;
        }
    }
    EXPECT_EQ(transfer, 3);
    EXPECT_EQ(remove, 3);
    // 删除钮在行内（与传送文件同一父容器），不再独占一行
    QWidget* row = find_row_by_button(*page_, QStringLiteral("传送文件"));
    ASSERT_NE(row, nullptr);
    bool same_row = false;
    for (auto* button : row->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("删除")) {
            same_row = true;
        }
    }
    EXPECT_TRUE(same_row);
}

TEST_F(FriendsPageTest, CardHeadersUseTwoLinePrototypeForm)
{
    const QStringList texts = {
        QStringLiteral("好友请求"),
        QStringLiteral("1 条待处理"),
        QStringLiteral("我的好友"),
        QStringLiteral("3 人 · 好友之间可直接隔空传送，无需每次输码"),
    };
    for (const QString& text : texts) {
        bool found = false;
        for (auto* label : page_->findChildren<QLabel*>()) {
            if (label->text() == text) {
                found = true;
            }
        }
        EXPECT_TRUE(found) << "missing label: " << qPrintable(text);
    }
}

// 原型好友页头「添加好友」是 .btn.sm（带 #i-plus 小号描边钮），不是主按钮。
TEST_F(FriendsPageTest, HeaderAddButtonUsesSmallForm)
{
    QPushButton* add = nullptr;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("添加好友")) {
            add = button;
        }
    }
    ASSERT_NE(add, nullptr);
    EXPECT_EQ(add->objectName(), QStringLiteral("smButton"));
    EXPECT_FALSE(add->icon().isNull()) << "原型主操作带 plus 图标";
}

TEST_F(FriendsPageTest, RowSeparatorsSkipLastRow)
{
    // 原型 .friend-row 行间分隔线：末行免除——3 好友行出 2 条；单请求行 0 条
    EXPECT_EQ(page_->findChildren<QWidget*>(QStringLiteral("friendRow")).size(), 2);
}

// ============================================================
// UI-RD-002 account 屏：资料行大头像、纯文本统计列、芯片步骤条、
// 节头两行化（原型 .avatar.lg / .profile-stats / .flow .step）
// ============================================================

class AccountPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        profile.id = QStringLiteral("8f2c9a1d");
        profile.nickname = QStringLiteral("Falcon 用户");
        profile.phone = QStringLiteral("138****0000");
        profile.logged_in = false;
        profile.updated_at = 1760000000;
        store.save_profile(profile);
        ASSERT_TRUE(store.add_friend(
            make_friend(QStringLiteral("fr-zhang"), QStringLiteral("zhang"))));
        page_ = std::make_unique<falcon::desktop::proto::AccountPage>();
    }

    void TearDown() override
    {
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        store.save_profile(profile);
        for (const Friend& item : store.friends()) {
            store.remove_friend(item.id);
        }
    }

    static Friend make_friend(const QString& id, const QString& name)
    {
        Friend item;
        item.id = id;
        item.name = name;
        item.device_count = 1;
        item.note = QStringLiteral("最近传送 昨天");
        item.added_at = 1760000000;
        return item;
    }

    std::unique_ptr<falcon::desktop::proto::AccountPage> page_;
};

TEST_F(AccountPageTest, ProfileAvatarUsesLargeRoundPlate)
{
    // 原型 .avatar.lg：60×60 圆盘（半径 30）+ avatarLg 属性挂 QSS 变体
    const auto plates = page_->findChildren<QLabel*>(QStringLiteral("avatarPlate"));
    ASSERT_EQ(plates.size(), 1);
    auto* avatar = plates.front();
    EXPECT_EQ(avatar->property("avatarLg").toBool(), true);
    EXPECT_EQ(avatar->width(), 60);
    EXPECT_EQ(avatar->height(), 60);
    EXPECT_EQ(avatar->text(), QStringLiteral("F"));
}

TEST_F(AccountPageTest, ProfileStatsUsePlainAccentColumns)
{
    // 原型 .profile-stats 是纯文本数字列（accent 18px），不是 stat_card 卡片：
    // 4 个 #profileStatValue，且统计条内不含嵌套 summaryCard 卡
    const auto values = page_->findChildren<QLabel*>(QStringLiteral("profileStatValue"));
    ASSERT_EQ(values.size(), 4);
    auto* stats = page_->findChild<QWidget*>(QStringLiteral("profileStats"));
    ASSERT_NE(stats, nullptr);
    EXPECT_EQ(stats->findChildren<QWidget*>(QStringLiteral("summaryCard")).size(), 0);
}

TEST_F(AccountPageTest, ProfileRowCarriesIdAndLoginMethod)
{
    // 原型资料行副行「ID: … · 登录方式」：本地模式落「本地模式」
    bool found = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("8f2c9a1d"))) {
            EXPECT_NE(label->text().indexOf(QStringLiteral("本地模式")), -1);
            found = true;
        }
    }
    EXPECT_TRUE(found);
}

TEST_F(AccountPageTest, DeviceManageViewScrollsOrSignalsInsteadOfFriends)
{
    int friends = 0, device_req = 0;
    QObject::connect(page_.get(), &proto::AccountPage::friends_requested, [&friends]() { ++friends; });
    QObject::connect(page_.get(), &proto::AccountPage::device_management_requested,
                     [&device_req]() { ++device_req; });
    bool title_found = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("登录设备管理")) title_found = true;
    }
    EXPECT_TRUE(title_found);
    QPushButton* view_btn = nullptr;
    for (auto* b : page_->findChildren<QPushButton*>()) {
        if (b->property("deviceManageView").toBool()) view_btn = b;
    }
    ASSERT_NE(view_btn, nullptr);
    // unsigned / no session card: emit device_management_requested, no longer emit friends_requested
    view_btn->click();
    EXPECT_EQ(friends, 0);
    EXPECT_EQ(device_req, 1);
}

TEST_F(AccountPageTest, SecurityHeaderTwoLineAndDeviceRowSuffix)
{
    // 节头两行化：「账号安全」标题 +「登录方式与可信设备管理」副行；
    // 设备管理副行带「移除后需重新配对」后缀（原型语义）
    bool has_title = false;
    bool has_caption = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("账号安全")) {
            has_title = true;
        }
        if (label->text() == QStringLiteral("登录方式与可信设备管理")) {
            has_caption = true;
        }
        if (label->text().contains(QStringLiteral("移除后需重新配对"))) {
            EXPECT_NE(label->text().indexOf(QStringLiteral("台设备已配对")), -1);
        }
    }
    EXPECT_TRUE(has_title);
    EXPECT_TRUE(has_caption);
}

TEST_F(AccountPageTest, ProfileOpensFromAccountCard)
{
    int opened = 0;
    QObject::connect(page_.get(), &proto::AccountPage::home_requested, [&opened] { ++opened; });
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("我的主页")) button->click();
    }
    EXPECT_EQ(opened, 1);
}

TEST_F(AccountPageTest, RelationsHeaderTwoLineAndEditButtonSmallForm)
{
    // 关系能力节头两行化 + 编辑资料走 .btn.sm（#smButton）
    bool has_relations_caption = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("本机数据可用")) {
            has_relations_caption = true;
        }
    }
    EXPECT_TRUE(has_relations_caption);
    bool has_sm_edit = false;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("编辑资料")) {
            EXPECT_EQ(button->objectName(), QStringLiteral("smButton"));
            has_sm_edit = true;
        }
    }
    EXPECT_TRUE(has_sm_edit);
}

// ============================================================
// 账号页接账号服务端（ACC-SRV-004）：设备节渲染 / 确认 / 解绑
// 真 QTcpServer 假 accountd + 注入 NAM 的 AccountClient + 真页面。
// ============================================================

class AccountPageServerTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(server_.start());
        client_ = std::make_unique<AccountClient>(&nam_);
        client_->set_server_url(server_.url());
        client_->set_store_path(QDir(temp_dir_.path()).filePath("account_identity.json"));
        page_ = std::make_unique<proto::AccountPage>();
        page_->set_account_client(client_.get());
        // gtest fixture 非 QObject：上下文取 client_（QObject），lambda 设标志
        QObject::connect(client_.get(), &AccountClient::devices_loaded,
                         client_.get(),
                         [this](const QList<BoundDevice>&, const QList<PendingDevice>&) {
                             devices_arrived_ = true;
                         });
        QObject::connect(client_.get(), &AccountClient::sessions_loaded,
                         client_.get(),
                         [this](const QList<AccountSession>&) {
                             ++session_responses_;
                         });
        QObject::connect(client_.get(), &AccountClient::sessions_failed,
                         client_.get(),
                         [this](const QString&, const QString& message) {
                             ++session_failures_;
                             last_session_error_ = message;
                         });
    }

    void TearDown() override
    {
        client_.reset();
        server_.close();
    }

    /// 邮箱验证码登录换取令牌（signed_in 后页面设备节才有内容）
    void sign_in()
    {
        server_.set_next_result(verify_ok());
        client_->verify_code("a@b.com", "123456", "register");
        ASSERT_TRUE(falcon::desktop::test::spin_until(
            [this]() { return client_->is_signed_in(); }));
    }

    /// 装一台待确认 + 一台已绑定设备，触发页面设备节重渲染
    void seed_devices()
    {
        server_.set_handler([](const RecordedRequest& req) {
            if (req.method == "GET" && req.path == "/api/v1/devices") {
                QJsonObject pending;
                pending["id"] = "dev_pending";
                pending["display_code"] = "A7F3K2";
                pending["name"] = "书房 Mac";
                QJsonObject bound;
                bound["id"] = "dev_bound";
                bound["name"] = "客厅 Windows";
                bound["fingerprint"] = "fp-abc123";
                QJsonArray pending_arr;
                pending_arr.append(pending);
                QJsonArray bound_arr;
                bound_arr.append(bound);
                QJsonObject obj;
                obj["devices"] = bound_arr;
                obj["pending"] = pending_arr;
                return json_result(200, obj);
            }
            return json_result(204, QJsonObject());
        });
        devices_arrived_ = false;
        client_->fetch_devices();
        ASSERT_TRUE(falcon::desktop::test::spin_until(
            [this]() { return devices_arrived_; }));
    }

    /// 装当前会话与另一设备会话，并为远程注销提供可读回列表。
    void seed_sessions()
    {
        session_rows_ = QJsonArray();
        QJsonObject current_device;
        current_device["id"] = "dev_current";
        current_device["name"] = "本机 Windows";
        QJsonObject current;
        current["id"] = "ses_current";
        current["device"] = current_device;
        current["current"] = true;
        current["created_at"] = 1765700000000LL;
        current["last_seen_at"] = 1765700100000LL;
        session_rows_.append(current);

        QJsonObject remote_device;
        remote_device["id"] = "dev_remote";
        remote_device["name"] = "书房 Mac";
        QJsonObject remote;
        remote["id"] = "ses_remote";
        remote["device"] = remote_device;
        remote["current"] = false;
        remote["created_at"] = 1765600000000LL;
        remote["last_seen_at"] = 1765690000000LL;
        session_rows_.append(remote);

        server_.set_handler([this](const RecordedRequest& req) {
            if (req.method == "GET" && req.path == "/api/v1/sessions") {
                QJsonObject body;
                body["sessions"] = session_rows_;
                return json_result(200, body);
            }
            const QString prefix = QStringLiteral("/api/v1/sessions/");
            if (req.method == "DELETE" && req.path.startsWith(prefix)) {
                const QString id = req.path.mid(prefix.size());
                QJsonArray remaining;
                for (const auto& row : session_rows_) {
                    if (row.toObject().value(QStringLiteral("id")).toString() != id) {
                        remaining.append(row);
                    }
                }
                session_rows_ = remaining;
                return json_result(204, QJsonObject());
            }
            return json_result(204, QJsonObject());
        });

        const int responses_before = session_responses_;
        client_->fetch_sessions();
        ASSERT_TRUE(falcon::desktop::test::spin_until([this, responses_before]() {
            return session_responses_ > responses_before;
        }));
    }

    /// 按文本找按钮（页面内唯一）
    QPushButton* find_button(const QString& text)
    {
        for (auto* button : page_->findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button;
            }
        }
        return nullptr;
    }

    /// 假服务器是否收到某条请求
    bool server_saw(const QString& method, const QString& path)
    {
        for (const auto& r : server_.requests()) {
            if (r.method == method && r.path == path) {
                return true;
            }
        }
        return false;
    }

    falcon::desktop::test::FakeAccountd server_;
    QNetworkAccessManager nam_;
    std::unique_ptr<AccountClient> client_;
    std::unique_ptr<proto::AccountPage> page_;
    QTemporaryDir temp_dir_;
    bool devices_arrived_ = false;
    int session_responses_ = 0;
    int session_failures_ = 0;
    QString last_session_error_;
    QJsonArray session_rows_;
};

TEST_F(AccountPageServerTest, DeviceSectionHiddenBeforeLogin)
{
    // 未登录时账号页不渲染云端设备节（build_device_section 早返回）
    for (auto* label : page_->findChildren<QLabel*>()) {
        EXPECT_NE(label->text(), QStringLiteral("云端可信设备"));
    }
}

TEST_F(AccountPageServerTest, CloudProfileIsLoadedAndRenderedOnTheAccountPage)
{
    server_.set_handler([](const RecordedRequest& req) {
        if (req.method == "POST" && req.path == "/api/v1/auth/verify-code") {
            return verify_ok();
        }
        if (req.method == "GET" && req.path == "/api/v1/profile") {
            QJsonObject profile;
            profile["falcon_id"] = "falcon_cloud_123";
            profile["email"] = "cloud@example.com";
            profile["nickname"] = "云端昵称";
            return json_result(200, profile);
        }
        return json_result(204, QJsonObject());
    });
    sign_in();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this]() {
        return client_->identity().nickname == QStringLiteral("云端昵称");
    }));

    bool rendered_cloud_name = false;
    bool rendered_cloud_id = false;
    for (const auto* label : page_->findChildren<QLabel*>()) {
        if (label->objectName() == QStringLiteral("rowLabel")
            && label->text() == QStringLiteral("云端昵称")) {
            rendered_cloud_name = true;
        }
        if (label->text().contains(QStringLiteral("falcon_cloud_123"))) {
            rendered_cloud_id = true;
        }
    }
    EXPECT_TRUE(rendered_cloud_name);
    EXPECT_TRUE(rendered_cloud_id);

}

TEST_F(AccountPageServerTest, DeviceSectionRendersAfterLoginAndFetch)
{
    sign_in();
    seed_devices();

    bool has_title = false;
    bool has_caption = false;
    bool has_pending = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("云端可信设备")) {
            has_title = true;
        }
        if (label->text() == QStringLiteral("账号服务端记录的登录设备：可确认新设备、解绑旧设备")) {
            has_caption = true;
        }
        if (label->text().contains(QStringLiteral("A7F3K2"))) {
            has_pending = true;
        }
    }
    EXPECT_TRUE(has_title);
    EXPECT_TRUE(has_caption);
    EXPECT_TRUE(has_pending);
}

TEST_F(AccountPageServerTest, ConfirmButtonPostsDeviceConfirmWithBearer)
{
    sign_in();
    seed_devices();

    // 待确认行「确认」按钮：点击 → POST /devices/dev_pending/confirm，带 Bearer
    QPushButton* confirm_button = find_button(QStringLiteral("确认"));
    ASSERT_NE(confirm_button, nullptr);
    confirm_button->click();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this]() {
        return server_saw(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/devices/dev_pending/confirm"));
    }));

    EXPECT_TRUE(server_saw("POST", "/api/v1/devices/dev_pending/confirm"));
    bool bearer_ok = false;
    for (const auto& r : server_.requests()) {
        if (r.method == "POST" && r.path == "/api/v1/devices/dev_pending/confirm") {
            bearer_ok = r.authorization.startsWith("Bearer at_1");
        }
    }
    EXPECT_TRUE(bearer_ok);
}

TEST_F(AccountPageServerTest, RevokeButtonDeletesDeviceWithBearer)
{
    sign_in();
    seed_devices();

    // 已绑定行「解绑」按钮：点击 → DELETE /devices/dev_bound，带 Bearer
    QPushButton* revoke_button = find_button(QStringLiteral("解绑"));
    ASSERT_NE(revoke_button, nullptr);
    revoke_button->click();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this]() {
        return server_saw(QStringLiteral("DELETE"),
                          QStringLiteral("/api/v1/devices/dev_bound"));
    }));

    EXPECT_TRUE(server_saw("DELETE", "/api/v1/devices/dev_bound"));
    bool bearer_ok = false;
    for (const auto& r : server_.requests()) {
        if (r.method == "DELETE" && r.path == "/api/v1/devices/dev_bound") {
            bearer_ok = r.authorization.startsWith("Bearer at_1");
        }
    }
    EXPECT_TRUE(bearer_ok);
}

TEST_F(AccountPageServerTest, LoginSessionsShowCurrentAndRemoteDevices)
{
    sign_in();
    seed_sessions();

    bool current_visible = false;
    bool remote_visible = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        current_visible |= label->text() == QStringLiteral("本机 Windows");
        remote_visible |= label->text() == QStringLiteral("书房 Mac");
    }
    EXPECT_TRUE(current_visible);
    EXPECT_TRUE(remote_visible);
    auto* revoke = find_button(QStringLiteral("注销此会话"));
    ASSERT_NE(revoke, nullptr);
    EXPECT_EQ(revoke->property("falcon_item_id").toString(),
              QStringLiteral("ses_remote"));
    EXPECT_EQ(page_->findChildren<QPushButton*>(
                  QStringLiteral("revokeSessionButton")).size(),
              1);
    EXPECT_NE(find_button(QStringLiteral("退出")), nullptr);
}

TEST_F(AccountPageServerTest, SignedInDeviceManageViewScrollsToSessionsCard)
{
    sign_in();
    seed_sessions();
    int friends = 0, device_req = 0;
    QObject::connect(page_.get(), &proto::AccountPage::friends_requested, [&friends]() { ++friends; });
    QObject::connect(page_.get(), &proto::AccountPage::device_management_requested,
                     [&device_req]() { ++device_req; });
    auto* card = page_->findChild<QWidget*>(QStringLiteral("accountSessionsCard"));
    ASSERT_NE(card, nullptr);

    bool session_sub = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("个登录会话"))) session_sub = true;
    }
    EXPECT_TRUE(session_sub) << "已登录副行须用会话数";

    QPushButton* view_btn = nullptr;
    for (auto* b : page_->findChildren<QPushButton*>()) {
        if (b->property("deviceManageView").toBool()) view_btn = b;
    }
    ASSERT_NE(view_btn, nullptr);
    view_btn->click();
    EXPECT_EQ(friends, 0);
    EXPECT_EQ(device_req, 0) << "有本页会话卡时只滚动定位不跳页";
    EXPECT_TRUE(card->property("scrollTargetRequested").toBool());
}

TEST_F(AccountPageServerTest, RevokingRemoteSessionDeletesItAndRefreshesTheList)
{
    sign_in();
    seed_sessions();

    QPushButton* revoke = find_button(QStringLiteral("注销此会话"));
    ASSERT_NE(revoke, nullptr);
    EXPECT_EQ(revoke->property("falcon_item_id").toString(),
              QStringLiteral("ses_remote"));
    const int responses_before_revoke = session_responses_;
    revoke->click();

    ASSERT_TRUE(falcon::desktop::test::spin_until([this, responses_before_revoke]() {
        return session_responses_ > responses_before_revoke
               && find_button(QStringLiteral("注销此会话")) == nullptr;
    }));
    EXPECT_TRUE(server_saw("DELETE", "/api/v1/sessions/ses_remote"));

    bool current_visible = false;
    bool remote_visible = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        current_visible |= label->text() == QStringLiteral("本机 Windows");
        remote_visible |= label->text() == QStringLiteral("书房 Mac");
    }
    EXPECT_TRUE(current_visible);
    EXPECT_FALSE(remote_visible);

    bool bearer_ok = false;
    for (const auto& req : server_.requests()) {
        if (req.method == "DELETE" && req.path == "/api/v1/sessions/ses_remote") {
            bearer_ok = req.authorization.startsWith("Bearer at_1");
        }
    }
    EXPECT_TRUE(bearer_ok);
}

TEST_F(AccountPageServerTest, FailedSessionFetchShowsAnErrorInsteadOfAnEmptyList)
{
    sign_in();
    server_.set_handler([](const RecordedRequest& req) {
        if (req.method == "GET" && req.path == "/api/v1/sessions") {
            return error_result(503, "temporarily_unavailable", "try again later");
        }
        return json_result(204, QJsonObject());
    });
    const int failures_before = session_failures_;
    client_->fetch_sessions();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this, failures_before]() {
        return session_failures_ > failures_before;
    }));

    bool shows_error = false;
    bool claims_empty = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        shows_error |= label->text().contains(last_session_error_);
        claims_empty |= label->text() == QStringLiteral("暂无其他登录会话");
    }
    EXPECT_TRUE(shows_error);
    EXPECT_FALSE(claims_empty);
}

TEST_F(AccountPageServerTest, LogoutButtonRevokesTheCurrentSession)
{
    sign_in();
    ASSERT_NE(find_button(QStringLiteral("退出")), nullptr);

    find_button(QStringLiteral("退出"))->click();
    ASSERT_TRUE(falcon::desktop::test::spin_until([this]() {
        return !client_->is_signed_in()
               && find_button(QStringLiteral("登录")) != nullptr;
    }));

    EXPECT_TRUE(server_saw("POST", "/api/v1/auth/logout"));
    EXPECT_EQ(find_button(QStringLiteral("退出")), nullptr);
    EXPECT_EQ(find_button(QStringLiteral("注销此会话")), nullptr);
}

// ============================================================
// 好友/分享组页接账号服务端（ACC-SRV-005 / UI-SOC-001、003~006）
// 真 QTcpServer 假 accountd + 注入 NAM 的 AccountClient + 真页面；
// 动作路由（POST/DELETE 路径 + Bearer 头）与云端节渲染逐条钉住。
// ============================================================

namespace {

class SocialCloudPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(server_.start());
        client_ = std::make_unique<AccountClient>(&nam_);
        client_->set_server_url(server_.url());
        client_->set_store_path(QDir(temp_dir_.path()).filePath("account_identity.json"));
        // 登录一律走 verify_ok（客户端登录换取 at_1/rt_1）
        server_.set_next_result(verify_ok());
    }

    void TearDown() override
    {
        client_.reset();
        server_.close();
    }

    /// 装一套脚本化路由：登录 + 关系/组的读写面。动作后客户端会重拉
    /// 对应 GET，路由对 GET 恒回同一份快照。
    void route_relational(const QJsonObject& friends_requests_body,
                          const QJsonObject& friends_body,
                          const QJsonObject& groups_body)
    {
        // 按值捕获：入参绑定到 SetUp 局部量，SetUp 返回后即失效，
        // 引用捕获会让 lambda 在请求到达时读已销毁的栈。
        server_.set_handler([friends_requests_body, friends_body, groups_body](
            const RecordedRequest& req) -> ScriptResult {
            if (req.method == "POST" && req.path == "/api/v1/auth/verify-code") {
                return verify_ok();
            }
            if (req.method == "GET" && req.path == "/api/v1/friends/requests") {
                return json_result(200, friends_requests_body);
            }
            if (req.method == "GET" && req.path == "/api/v1/friends") {
                return json_result(200, friends_body);
            }
            if (req.method == "GET" && req.path == "/api/v1/groups") {
                return json_result(200, groups_body);
            }
            // 所有 POST/DELETE/PUT 动作：200（客户端据此重拉 GET）
            return json_result(200, QJsonObject());
        });
    }

    /// 邮箱验证码登录换取令牌（sign_in 后页面才有云端节）
    void sign_in()
    {
        client_->verify_code("a@b.com", "123456", "register");
        ASSERT_TRUE(spin_until([this]() { return client_->is_signed_in(); }));
    }

    /// 按文本找按钮
    QPushButton* find_button(const QString& text)
    {
        for (auto* button : page_view_->findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button;
            }
        }
        return nullptr;
    }

    /// 按文本 + 行标识 property 找按钮（好友/组行携带 falcon_id 或组 id）
    QPushButton* find_button_with_id(const QString& text, const QString& id)
    {
        for (auto* button : page_view_->findChildren<QPushButton*>()) {
            if (button->text() == text
                && button->property("falcon_item_id").toString() == id) {
                return button;
            }
        }
        return nullptr;
    }

    /// 等待云端节渲染出某段文本（异步拉取完成后页面才重渲染）
    bool wait_for_label(const QString& text)
    {
        return spin_until([this, text]() {
            for (auto* label : page_view_->findChildren<QLabel*>()) {
                if (label->text() == text) {
                    return true;
                }
            }
            return false;
        });
    }

    /// 等待带指定 id 的动作按钮出现
    bool wait_for_button_with_id(const QString& text, const QString& id)
    {
        return spin_until([this, text, id]() {
            return find_button_with_id(text, id) != nullptr;
        });
    }

    /// 等待出现包含指定子串的文案（例如轮换后的「待回填密文」提示）
    bool wait_for_text_containing(const QString& needle)
    {
        return spin_until([this, needle]() {
            for (auto* label : page_view_->findChildren<QLabel*>()) {
                if (label->text().contains(needle)) {
                    return true;
                }
            }
            return false;
        });
    }

    /// 假服务器是否收到某条请求
    bool server_saw(const QString& method, const QString& path)
    {
        for (const auto& r : server_.requests()) {
            if (r.method == method && r.path == path) {
                return true;
            }
        }
        return false;
    }

    /// 找带某 method/path 的请求上的 Bearer 头
    bool bearer_ok(const QString& method, const QString& path)
    {
        for (const auto& r : server_.requests()) {
            if (r.method == method && r.path == path) {
                return r.authorization.startsWith("Bearer at_1");
            }
        }
        return false;
    }

    FakeAccountd server_;
    QNetworkAccessManager nam_;
    std::unique_ptr<AccountClient> client_;
    QTemporaryDir temp_dir_;
    /// 派生 fixture 持有的页面（基类按钮查询以此为目标）
    QWidget* page_view_ = nullptr;
};

} // namespace

// ---- 好友页云端节 ----

class FriendsCloudPageTest : public SocialCloudPageTest {
protected:
    void SetUp() override
    {
        SocialCloudPageTest::SetUp();
        // 服务端事实源：1 条 incoming（id=42，来自 1234567/Alice）、1 条
        // outgoing（id=43，发给 7654321/Bob）、2 个云端好友（version=7）
        QJsonObject in_req;
        in_req["id"] = 42;
        QJsonObject from;
        from["falcon_id"] = "1234567";
        from["nickname"] = "Alice";
        in_req["from"] = from;
        QJsonObject out_req;
        out_req["id"] = 43;
        QJsonObject to;
        to["falcon_id"] = "7654321";
        to["nickname"] = "Bob";
        out_req["to"] = to;
        QJsonObject requests_body;
        requests_body["incoming"] = QJsonArray{in_req};
        requests_body["outgoing"] = QJsonArray{out_req};

        QJsonObject f1;
        f1["falcon_id"] = "7654321";
        f1["nickname"] = "Bob";
        f1["online"] = true;
        QJsonObject f2;
        f2["falcon_id"] = "1111222";
        f2["nickname"] = "Carol";
        f2["online"] = false;
        QJsonObject friends_body;
        friends_body["version"] = 7;
        friends_body["friends"] = QJsonArray{f1, f2};

        route_relational(requests_body, friends_body, QJsonObject());
        page_ = std::make_unique<proto::FriendsPage>();
        page_->set_account_client(client_.get());
        page_view_ = page_.get();
    }

    void TearDown() override
    {
        page_.reset();
        page_view_ = nullptr;
        SocialCloudPageTest::TearDown();
    }

    std::unique_ptr<proto::FriendsPage> page_;
};

TEST_F(FriendsCloudPageTest, OfflineCloudFriendTransferDisabledAndNoFakeRecord)
{
    sign_in();
    ASSERT_TRUE(wait_for_label(QStringLiteral("云端好友（账号服务端）")));

    int sig_count = 0;
    QString got_id, got_name;
    QObject::connect(page_.get(), &proto::FriendsPage::transfer_to_friend_requested,
                     [&](const QString& id, const QString& name) {
                         ++sig_count; got_id = id; got_name = name;
                     });
    QPushButton* bob = nullptr;
    QPushButton* carol = nullptr;
    for (auto* b : page_->findChildren<QPushButton*>()) {
        if (b->text() != QStringLiteral("传送文件")) continue;
        const QString fid = b->property("falcon_item_id").toString();
        if (fid == QStringLiteral("7654321")) bob = b;
        if (fid == QStringLiteral("1111222")) carol = b;
    }
    ASSERT_NE(bob, nullptr);
    ASSERT_NE(carol, nullptr);
    EXPECT_TRUE(bob->isEnabled());
    EXPECT_FALSE(carol->isEnabled()) << "云端离线好友「传送文件」必须禁用";

    const int before_records = LocalStore::instance().share_records().size();
    carol->click();
    EXPECT_EQ(sig_count, 0);
    bob->click();
    EXPECT_EQ(sig_count, 1);
    EXPECT_EQ(got_id, QStringLiteral("7654321"));
    EXPECT_EQ(got_name, QStringLiteral("Bob"));
    EXPECT_EQ(LocalStore::instance().share_records().size(), before_records);

    QWidget* actions = bob->parentWidget();
    QStringList order;
    for (int i = 0; i < actions->layout()->count(); ++i) {
        if (auto* w = actions->layout()->itemAt(i)->widget()) {
            if (auto* b = qobject_cast<QPushButton*>(w)) order << b->text();
        }
    }
    ASSERT_GE(order.size(), 2);
    EXPECT_EQ(order.at(0), QStringLiteral("发消息"));
    EXPECT_EQ(order.at(1), QStringLiteral("传送文件"));
}

TEST_F(FriendsCloudPageTest, CloudSectionHiddenBeforeLogin)
{
    // 未登录：不渲染云端好友节（set_account_client 未触发拉取）
    for (auto* label : page_->findChildren<QLabel*>()) {
        EXPECT_NE(label->text(), QStringLiteral("云端好友（账号服务端）"));
    }
}

TEST_F(FriendsCloudPageTest, CloudSectionRendersAfterLoginAndFetch)
{
    sign_in();  // set_account_client 已在 SetUp 触发拉取
    ASSERT_TRUE(wait_for_label(QStringLiteral("云端好友（账号服务端）")));

    // 在线好友提供会话入口，云端来源由分区标题展示。
    bool has_chat = false;
    for (auto* button : page_->findChildren<QPushButton*>())
        has_chat |= button->text() == QStringLiteral("发消息");
    EXPECT_TRUE(has_chat);

    // incoming 来自 1234567 / Alice
    bool has_incoming = false;
    bool has_outgoing = false;
    bool has_cloud_friend = false;
    bool has_online_tag = false;
    bool has_offline_tag = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->objectName() == QStringLiteral("nodeTag")
            && label->text() == QStringLiteral("在线")) {
            has_online_tag = true;
        }
        if (label->objectName() == QStringLiteral("nodeTag")
            && label->text() == QStringLiteral("离线")) {
            has_offline_tag = true;
        }
        if (label->text().contains(QStringLiteral("1234567"))
            && label->text().contains(QStringLiteral("来自"))) {
            has_incoming = true;
        }
        if (label->text().contains(QStringLiteral("7654321"))
            && label->text().contains(QStringLiteral("发送给"))) {
            has_outgoing = true;
        }
        if (label->text().contains(QStringLiteral("Bob"))) {
            has_cloud_friend = true;
        }
    }
    EXPECT_TRUE(has_incoming);
    EXPECT_TRUE(has_outgoing);
    EXPECT_TRUE(has_cloud_friend);
    EXPECT_TRUE(has_online_tag);
    EXPECT_TRUE(has_offline_tag);
}

TEST_F(FriendsCloudPageTest, AcceptRequestPostsAcceptWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("接受"), QStringLiteral("42")));
    auto* accept = find_button_with_id(QStringLiteral("接受"), QStringLiteral("42"));
    ASSERT_NE(accept, nullptr);
    accept->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("POST"),
                           QStringLiteral("/api/v1/friends/requests/42/accept"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/friends/requests/42/accept")));
}

TEST_F(FriendsCloudPageTest, IgnoreRequestPostsIgnoreWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("忽略"), QStringLiteral("42")));
    auto* ignore = find_button_with_id(QStringLiteral("忽略"), QStringLiteral("42"));
    ASSERT_NE(ignore, nullptr);
    ignore->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("POST"),
                           QStringLiteral("/api/v1/friends/requests/42/ignore"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/friends/requests/42/ignore")));
}

TEST_F(FriendsCloudPageTest, WithdrawRequestDeletesRequestWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("撤回"), QStringLiteral("43")));
    auto* withdraw = find_button_with_id(QStringLiteral("撤回"), QStringLiteral("43"));
    ASSERT_NE(withdraw, nullptr);
    withdraw->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("DELETE"),
                           QStringLiteral("/api/v1/friends/requests/43"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("DELETE"),
                          QStringLiteral("/api/v1/friends/requests/43")));
}

TEST_F(FriendsCloudPageTest, RemoveFriendDeletesByFalconIdWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("删除"), QStringLiteral("7654321")));
    auto* remove = find_button_with_id(QStringLiteral("删除"), QStringLiteral("7654321"));
    ASSERT_NE(remove, nullptr);
    remove->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("DELETE"),
                           QStringLiteral("/api/v1/friends/7654321"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("DELETE"),
                          QStringLiteral("/api/v1/friends/7654321")));
}

// ---- 分享组页云端节 ----

class ShareGroupsCloudPageTest : public SocialCloudPageTest {
protected:
    void SetUp() override
    {
        SocialCloudPageTest::SetUp();
        // 服务端事实源：1 个 owned 组（id=10、Team、owner、
        // permission_version=5、key_version=3、key_version_seen=2——
        // 后者落后 → 客户端判「权限正在更新」）
        QJsonObject g;
        g["id"] = 10;
        g["name"] = "Team";
        g["role"] = "owner";
        g["state"] = "active";
        g["permission_version"] = 5;
        g["key_version"] = 3;
        g["key_version_seen"] = 2;
        g["permissions"] = QJsonObject{{"files", true}, {"downloads", false},
                                       {"dictionary", true}};
        QJsonObject device;
        device["id"] = 77;
        device["name"] = "Office PC";
        device["fingerprint"] = "fp-member";
        QJsonObject member;
        member["falcon_id"] = "FLCN_MEMBER";
        member["nickname"] = "Alice";
        member["role"] = "member";
        member["state"] = "active";
        member["devices"] = QJsonArray{device};
        g["members"] = QJsonArray{member};

        QJsonObject waiting_group = g;
        waiting_group["id"] = 11;
        waiting_group["name"] = "Waiting";
        QJsonObject invited_member = member;
        invited_member["state"] = "invited";
        waiting_group["members"] = QJsonArray{invited_member};
        QJsonObject groups_body;
        groups_body["groups"] = QJsonArray{g, waiting_group};

        // 路由：登录 + GET /friends + GET /groups + 各动作 200；
        // 轮换密钥回 key_version=4 + 1 个 recipient
        QJsonObject rot;
        rot["key_version"] = 4;
        QJsonObject rec;
        rec["device_id"] = 77;
        rec["x25519_pub"] = "aa";
        rot["recipients"] = QJsonArray{rec};
        server_.set_handler([groups_body, rot](const RecordedRequest& req) -> ScriptResult {
            if (req.method == "POST" && req.path == "/api/v1/auth/verify-code") {
                return verify_ok();
            }
            if (req.method == "GET" && req.path == "/api/v1/friends") {
                return json_result(200, QJsonObject{{"version", 7}});
            }
            if (req.method == "GET" && req.path == "/api/v1/groups") {
                return json_result(200, groups_body);
            }
            if (req.method == "POST" && req.path == "/api/v1/groups/10/keys") {
                return json_result(201, rot);
            }
            return json_result(200, QJsonObject());
        });
        page_ = std::make_unique<proto::ShareGroupsPage>();
        page_->set_account_client(client_.get());
        page_view_ = page_.get();
    }

    void TearDown() override
    {
        page_.reset();
        page_view_ = nullptr;
        SocialCloudPageTest::TearDown();
    }

    std::unique_ptr<proto::ShareGroupsPage> page_;
};

TEST_F(ShareGroupsCloudPageTest, CloudSectionHiddenBeforeLogin)
{
    for (auto* label : page_->findChildren<QLabel*>()) {
        EXPECT_NE(label->text(), QStringLiteral("云端分享组（账号服务端）"));
    }
}

TEST_F(ShareGroupsCloudPageTest, CloudSectionRendersOwnerGroupAndPendingKey)
{
    sign_in();
    ASSERT_TRUE(wait_for_label(QStringLiteral("云端分享组（账号服务端）")));

    // 页头「云端」+ 组名 Team + 角色「所有者」+ 权限 v5 / 密钥 v3
    // +「权限正在更新（密钥版本落后）」判据（key_version_seen < key_version）
    bool has_group = false;
    bool has_owner = false;
    bool has_perm = false;
    bool has_key = false;
    bool has_pending = false;
    bool has_member_device = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("Team")) has_group = true;
        if (label->text().contains(QStringLiteral("所有者"))) has_owner = true;
        if (label->text().contains(QStringLiteral("权限 v5"))) has_perm = true;
        if (label->text().contains(QStringLiteral("密钥 v3"))) has_key = true;
        if (label->text().contains(QStringLiteral("权限正在更新"))) has_pending = true;
        if (label->text().contains(QStringLiteral("FLCN_MEMBER"))
            && label->text().contains(QStringLiteral("Office PC"))) {
            has_member_device = true;
        }
    }
    EXPECT_TRUE(has_group);
    EXPECT_TRUE(has_owner);
    EXPECT_TRUE(has_perm);
    EXPECT_TRUE(has_key);
    EXPECT_TRUE(has_pending);
    EXPECT_TRUE(has_member_device);
    auto* files = page_->findChild<QCheckBox*>(QStringLiteral("permFiles"));
    auto* downloads = page_->findChild<QCheckBox*>(QStringLiteral("permDownloads"));
    auto* dictionary = page_->findChild<QCheckBox*>(QStringLiteral("permDictionary"));
    ASSERT_NE(files, nullptr);
    ASSERT_NE(downloads, nullptr);
    ASSERT_NE(dictionary, nullptr);
    EXPECT_TRUE(files->isChecked());
    EXPECT_FALSE(downloads->isChecked());
    EXPECT_TRUE(dictionary->isChecked());
}

TEST_F(ShareGroupsCloudPageTest, RemoveMemberUsesFalconIdWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("移除成员"), QStringLiteral("10")));
    auto* remove = find_button_with_id(QStringLiteral("移除成员"), QStringLiteral("10"));
    ASSERT_NE(remove, nullptr);
    remove->click();
    const QString path = QStringLiteral("/api/v1/groups/10/members/FLCN_MEMBER");
    ASSERT_TRUE(spin_until([this, path]() {
        return server_saw(QStringLiteral("DELETE"), path);
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("DELETE"), path));
}

TEST_F(ShareGroupsCloudPageTest, InvitePostsMemberWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("邀请成员"), QStringLiteral("10")));
    // 内联 #inviteEdit 填入 Falcon ID 后点邀请（非模态）
    QLineEdit* edit = page_->findChild<QLineEdit*>(QStringLiteral("inviteEdit"));
    ASSERT_NE(edit, nullptr);
    edit->setText(QStringLiteral("1234567"));
    auto* invite = find_button_with_id(QStringLiteral("邀请成员"), QStringLiteral("10"));
    ASSERT_NE(invite, nullptr);
    invite->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("POST"),
                           QStringLiteral("/api/v1/groups/10/members"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/groups/10/members")));
}

TEST_F(ShareGroupsCloudPageTest, SavePermissionsPutsThreeFlagsWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("保存权限"), QStringLiteral("10")));
    // 勾选「文件」后点保存（owner 权限行）
    QCheckBox* files = page_->findChild<QCheckBox*>(QStringLiteral("permFiles"));
    ASSERT_NE(files, nullptr);
    files->setChecked(true);
    auto* save = find_button_with_id(QStringLiteral("保存权限"), QStringLiteral("10"));
    ASSERT_NE(save, nullptr);
    save->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("PUT"),
                           QStringLiteral("/api/v1/groups/10/permissions"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("PUT"),
                          QStringLiteral("/api/v1/groups/10/permissions")));
}

TEST_F(ShareGroupsCloudPageTest, RotationDisabledWithoutActiveBoundRecipient)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("轮换密钥"),
                                        QStringLiteral("11")));
    const auto* rotate = find_button_with_id(QStringLiteral("轮换密钥"),
                                             QStringLiteral("11"));
    ASSERT_NE(rotate, nullptr);
    EXPECT_FALSE(rotate->isEnabled());
    EXPECT_FALSE(rotate->toolTip().isEmpty());
}

TEST_F(ShareGroupsCloudPageTest, RotationRequestDoesNotClaimSuccessForInvalidRecipientKey)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("轮换密钥"), QStringLiteral("10")));
    auto* rotate = find_button_with_id(QStringLiteral("轮换密钥"), QStringLiteral("10"));
    ASSERT_NE(rotate, nullptr);

    // Supply a bound local sender via the same signals as the secret store and
    // account client. No OS credential storage is read or written by this fixture.
    auto* secrets = page_->findChild<SecureSecretStore*>();
    auto* service = page_->findChild<GroupKeyService*>();
    ASSERT_NE(secrets, nullptr);
    ASSERT_NE(service, nullptr);
    emit secrets->secret_read("device/identity-v1", QByteArray("FDI1") + QByteArray(64, 'T'));
    ASSERT_FALSE(service->x25519_public_key().isEmpty());
    BoundDevice sender;
    sender.id = "42";
    sender.state = "bound";
    sender.x25519_pub = service->x25519_public_key();
    emit client_->devices_loaded({sender}, {});
    ASSERT_EQ(service->device_id(), sender.id);
    rotate = find_button_with_id(QStringLiteral("轮换密钥"), QStringLiteral("10"));
    ASSERT_NE(rotate, nullptr);

    // The fake recipient key is deliberately malformed. Dismiss the resulting
    // warning so the test verifies that the UI never reports an active epoch.
    QTimer dismiss_warning;
    QObject::connect(&dismiss_warning, &QTimer::timeout, &dismiss_warning, [&]() {
        if (auto* warning = qobject_cast<QMessageBox*>(
                QApplication::activeModalWidget())) {
            warning->accept();
            dismiss_warning.stop();
        }
    });
    dismiss_warning.start(10);
    rotate->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("POST"), QStringLiteral("/api/v1/groups/10/keys"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("POST"),
                          QStringLiteral("/api/v1/groups/10/keys")));
    ASSERT_TRUE(spin_until([&]() { return !dismiss_warning.isActive(); }));
    for (const auto* label : page_->findChildren<QLabel*>()) {
        EXPECT_FALSE(label->text().contains(QStringLiteral("已分发给")));
    }
}

TEST_F(ShareGroupsCloudPageTest, DeleteGroupRemovesWithBearer)
{
    sign_in();
    ASSERT_TRUE(wait_for_button_with_id(QStringLiteral("删除组"), QStringLiteral("10")));
    auto* remove = find_button_with_id(QStringLiteral("删除组"), QStringLiteral("10"));
    ASSERT_NE(remove, nullptr);
    remove->click();
    ASSERT_TRUE(spin_until([this]() {
        return server_saw(QStringLiteral("DELETE"), QStringLiteral("/api/v1/groups/10"));
    }));
    EXPECT_TRUE(bearer_ok(QStringLiteral("DELETE"), QStringLiteral("/api/v1/groups/10")));
}

// ============================================================
// 分享组页：.group-card 卡片形态（图标盘 + 活跃徽标 + 成员 chips）
// ============================================================

class ShareGroupsPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        profile.id = QStringLiteral("8f2c9a1d");
        profile.nickname = QStringLiteral("我");
        profile.phone = QStringLiteral("138****0000");
        profile.logged_in = false;
        profile.updated_at = 1760000000;
        store.save_profile(profile);
        ShareGroup home;
        home.id = QStringLiteral("sg-home");
        home.name = QStringLiteral("家庭共享");
        home.members = {QStringLiteral("我"), QStringLiteral("zhang"),
                        QStringLiteral("wang"), QStringLiteral("chen")};
        home.device_count = 6;
        home.active = true;
        home.created_at = 1760000000;
        ASSERT_TRUE(store.add_share_group(home));
        ShareGroup work;
        work.id = QStringLiteral("sg-work");
        work.name = QStringLiteral("项目组");
        work.members = {QStringLiteral("我"), QStringLiteral("chen")};
        work.device_count = 4;
        work.active = true;
        work.created_at = 1760000000;
        ASSERT_TRUE(store.add_share_group(work));
        page_ = std::make_unique<falcon::desktop::proto::ShareGroupsPage>();
    }

    void TearDown() override
    {
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        store.save_profile(profile);
        for (const ShareGroup& group : store.share_groups()) {
            store.remove_share_group(group.id);
        }
    }

    std::unique_ptr<falcon::desktop::proto::ShareGroupsPage> page_;
};

TEST_F(ShareGroupsPageTest, GroupCardsCarryIconPlateBadgeAndMemberChips)
{
    // 原型 .group-card：.g-ico 图标盘（#nodeIconBox）+「活跃」tag.ok 徽标 +
    // 成员 chips（.chip → #memberChip）；两卡共 6 枚 chip
    const auto plates = page_->findChildren<QLabel*>(QStringLiteral("nodeIconBox"));
    ASSERT_EQ(plates.size(), 2);
    bool has_active_badge = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("活跃")
            && label->property("tagRole").toString() == QStringLiteral("ok")) {
            has_active_badge = true;
        }
    }
    EXPECT_TRUE(has_active_badge);
    const auto chips = page_->findChildren<QLabel*>(QStringLiteral("memberChip"));
    ASSERT_EQ(chips.size(), 6);
}

TEST_F(ShareGroupsPageTest, RemoveButtonIsSmallDangerFormPerCard)
{
    // 删除钮走 .btn.sm 形态（#smButton）+ dangerRole（同好友页删除例），
    // 每卡一枚且携带组 id
    int found = 0;
    for (auto* button : page_->findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("删除组")) {
            EXPECT_EQ(button->objectName(), QStringLiteral("smButton"));
            EXPECT_EQ(button->property("dangerRole").toBool(), true);
            EXPECT_FALSE(button->property("falcon_item_id").toString().isEmpty());
            ++found;
        }
    }
    EXPECT_EQ(found, 2);
}

TEST_F(ShareGroupsPageTest, SectionTitlePlainAndDeviceTitleCarriesGroupName)
{
    // 原型组节 h3 只有「我的分享组」（无计数后缀）；设备节标题带首个组名
    bool has_plain_groups_title = false;
    bool has_device_title = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("我的分享组")) {
            has_plain_groups_title = true;
        }
        if (label->text() == QStringLiteral("组内设备（家庭共享）")) {
            has_device_title = true;
        }
    }
    EXPECT_TRUE(has_plain_groups_title);
    EXPECT_TRUE(has_device_title);
}

TEST_F(ShareGroupsPageTest, NoMergedStatCardRowsRemain)
{
    // 旧形态（stat_card 合并行「%1 · %2 名成员 · %3 台设备」+ 创建于 …）
    // 应整体消失：组名不再与成员数同串出现
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("家庭共享"))) {
            EXPECT_EQ(label->text().indexOf(QStringLiteral("名成员")), -1);
            EXPECT_EQ(label->text().indexOf(QStringLiteral("创建于")), -1);
        }
    }
}

// ============================================================
// 分享记录页：节头两行 + .segmented 分段选择（并列分段非下拉）
// ============================================================

class ShareRecordsPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        LocalStore& store = LocalStore::instance();
        store.clear_share_records();
        const auto make_record = [](const char* id, const char* content,
                                    const char* target, const char* method,
                                    const char* status) {
            ShareRecord record;
            record.id = QString::fromUtf8(id);
            record.content = QString::fromUtf8(content);
            record.target = QString::fromUtf8(target);
            record.method = QString::fromUtf8(method);
            record.status = QString::fromUtf8(status);
            record.size = QStringLiteral("156 MB");
            record.created_at = 1760000000;
            return record;
        };
        // 2 条单次（好友直传/一次性码）+ 1 条分组（分组同步：命中分组轴过滤）
        store.add_share_record(make_record("sr-1", "安装包.zip", "zhang",
                                           "好友直传", "completed"));
        store.add_share_record(make_record("sr-2", "sample.bin", "一次性码",
                                           "一次性码", "canceled"));
        store.add_share_record(make_record("sr-3", "归档.zip", "项目组",
                                           "分组同步", "completed"));
        page_ = std::make_unique<falcon::desktop::proto::ShareRecordsPage>();
    }

    void TearDown() override
    {
        LocalStore::instance().clear_share_records();
    }

    std::unique_ptr<falcon::desktop::proto::ShareRecordsPage> page_;
};

TEST_F(ShareRecordsPageTest, SectionHeaderConstantTitleCountCaptionAndSegmented)
{
    // 原型节头：h3 恒为「全部记录」（不随筛选改名）+ 副行真实条数 + 右端
    // .segmented 分段（#viewSegmented，3 枚 checkable #viewSegmentButton）
    bool has_title = false;
    bool has_caption = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("全部记录")) {
            has_title = true;
        }
        if (label->text() == QStringLiteral("共 3 条")) {
            has_caption = true;
        }
    }
    EXPECT_TRUE(has_title);
    EXPECT_TRUE(has_caption);
    auto* segmented = page_->findChild<QWidget*>(QStringLiteral("viewSegmented"));
    ASSERT_NE(segmented, nullptr);
    const auto buttons = segmented->findChildren<QPushButton*>(
        QStringLiteral("viewSegmentButton"));
    ASSERT_EQ(buttons.size(), 3);
    EXPECT_TRUE(buttons.at(0)->isCheckable());
    EXPECT_TRUE(buttons.at(0)->isChecked());
}

TEST_F(ShareRecordsPageTest, RecordTableShowsFileDetailsAndSemanticBadges)
{
    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 3);

    auto* content_cell = table->cellWidget(0, 0);
    ASSERT_NE(content_cell, nullptr);
    auto* title = content_cell->findChild<QLabel*>(QStringLiteral("rowLabel"));
    auto* size = content_cell->findChild<QLabel*>(QStringLiteral("summaryCaption"));
    ASSERT_NE(title, nullptr);
    ASSERT_NE(size, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("安装包.zip"));
    EXPECT_EQ(size->text(), QStringLiteral("156 MB"));

    const auto badge_in = [table](int row, int column) {
        auto* cell = table->cellWidget(row, column);
        return cell ? cell->findChild<QLabel*>(QStringLiteral("tableBadge")) : nullptr;
    };
    auto* method = badge_in(0, 2);
    auto* completed = badge_in(0, 4);
    auto* canceled = badge_in(1, 4);
    ASSERT_NE(method, nullptr);
    ASSERT_NE(completed, nullptr);
    ASSERT_NE(canceled, nullptr);
    EXPECT_EQ(method->property("badgeRole").toString(), QStringLiteral("accent"));
    EXPECT_EQ(completed->text(), QStringLiteral("已完成"));
    EXPECT_EQ(completed->property("badgeRole").toString(), QStringLiteral("success"));
    EXPECT_EQ(canceled->text(), QStringLiteral("已取消"));
    EXPECT_EQ(canceled->property("badgeRole").toString(), QStringLiteral("muted"));
}

TEST_F(ShareRecordsPageTest, SegmentedClickRefiltersTableRows)
{
    // 点第 2 段（单次传送）→ 表只剩非分组记录 2 行；再点第 3 段 → 只剩分组 1 行。
    // clear_content 走 deleteLater（proto_page.cpp）：offscreen 无事件循环，
    // refresh 后显式冲掉待删控件，findChildren 只见活控件
    auto* segmented = page_->findChild<QWidget*>(QStringLiteral("viewSegmented"));
    ASSERT_NE(segmented, nullptr);
    auto buttons = segmented->findChildren<QPushButton*>(
        QStringLiteral("viewSegmentButton"));
    ASSERT_EQ(buttons.size(), 3);
    buttons.at(1)->click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    auto table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->rowCount(), 2);
    segmented = page_->findChild<QWidget*>(QStringLiteral("viewSegmented"));
    ASSERT_NE(segmented, nullptr);
    buttons = segmented->findChildren<QPushButton*>(
        QStringLiteral("viewSegmentButton"));
    ASSERT_EQ(buttons.size(), 3);
    EXPECT_TRUE(buttons.at(1)->isChecked());
    EXPECT_FALSE(buttons.at(0)->isChecked());
    buttons.at(2)->click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    EXPECT_EQ(table->rowCount(), 1);
}

TEST_F(ShareRecordsPageTest, SegmentedHelperAlignsToCurrentModelIndex)
{
    // 共享 helper 初建即对齐 model 当前档（model 可能已在非 0 档，
    // 如 refresh 恢复筛选）：高亮不残留第 0 段；点击回写 model
    QComboBox model;
    model.addItem(QStringLiteral("a"));
    model.addItem(QStringLiteral("b"));
    model.addItem(QStringLiteral("c"));
    model.setCurrentIndex(2);
    QWidget owner;
    QWidget* segmented = falcon::desktop::proto::segmented_control(
        &model, {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")},
        &owner);
    ASSERT_NE(segmented, nullptr);
    const auto buttons = segmented->findChildren<QPushButton*>(
        QStringLiteral("viewSegmentButton"));
    ASSERT_EQ(buttons.size(), 3);
    EXPECT_TRUE(buttons.at(2)->isChecked());
    EXPECT_FALSE(buttons.at(0)->isChecked());
    buttons.at(0)->click();
    EXPECT_EQ(model.currentIndex(), 0);
}

TEST_F(ShareRecordsPageTest, NoMergedCountTitleRemains)
{
    // 旧形态节标题「%1 · %2 条」应消失：标题不再同时含「·」与「条」
    for (auto* label : page_->findChildren<QLabel*>()) {
        const QString text = label->text();
        EXPECT_TRUE(text.indexOf(QStringLiteral("·")) == -1
                    || text.indexOf(QStringLiteral("条")) == -1)
            << qPrintable(text);
    }
}

// ============================================================
// UI-SEND-002：一次性会话接收方——码连接、到期失效、不生成好友关系
// ============================================================

class OneTimeSessionTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        page_ = std::make_unique<falcon::desktop::proto::AirdropPage>();
    }

    void TearDown() override
    {
        LocalStore& store = LocalStore::instance();
        for (const PairedDevice& device : store.paired_devices()) {
            store.remove_paired_device(device.id);
        }
        for (const Friend& item : store.friends()) {
            store.remove_friend(item.id);
        }
        for (const FriendRequest& request : store.friend_requests()) {
            store.resolve_friend_request(request.id, false);
        }
    }

    static QPushButton* find_button(const QWidget& page, const QString& text)
    {
        for (auto* button : page.findChildren<QPushButton*>()) {
            if (button->text() == text) {
                return button;
            }
        }
        return nullptr;
    }

    static int session_count()
    {
        return LocalStore::instance().one_time_sessions().size();
    }

    /// refresh 后冲 DeferredDelete（clear_content 走 deleteLater，offscreen
    /// 无事件循环不自动执行——上一版失效控件会污染 findChildren）
    static void flush_deferred_deletes()
    {
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    std::unique_ptr<falcon::desktop::proto::AirdropPage> page_;
};

TEST_F(OneTimeSessionTest, ReceiverConnectsWithoutLoginAndWithoutRelations)
{
    LocalStore& store = LocalStore::instance();
    ASSERT_TRUE(store.friends().isEmpty());
    ASSERT_TRUE(store.paired_devices().isEmpty());
    EXPECT_FALSE(store.profile().logged_in);  // 未登录

    const QString code = page_->issue_session_code();
    ASSERT_EQ(code.size(), 7);  // xxx xxx
    ASSERT_TRUE(store.verify_code(code, QStringLiteral("session")));
    const int before = session_count();

    // 接收方经码接通：返回对方标识，只落一次性会话记录
    ASSERT_EQ(page_->connect_session_by_code(code),
              QStringLiteral("一次性会话对方"));
    ASSERT_EQ(session_count(), before + 1);

    // 一码一次：同一码二次连接必败，记录不再增加
    EXPECT_TRUE(page_->connect_session_by_code(code).isEmpty());
    EXPECT_EQ(session_count(), before + 1);

    // 不生成好友 / 配对关系
    EXPECT_TRUE(store.friends().isEmpty());
    EXPECT_TRUE(store.paired_devices().isEmpty());
}

TEST_F(OneTimeSessionTest, ExpiredOrWrongPurposeCodeCannotConnect)
{
    LocalStore& store = LocalStore::instance();
    const int before = session_count();

    // 到期失效：ttl=0 出码即过期
    const QString expired = store.issue_code(QStringLiteral("session"), 0);
    EXPECT_TRUE(page_->connect_session_by_code(expired).isEmpty());

    // 用途隔离：配对码接不进会话；会话码也进不了配对路径（不生成关系）
    const QString pair_code = store.issue_code(QStringLiteral("airdrop"), 120);
    EXPECT_TRUE(page_->connect_session_by_code(pair_code).isEmpty());
    const QString session_code = page_->issue_session_code();
    EXPECT_FALSE(store.consume_code(session_code, QStringLiteral("airdrop")));

    EXPECT_EQ(session_count(), before);
    EXPECT_TRUE(store.friends().isEmpty());
    EXPECT_TRUE(store.paired_devices().isEmpty());
}

TEST_F(OneTimeSessionTest, SessionCardListsConnectedPeer)
{
    const QString code = page_->issue_session_code();
    ASSERT_EQ(page_->connect_session_by_code(code),
              QStringLiteral("一次性会话对方"));
    flush_deferred_deletes();

    bool peer_shown = false;
    for (auto* label : page_->findChildren<QLabel*>()) {
        if (label->text().contains(QStringLiteral("一次性会话对方"))) {
            peer_shown = true;
        }
    }
    EXPECT_TRUE(peer_shown);
    EXPECT_NE(find_button(*page_, QStringLiteral("生成一次性码")), nullptr);
    EXPECT_NE(find_button(*page_, QStringLiteral("用码连接对方")), nullptr);
}

TEST_F(OneTimeSessionTest, IssueButtonEmitsSessionCodeRequest)
{
    int emits = 0;
    QObject::connect(page_.get(),
                     &falcon::desktop::proto::AirdropPage::session_code_requested,
                     page_.get(), [&emits]() { ++emits; });
    auto* issue = find_button(*page_, QStringLiteral("生成一次性码"));
    ASSERT_NE(issue, nullptr);
    issue->click();
    EXPECT_EQ(emits, 1);
}

TEST(DispatchTaskDialogTest, DispatchEmitsUrlAndDirectory)
{
    proto::DispatchTaskDialog dialog(QStringLiteral("书房 NAS"));
    QString url;
    QString directory;
    int emits = 0;
    QObject::connect(&dialog, &proto::DispatchTaskDialog::dispatch_requested,
                     &dialog, [&](const QString& u, const QString& d) {
                         ++emits;
                         url = u;
                         directory = d;
                     });

    // URL 字段按占位文本定位，保存目录字段按默认值（NAS 镜像下载卷约定）
    QLineEdit* url_edit = nullptr;
    QLineEdit* dir_edit = nullptr;
    for (auto* edit : dialog.findChildren<QLineEdit*>()) {
        if (edit->placeholderText() == QStringLiteral("https://example.com/file.zip")) {
            url_edit = edit;
        } else if (edit->text() == QStringLiteral("/downloads")) {
            dir_edit = edit;
        }
    }
    ASSERT_NE(url_edit, nullptr);
    ASSERT_NE(dir_edit, nullptr);
    EXPECT_EQ(dir_edit->text(), QStringLiteral("/downloads"));

    QPushButton* dispatch = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("下发")) {
            dispatch = button;
        }
    }
    ASSERT_NE(dispatch, nullptr);

    url_edit->setText(QStringLiteral("https://example.com/a.zip"));
    dispatch->click();

    EXPECT_EQ(emits, 1);
    EXPECT_EQ(url, QStringLiteral("https://example.com/a.zip"));
    EXPECT_EQ(directory, QStringLiteral("/downloads"));
    // 确认后对话框收尾（accept）
    EXPECT_EQ(dialog.result(), static_cast<int>(QDialog::Accepted));
}

namespace {

// 详情弹层夹具：下载中、有真实读数（速度/大小/已下载均为整 MB，期望
// 文案可手算）；extraction 传 nullptr（非压缩包路径本就不建解压节，
// 同时覆盖空服务容忍）
falcon::daemon::rpc::TaskSnapshot detail_snapshot()
{
    falcon::daemon::rpc::TaskSnapshot snapshot;
    snapshot.url = "https://example.com/UGitSetup.exe";
    snapshot.output_path = "/home/user/Downloads/UGitSetup(1).exe";
    snapshot.status = falcon::TaskStatus::Downloading;
    snapshot.total_bytes = 10ull * 1024 * 1024;
    snapshot.downloaded_bytes = 1024 * 1024;
    snapshot.speed = 1024 * 1024;
    return snapshot;
}

} // namespace

// 副标题带任务语境（原型屏21）：文件名 · 状态 · 速度 · 剩余
TEST(TaskDetailDialogTest, SubLineCarriesStatusSpeedAndEta)
{
    const falcon::daemon::rpc::TaskSnapshot snapshot = detail_snapshot();
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    auto* sub = dialog.findChild<QLabel*>(QStringLiteral("heroDescription"));
    ASSERT_NE(sub, nullptr);
    EXPECT_TRUE(sub->text().contains(QStringLiteral("UGitSetup(1).exe")));
    EXPECT_TRUE(sub->text().contains(QStringLiteral("下载中")));
    EXPECT_TRUE(sub->text().contains(QStringLiteral("1.0 MB/s")));
    // 9 MB 余量 @ 1 MB/s = 9 秒（fmt:: 中文紧凑格式，与表格速度列一致）
    EXPECT_TRUE(sub->text().contains(QStringLiteral("剩余 9秒")));
}

// 完成/暂停没有瞬时速度可报：动态段整体省略，只留 名字 · 状态
TEST(TaskDetailDialogTest, SubLineOmitsDynamicPartsWhenCompleted)
{
    falcon::daemon::rpc::TaskSnapshot snapshot = detail_snapshot();
    snapshot.status = falcon::TaskStatus::Completed;
    snapshot.speed = 0;
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    auto* sub = dialog.findChild<QLabel*>(QStringLiteral("heroDescription"));
    ASSERT_NE(sub, nullptr);
    EXPECT_TRUE(sub->text().contains(QStringLiteral("已完成")));
    EXPECT_FALSE(sub->text().contains(QStringLiteral("/s")));
    EXPECT_FALSE(sub->text().contains(QStringLiteral("剩余")));
}

// 数量格人类可读（原型「380.9 MB」「47.3 MB（12%）」），不再是裸字节数；
// 未知大小显示「—」占位
TEST(TaskDetailDialogTest, DetailCellsUseHumanReadableSizes)
{
    const falcon::daemon::rpc::TaskSnapshot snapshot = detail_snapshot();
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    bool saw_total = false;
    bool saw_downloaded = false;
    for (const QLabel* label : dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("10.0 MB")) {
            saw_total = true;
        }
        if (label->text() == QStringLiteral("1.0 MB（10%）")) {
            saw_downloaded = true;
        }
    }
    EXPECT_TRUE(saw_total);
    EXPECT_TRUE(saw_downloaded);

    // 大小未知（total=0）：两格都是「—」，且不出现误导性的 0%
    falcon::daemon::rpc::TaskSnapshot unknown = detail_snapshot();
    unknown.total_bytes = 0;
    unknown.downloaded_bytes = 0;
    proto::TaskDetailDialog unknown_dialog(unknown, nullptr);
    int dashes = 0;
    for (const QLabel* label : unknown_dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("—")) {
            ++dashes;
        }
    }
    EXPECT_GE(dashes, 2);
}

TEST(TaskDetailDialogTest, ZeroDownloadedWithKnownTotalShowsZeroBytesNotDash)
{
    auto snapshot = detail_snapshot();
    snapshot.total_bytes = 10 * 1024 * 1024;
    snapshot.downloaded_bytes = 0;
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    bool saw_zero = false, saw_bad = false;
    for (const QLabel* label : dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("0 B（0%）")) saw_zero = true;
        if (label->text().contains(QStringLiteral("—（"))) saw_bad = true;
    }
    EXPECT_TRUE(saw_zero);
    EXPECT_FALSE(saw_bad);
}

TEST(TaskDetailDialogTest, VerificationCellShowsInProgressProtocolState)
{
    auto snapshot = detail_snapshot();
    falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot verification;
    verification.algorithm = "sha-256";
    verification.expected = "aabbcc";
    verification.status =
        falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::InProgress;
    snapshot.verification = verification;

    proto::TaskDetailDialog dialog(snapshot, nullptr);
    bool saw_in_progress = false;
    for (const QLabel* label : dialog.findChildren<QLabel*>()) {
        if (label->text() == QStringLiteral("sha-256 · 校验中")) {
            saw_in_progress = true;
        }
        EXPECT_NE(label->text(), QStringLiteral("aabbcc"));
    }
    EXPECT_TRUE(saw_in_progress);
}

// 底部主次（原型屏21）：「完成」持主色，「添加到云盘」退为朴素样式
TEST(TaskDetailDialogTest, FooterPrimaryIsDone)
{
    const falcon::daemon::rpc::TaskSnapshot snapshot = detail_snapshot();
    proto::TaskDetailDialog dialog(snapshot, nullptr);
    auto* done = dialog.findChild<QPushButton*>(QStringLiteral("primaryButton"));
    ASSERT_NE(done, nullptr);
    EXPECT_EQ(done->text(), QStringLiteral("完成"));

    bool cloud_is_plain = false;
    for (const QPushButton* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("添加到云盘")) {
            cloud_is_plain = button->objectName() != QStringLiteral("primaryButton");
        }
    }
    EXPECT_TRUE(cloud_is_plain);
}

TEST(TaskDetailDialogTest, CloudUploadButtonGatedByCompletionStatus)
{
    auto snapshot = detail_snapshot();
    snapshot.status = falcon::TaskStatus::Downloading;
    proto::TaskDetailDialog incomplete_dialog(snapshot, nullptr);
    auto* cloud = incomplete_dialog.findChild<QPushButton*>(QStringLiteral("taskDetailCloudButton"));
    ASSERT_NE(cloud, nullptr);
    EXPECT_FALSE(cloud->isEnabled());
    EXPECT_EQ(cloud->toolTip(), QStringLiteral("下载完成后可上传"));
    int emitted = 0;
    QObject::connect(&incomplete_dialog, &proto::TaskDetailDialog::add_to_cloud_requested,
                     [&emitted](const QString&) { ++emitted; });
    cloud->click();
    EXPECT_EQ(emitted, 0);

    snapshot.status = falcon::TaskStatus::Completed;
    proto::TaskDetailDialog complete_dialog(snapshot, nullptr);
    auto* ready_cloud = complete_dialog.findChild<QPushButton*>(QStringLiteral("taskDetailCloudButton"));
    ASSERT_NE(ready_cloud, nullptr);
    EXPECT_TRUE(ready_cloud->isEnabled());
    EXPECT_TRUE(ready_cloud->toolTip().isEmpty());
    QString requested_path;
    QObject::connect(&complete_dialog, &proto::TaskDetailDialog::add_to_cloud_requested,
                     [&requested_path](const QString& path) { requested_path = path; });
    ready_cloud->click();
    EXPECT_EQ(requested_path, QString::fromStdString(snapshot.output_path));
}

TEST_F(CrossDevicePageTest, SyncTogglesAreSwitchButtonsAndPersistChanges)
{
    const QList<QCheckBox*> all_boxes = page_->findChildren<QCheckBox*>();
    QList<QCheckBox*> sync_boxes;
    for (auto* box : all_boxes) {
        if (!box->property("falcon_sync_key").toString().isEmpty()) {
            sync_boxes << box;
        }
    }
    EXPECT_EQ(sync_boxes.size(), 6);
    for (auto* box : sync_boxes) {
        EXPECT_NE(dynamic_cast<ui::SwitchButton*>(box), nullptr) << box->property("falcon_sync_key").toString().toStdString();
    }

    // persistence check: toggling cross-device copy-paste switch syncs LocalStore persisted value and restores it
    QCheckBox* clipboard_box = nullptr;
    for (auto* box : sync_boxes) {
        if (box->property("falcon_sync_key").toString() == QStringLiteral("clipboard")) {
            clipboard_box = box;
        }
    }
    ASSERT_NE(clipboard_box, nullptr);
    const bool original = LocalStore::instance().sync_settings().clipboard;
    clipboard_box->setChecked(!original);
    EXPECT_EQ(LocalStore::instance().sync_settings().clipboard, !original);
    clipboard_box->setChecked(original);
    EXPECT_EQ(LocalStore::instance().sync_settings().clipboard, original);
}

TEST_F(AccountPageTest, TwoFactorToggleIsSwitchButton)
{
    bool found = false;
    for (auto* box : page_->findChildren<QCheckBox*>()) {
        if (!box->isEnabled()) {
            found = found || (dynamic_cast<ui::SwitchButton*>(box) != nullptr);
        }
    }
    EXPECT_TRUE(found) << "账号安全「两步验证」应为禁用的 SwitchButton 拨杆";
}

} // namespace falcon::desktop

namespace {

/// 添加存储节点弹层（原型 add-node 屏）：底部三钮形态——测试连接是
/// 原型 .btn.ghost（透明底无边框，QSS #toolButton）、保存配置 primary、
/// 取消默认描边中性钮；页脚三钮完整在弹层可见区内
class AddNodeDialogTest : public ::testing::Test {};

TEST_F(AddNodeDialogTest, FooterButtonFormsMatchPrototype)
{
    falcon::desktop::proto::AddNodeDialog dialog;
    dialog.show();

    auto* test = dialog.findChild<QPushButton*>();
    // 锚点：测试连接走 ghost（#toolButton），同 trash 页 ghost 钮先例
    QPushButton* test_button = nullptr;
    QPushButton* save_button = nullptr;
    QPushButton* cancel_button = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("测试连接")) {
            test_button = button;
        } else if (button->text() == QStringLiteral("保存配置")) {
            save_button = button;
        } else if (button->text() == QStringLiteral("取消")) {
            cancel_button = button;
        }
    }
    ASSERT_NE(test_button, nullptr);
    ASSERT_NE(save_button, nullptr);
    ASSERT_NE(cancel_button, nullptr);
    EXPECT_EQ(test_button->objectName(), QStringLiteral("toolButton"));
    EXPECT_EQ(save_button->objectName(), QStringLiteral("primaryButton"));

    // 页脚三钮可见且落在弹层可见区内（同 add 弹层判据）
    const QPoint test_bottom = test_button->mapTo(&dialog, QPoint(0, test_button->height()));
    EXPECT_LE(test_bottom.y(), dialog.height());
}

// LAN-004: a discovered storage candidate is only persisted after the real
// connection test succeeds. Clicking save before authentication emits nothing.
TEST_F(AddNodeDialogTest, CustomPresetClearsPreviousTemplateFields)
{
    falcon::desktop::proto::AddNodeDialog dialog;
    QPushButton* tpl_btn = nullptr;
    QPushButton* custom_btn = nullptr;
    QHash<QString, QLineEdit*> by_ph;
    for (auto* w : dialog.findChildren<QWidget*>()) {
        if (auto* b = qobject_cast<QPushButton*>(w)) {
            if (b->text() == QStringLiteral("飞牛 NAS")) tpl_btn = b;
            if (b->text() == QStringLiteral("自定义")) custom_btn = b;
        } else if (auto* e = qobject_cast<QLineEdit*>(w)) {
            by_ph.insert(e->placeholderText(), e);
        }
    }
    ASSERT_NE(tpl_btn, nullptr);
    ASSERT_NE(custom_btn, nullptr);
    tpl_btn->click();
    const QString name_ph = QStringLiteral("例：书房 NAS");
    const QString ep_ph = QStringLiteral("https://192.168.1.20:5006");
    const QString proto_ph = QStringLiteral("WebDAV / SMB / SFTP / S3 / FalconDaemon");
    ASSERT_TRUE(by_ph.contains(name_ph) && by_ph.contains(ep_ph) && by_ph.contains(proto_ph));
    EXPECT_FALSE(by_ph.value(name_ph)->text().isEmpty());
    custom_btn->click();
    EXPECT_TRUE(by_ph.value(name_ph)->text().isEmpty());
    EXPECT_TRUE(by_ph.value(ep_ph)->text().isEmpty());
    EXPECT_TRUE(by_ph.value(QStringLiteral("用户名 / AK"))->text().isEmpty());
    EXPECT_TRUE(by_ph.value(QStringLiteral("密码 / SK"))->text().isEmpty());
    EXPECT_TRUE(by_ph.value(QStringLiteral("区域（例如 us-east-1）"))->text().isEmpty());
    EXPECT_TRUE(by_ph.value(QStringLiteral("S3 存储桶名称"))->text().isEmpty());
    EXPECT_EQ(by_ph.value(proto_ph)->text(), QStringLiteral("WebDAV"));
}

TEST_F(AddNodeDialogTest, SecretKeyEchoModeIsPassword)
{
    falcon::desktop::proto::AddNodeDialog dialog;
    QLineEdit* secret_edit = nullptr;
    for (auto* edit : dialog.findChildren<QLineEdit*>()) {
        if (edit->placeholderText() == QStringLiteral("密码 / SK")) {
            secret_edit = edit;
            break;
        }
    }
    ASSERT_NE(secret_edit, nullptr);
    EXPECT_EQ(secret_edit->echoMode(), QLineEdit::Password);
    secret_edit->setText(QStringLiteral("top-secret-token"));
    EXPECT_EQ(secret_edit->echoMode(), QLineEdit::Password);
}

TEST_F(AddNodeDialogTest, DiscoveredStorageRequiresAuthenticationBeforeSave)
{
    falcon::desktop::NearbyDevice candidate;
    candidate.name = QStringLiteral("书房 NAS");
    candidate.channel = QStringLiteral("网络存储");
    candidate.addresses = {QStringLiteral("192.168.1.20:445")};
    candidate.service_types.insert(QStringLiteral("_smb._tcp.local"));

    falcon::desktop::proto::AddNodeDialog dialog;
    dialog.apply_discovered_storage(candidate);

    bool saved = false;
    falcon::desktop::proto::NodeDraft saved_draft;
    QObject::connect(&dialog, &falcon::desktop::proto::AddNodeDialog::save_requested,
                     [&saved, &saved_draft](const falcon::desktop::proto::NodeDraft& draft) {
                         saved = true;
                         saved_draft = draft;
                     });

    QPushButton* save = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("保存配置")) save = button;
    }
    ASSERT_NE(save, nullptr);
    EXPECT_FALSE(save->isEnabled());
    save->click();
    EXPECT_FALSE(saved);

    dialog.set_connection_verified(true);
    EXPECT_TRUE(save->isEnabled());
    save->click();
    EXPECT_TRUE(saved);
    EXPECT_EQ(saved_draft.protocol, QStringLiteral("SMB"));
    EXPECT_EQ(saved_draft.endpoint, QStringLiteral("smb://192.168.1.20:445"));
}

// LAN-004: discovery cannot turn a NAS candidate into a task-capable
// FalconDaemon node, either through the protocol field or the preset buttons.
TEST_F(AddNodeDialogTest, DiscoveredStorageCannotSwitchToTaskNodePreset)
{
    falcon::desktop::NearbyDevice candidate;
    candidate.name = QStringLiteral("书房 NAS");
    candidate.channel = QStringLiteral("网络存储");
    candidate.addresses = {QStringLiteral("192.168.1.20:445")};
    candidate.service_types.insert(QStringLiteral("_smb._tcp.local"));

    falcon::desktop::proto::AddNodeDialog dialog;
    dialog.apply_discovered_storage(candidate);

    QLineEdit* protocol = nullptr;
    for (auto* edit : dialog.findChildren<QLineEdit*>()) {
        if (edit->text() == QStringLiteral("SMB")) protocol = edit;
    }
    ASSERT_NE(protocol, nullptr);
    EXPECT_TRUE(protocol->isReadOnly());
    EXPECT_FALSE(protocol->isEnabled());

    QPushButton* daemon_preset = nullptr;
    for (auto* button : dialog.findChildren<QPushButton*>()) {
        if (button->text() == QStringLiteral("Falcon Daemon")) daemon_preset = button;
    }
    ASSERT_NE(daemon_preset, nullptr);
    EXPECT_FALSE(daemon_preset->isEnabled());
    daemon_preset->click();
    EXPECT_EQ(protocol->text(), QStringLiteral("SMB"));
}

// 托盘右键菜单装配（原型 ui-next tray-windows 屏）：项集/顺序/文案逐项
// 钉住，两个勾选项（悬浮速度窗/开机自动启动）默认态与 checkable 语义在位
TEST(AirdropSelectDeviceTest, SelectDeviceChecksMatchingPairedRowOrClears)
{
    falcon::desktop::LocalStore& store = falcon::desktop::LocalStore::instance();
    for (const auto& d : store.paired_devices()) store.remove_paired_device(d.id);
    falcon::desktop::PairedDevice a; a.id = QStringLiteral("dev-sel-a"); a.name = QStringLiteral("甲电脑");
    falcon::desktop::PairedDevice b; b.id = QStringLiteral("dev-sel-b"); b.name = QStringLiteral("乙电脑");
    store.add_paired_device(a);
    store.add_paired_device(b);
    {
        falcon::desktop::proto::AirdropPage page;
        page.select_device(QStringLiteral("dev-sel-b"));
        EXPECT_EQ(page.selected_device_id(), QStringLiteral("dev-sel-b"));
        bool checked_b = false;
        for (auto* row : page.findChildren<QPushButton*>(QStringLiteral("deviceRow"))) {
            if (row->property("falcon_item_id").toString() == QStringLiteral("dev-sel-b")) {
                checked_b = row->isChecked();
            }
        }
        EXPECT_TRUE(checked_b);

        page.select_device(QStringLiteral("not-paired-id"));
        EXPECT_TRUE(page.selected_device_id().isEmpty()) << "不在已配对台账的 id 保持未选";
    }
    store.remove_paired_device(a.id);
    store.remove_paired_device(b.id);
}

TEST(SyncSettingsDefaultsTest, MatchesPrototypePrototypeTogglesDefaults)
{
    const falcon::desktop::SyncSettings d{};
    EXPECT_FALSE(d.friend_messages);
    EXPECT_TRUE(d.download_history);
    EXPECT_FALSE(d.clipboard);
    EXPECT_FALSE(d.dictionary);
    EXPECT_FALSE(d.phrases);
}

TEST(TrayMenuTest, FloatPolicyChecksSyncOnMenuAboutToShow)
{
    int current_policy = 1;
    falcon::desktop::TrayMenuHooks hooks;
    hooks.float_policy = [&]() { return current_policy; };
    hooks.set_float_policy = [](int) {};
    QMenu* menu = falcon::desktop::build_tray_menu(nullptr, hooks, true, true);
    ASSERT_NE(menu, nullptr);

    QMenu* float_menu = nullptr;
    for (QAction* a : menu->actions()) {
        if (a->menu() && a->text() == QStringLiteral("悬浮速度窗")) float_menu = a->menu();
    }
    ASSERT_NE(float_menu, nullptr);
    ASSERT_EQ(float_menu->actions().size(), 3);

    current_policy = 0;
    QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection);
    EXPECT_TRUE(float_menu->actions()[0]->isChecked());
    EXPECT_FALSE(float_menu->actions()[1]->isChecked());
    EXPECT_FALSE(float_menu->actions()[2]->isChecked());

    current_policy = 2;
    QMetaObject::invokeMethod(float_menu, "aboutToShow", Qt::DirectConnection);
    EXPECT_FALSE(float_menu->actions()[0]->isChecked());
    EXPECT_FALSE(float_menu->actions()[1]->isChecked());
    EXPECT_TRUE(float_menu->actions()[2]->isChecked());
    menu->deleteLater();
}

TEST(TrayMenuTest, ItemListMatchesPrototype)
{
    falcon::desktop::TrayMenuHooks hooks;
    hooks.summary = []() { return QStringLiteral("2 个任务 · 1.5 MB/s"); };
    hooks.task_action_counts = []() { return qMakePair(2, 1); };
    QMenu* menu = falcon::desktop::build_tray_menu(nullptr, hooks, true, true);
    ASSERT_NE(menu, nullptr);
    EXPECT_EQ(menu->objectName(), QStringLiteral("trayMenu"));
    EXPECT_GE(menu->minimumWidth(), 248);
    auto* brand_mark = menu->findChild<QLabel*>(QStringLiteral("trayMenuMark"));
    ASSERT_NE(brand_mark, nullptr);
    auto* header = menu->findChild<QLabel*>(QStringLiteral("trayMenuSummary"));
    ASSERT_NE(header, nullptr);
    EXPECT_TRUE(header->text().isEmpty());
    ASSERT_TRUE(QMetaObject::invokeMethod(menu, "aboutToShow", Qt::DirectConnection));
    EXPECT_EQ(header->text(), QStringLiteral("2 个任务 · 1.5 MB/s"));

    const QStringList expected = QStringList()
        << QStringLiteral("显示 / 隐藏主界面")
        << QStringLiteral("新建任务\tCtrl+N")
        << QStringLiteral("全部暂停（2）")
        << QStringLiteral("继续已暂停任务（1）")
        << QStringLiteral("展示传送码")
        << QStringLiteral("悬浮速度窗")
        << QStringLiteral("开机自动启动")
        << QStringLiteral("设置")
        << QStringLiteral("退出 Falcon");
    QStringList actual;
    int separators = 0;
    const QList<QAction*> actions = menu->actions();
    ASSERT_EQ(actions.size(), 12);  // 头部 + 9 项 + 2 分隔线
    for (const QAction* action : actions) {
        if (qobject_cast<const QWidgetAction*>(action)) {
            continue;
        }
        if (action->isSeparator()) {
            ++separators;
            continue;
        }
        actual << action->text();
    }
    EXPECT_EQ(actual, expected);
    EXPECT_EQ(separators, 2);  // after Resume paused / before Settings

    // first item is QWidgetAction header; separators at indices 5/9 (pair code and autostart grouped, settings and quit grouped),
    // float widget (7) and autostart (8) checkable with initial checked value from args; other actions not checkable
    const QList<QAction*> items = menu->actions();
    EXPECT_NE(qobject_cast<QWidgetAction*>(items.at(0)), nullptr);
    EXPECT_TRUE(items.at(5)->isSeparator());
    EXPECT_TRUE(items.at(9)->isSeparator());
    EXPECT_TRUE(items.at(7)->isCheckable());
    EXPECT_TRUE(items.at(7)->isChecked());
    EXPECT_TRUE(items.at(8)->isCheckable());
    EXPECT_TRUE(items.at(8)->isChecked());
    for (int i : {1, 2, 3, 4, 6, 10, 11}) {
        EXPECT_FALSE(items.at(i)->isCheckable()) << i;
    }

    // 图标:主界面 mark + 新建任务/全部暂停/展示传送码/设置/退出在位
    EXPECT_FALSE(items.at(1)->icon().isNull());
    EXPECT_FALSE(items.at(2)->icon().isNull());
    EXPECT_FALSE(items.at(3)->icon().isNull());
    EXPECT_FALSE(items.at(4)->icon().isNull());
    EXPECT_FALSE(items.at(6)->icon().isNull());
    EXPECT_FALSE(items.at(10)->icon().isNull());
    EXPECT_FALSE(items.at(11)->icon().isNull());
    delete menu;
}

TEST(DesktopFontTest, BundledFamiliesAreRegistered)
{
    const int noto_id = QFontDatabase::addApplicationFont(
        QStringLiteral(":/fonts/NotoSansSC-VF.ttf"));
    ASSERT_GE(noto_id, 0);
    EXPECT_TRUE(QFontDatabase::applicationFontFamilies(noto_id)
                    .contains(QStringLiteral("Noto Sans SC")));

    const int mono_id = QFontDatabase::addApplicationFont(
        QStringLiteral(":/fonts/JetBrainsMono-VF.ttf"));
    ASSERT_GE(mono_id, 0);
    EXPECT_TRUE(QFontDatabase::applicationFontFamilies(mono_id)
                    .contains(QStringLiteral("JetBrains Mono")));
}

} // namespace


int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // LocalStore（local_store.json）随 AppConfigLocation 落进临时目录：
    // 与真实用户配置隔离，用例内增删节点不落生产面
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QApplication app(argc, argv);
    if (!config_root.isValid()) return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config_root.path());
    falcon::desktop::LocalStore::instance(config_root.path());
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-device-pages-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
