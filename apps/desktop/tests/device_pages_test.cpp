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
#include "dialogs/flow_dialogs.hpp"
#include "services/local_store.hpp"
#include "services/storage_service.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QPushButton>
#include <QTemporaryDir>
#include <QVector>

namespace falcon::desktop {

using proto::NasNodesPage;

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

} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // LocalStore（local_store.json）随 AppConfigLocation 落进临时目录：
    // 与真实用户配置隔离，用例内增删节点不落生产面
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-device-pages-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
