/**
 * @file cloud_page_test.cpp
 * @brief CloudPage 外部携带上传回归测试（todo UI-CLOUD-004）
 *
 * 钉住「任务菜单/文件详情 → 添加到云盘」链路（begin_external_upload）：
 * - 未连接时文件挂起，连接后确认目标再上传，
 *   完成回调刷新目录——远端结果（列表中的对象）在页面上可见
 * - 目标存储不支持上传（OSS）时保持挂起 + 零 PUT（状态栏提示，无弹窗）
 *
 * 服务层上传语义（体逐字节/NUL 安全/鉴权）已由
 * falcon_desktop_storage_tests 与 falcon_storage_tests 覆盖，本层只钉
 * 页面接线与时机（确认后才开始、刷新可见）。成功路径全走回环
 * MockHttpServer（storage 包共享基建），不出网。注入式构造
 * CloudPage(parent, service) 隔离 QSettings 配置面。
 *
 * 自定义 main（QApplication 级，无 gtest_main）；offscreen 回落，
 * app name 与生产隔离（load_configs 读不到真实用户配置）。
 */

#include "pages/cloud_page.hpp"
#include "services/storage_service.hpp"
#include "mock_http_server.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QTableWidget>
#include <QThread>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <system_error>

namespace falcon::desktop {
namespace {

// 事件循环自旋等待（storage_service_test 同口径：processEvents 驱动）
bool spin_until(const std::function<bool()>& pred, int timeout_ms = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!pred()) {
        if (timer.elapsed() >= timeout_ms) {
            return false;
        }
        QApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    return true;
}

CloudStorageConfig make_config(const QString& name, const QString& protocol,
                               const QString& endpoint)
{
    CloudStorageConfig config;
    config.name = name;
    config.protocol = protocol;
    config.endpoint = endpoint;
    config.access_key = QStringLiteral("AKIA_TEST");
    config.secret_key = QStringLiteral("secret");
    config.region = QStringLiteral("us-west-2");
    config.bucket = QStringLiteral("testbucket");
    return config;
}

/// 本地待上传文件真实落盘（含 NUL）。文件名必须按用例区分：两用例经
/// gtest_discover_tests 各自一进程并发跑，共享 /tmp 固定名会互相覆盖
/// 在途上传文件，体逐字节断言偶发假红（2026-12-03 压测 8/12 复现实证）
QString write_temp_file(const QString& file_name, const std::string& payload)
{
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path(ec);
    if (ec) {
        return {};
    }
    const auto path = dir / file_name.toStdString();
    {
        std::ofstream out(path, std::ios::binary);
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }
    return QString::fromStdString(path.string());
}

/// 页面上的状态文本（status_label_ 私有，按 QLabel 全文扫描）
QStringList page_labels(const CloudPage& page)
{
    QStringList texts;
    const auto labels = page.findChildren<QLabel*>();
    for (const auto* label : labels) {
        texts << label->text();
    }
    return texts;
}

/// 表格首行名称（空表返回空串）
QString first_row_name(const CloudPage& page)
{
    const auto* table = page.findChild<QTableWidget*>();
    if (table == nullptr || table->rowCount() < 1) {
        return {};
    }
    const auto* item = table->item(0, 0);
    return item != nullptr ? item->text() : QString();
}

class CloudPageExternalUploadTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        service_ = QSharedPointer<StorageService>::create();
        page_ = std::make_unique<CloudPage>(nullptr, service_);
        page_->resize(960, 640);
        error_count_ = 0;
        QObject::connect(service_.get(), &StorageService::error, service_.get(),
                [this](const QString&, const QString&) { ++error_count_; });
    }

    void confirm_upload()
    {
        const auto buttons = page_->findChildren<QPushButton*>();
        const auto upload = std::find_if(buttons.begin(), buttons.end(), [](QPushButton* button) {
            return button->text() == QStringLiteral("上传");
        });
        ASSERT_NE(upload, buttons.end());
        ASSERT_TRUE((*upload)->isEnabled());
        QTimer::singleShot(0, page_.get(), [] {
            if (auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                dialog->button(QMessageBox::Yes)->click();
            }
        });
        (*upload)->click();
    }

    QSharedPointer<StorageService> service_;
    std::unique_ptr<CloudPage> page_;
    int error_count_ = 0;
};

TEST_F(CloudPageExternalUploadTest, ExternalUploadWaitsForConfirmationAndShowsRemoteResult)
{
    static const std::string payload = std::string("bin\0ary!", 8);
    // 列表（连接时与上传完成后的刷新）返回刚上传的对象：表内容即远端结果
    static const std::string kListBody =
        R"({"Contents":[{"Key":"falcon-cloud-page-up1.bin","Size":)" +
        std::to_string(payload.size()) +
        R"(,"LastModified":"2026-12-03T00:00:00Z","ETag":"\"c1\""}]})";
    MockHttpServer server([](const std::string& method, const std::string& path) {
        if (method == "PUT") {
            return MockHttpServer::Response{201, ""};
        }
        if (path.find("list-type=2") != std::string::npos) {
            return MockHttpServer::Response{200, kListBody};
        }
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());

    // 未连接先挂起：页面出现「待上传」提示，零网络请求
    const QString local = write_temp_file("falcon-cloud-page-up1.bin", payload);
    ASSERT_FALSE(local.isEmpty());
    page_->begin_external_upload(local);
    EXPECT_TRUE(page_labels(*page_).join(QChar(';')).contains(
        QStringLiteral("待上传")));
    EXPECT_TRUE(server.requests().empty());

    ASSERT_TRUE(service_->connect_storage(
        make_config("s3up", "s3", QString::fromStdString(server.base_url()))));
    ASSERT_TRUE(spin_until([&] { return !first_row_name(*page_).isEmpty(); }));
    for (const auto& [method, path] : server.requests()) {
        EXPECT_NE(method, "PUT") << path;
    }
    confirm_upload();

    // 上传回调里「上传完成」标签会被 refresh_directory 同帧覆盖为
    // 「加载中...」（setText 与 refresh 同栈），标签不可观测；钉稳定证据：
    // PUT 已发车 + 完成回调刷新目录后表格出现远端对象（可看到远端结果）
    ASSERT_TRUE(spin_until([&] {
        for (const auto& [method, path] : server.requests()) {
            if (method == "PUT"
                && path == "/testbucket/falcon-cloud-page-up1.bin") {
                return first_row_name(*page_) == "falcon-cloud-page-up1.bin";
            }
        }
        return false;
    })) << "确认目标后上传并刷新目录";

    // 请求面钉路径与体逐字节（含 NUL）
    const auto reqs = server.requests();
    const auto bodies = server.bodies();
    ASSERT_EQ(reqs.size(), bodies.size());
    bool saw_put = false;
    for (size_t i = 0; i < reqs.size(); ++i) {
        if (reqs[i].first == "PUT") {
            saw_put = true;
            EXPECT_EQ(reqs[i].second, "/testbucket/falcon-cloud-page-up1.bin")
                << reqs[i].second;
            EXPECT_EQ(bodies[i], payload) << "body size " << bodies[i].size();
        }
    }
    EXPECT_TRUE(saw_put);
    EXPECT_EQ(error_count_, 0);

    QFile::remove(local);
}

TEST_F(CloudPageExternalUploadTest, ExternalUploadOnUnsupportedStorageStaysPendingWithoutPut)
{
    // OSS 无上传能力：挂起保持 + 零 PUT + 提示（无弹窗无 error 信号）
    MockHttpServer server([](const std::string&, const std::string&) {
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(service_->connect_storage(
        make_config("ossbox", "oss", QString::fromStdString(server.base_url()))));
    ASSERT_TRUE(service_->is_connected(QStringLiteral("ossbox")));
    QApplication::processEvents(QEventLoop::AllEvents, 50);

    const QString local = write_temp_file("falcon-cloud-page-up2.bin", "payload");
    ASSERT_FALSE(local.isEmpty());
    page_->begin_external_upload(local);

    QApplication::processEvents(QEventLoop::AllEvents, 50);
    EXPECT_TRUE(page_labels(*page_).join(QChar(';')).contains(
        QStringLiteral("不支持上传")));
    for (const auto& [method, path] : server.requests()) {
        EXPECT_NE(method, "PUT") << path;
    }
    EXPECT_EQ(error_count_, 0);

    // Keep the pending source when switching from read-only storage to S3.
    MockHttpServer s3_server([](const std::string& method, const std::string& path) {
        if (method == "PUT") {
            return MockHttpServer::Response{201, ""};
        }
        if (path.find("list-type=2") != std::string::npos) {
            return MockHttpServer::Response{200,
                R"({"Contents":[{"Key":"falcon-cloud-page-up2.bin","Size":7,)"
                R"("LastModified":"2026-12-03T00:00:00Z","ETag":"\"c2\""}]})"};
        }
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(s3_server.start());
    ASSERT_TRUE(service_->connect_storage(
        make_config("s3up", "s3", QString::fromStdString(s3_server.base_url()))));
    ASSERT_TRUE(spin_until([&] { return first_row_name(*page_) == "falcon-cloud-page-up2.bin"; }));
    confirm_upload();

    EXPECT_TRUE(spin_until([&] {
        bool saw_put = false;
        for (const auto& [method, path] : s3_server.requests()) {
            if (method == "PUT"
                && path == "/testbucket/falcon-cloud-page-up2.bin") {
                saw_put = true;
            }
        }
        return saw_put && first_row_name(*page_) == "falcon-cloud-page-up2.bin";
    })) << "切换到可写连接并确认后，才上传待选文件";
    bool saw_put = false;
    for (const auto& [method, path] : s3_server.requests()) {
        if (method == "PUT") {
            saw_put = true;
            EXPECT_EQ(path, "/testbucket/falcon-cloud-page-up2.bin") << path;
        }
    }
    EXPECT_TRUE(saw_put);

    QFile::remove(local);
}

TEST_F(CloudPageExternalUploadTest, OpenStorageConfigConnectsAndListsRemoteDirectory)
{
    // todo NAS-008 验收面：以节点换算的配置直连（open_storage_config）
    // → 浏览器面板出现该节点远端根目录内容；面板字段按配置回填。
    MockHttpServer server([](const std::string& method, const std::string& path) {
        if (method == "PROPFIND" && path == "/") {
            const std::string body =
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                "<d:multistatus xmlns:d=\"DAV:\">"
                "<d:response><d:href>/</d:href><d:propstat><d:prop>"
                "<d:resourcetype><d:collection/></d:resourcetype>"
                "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
                "</d:response>"
                "<d:response><d:href>/falcon-nas-dav.bin</d:href>"
                "<d:propstat><d:prop><d:resourcetype/>"
                "<d:getcontentlength>1048576</d:getcontentlength></d:prop>"
                "<d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
                "</d:response></d:multistatus>";
            return MockHttpServer::Response{
                207, body, {{"Content-Type", "application/xml"}}};
        }
        return MockHttpServer::Response{204, ""};
    });
    ASSERT_TRUE(server.start());

    CloudStorageConfig config = make_config(
        "nasdav", "webdav", QString::fromStdString(server.base_url()));
    config.bucket.clear();
    page_->open_storage_config(config);

    // 远端根目录内容进表（打开对应远端目录的稳定证据）
    EXPECT_TRUE(spin_until([&] {
        return first_row_name(*page_) == "falcon-nas-dav.bin";
    })) << "打开目录后云盘页必须列出该节点远端根目录内容";

    // 面板字段按配置回填（用户所见即本次连接所用）
    QString edits;
    for (const auto* edit : page_->findChildren<QLineEdit*>()) {
        edits += edit->text() + QChar(';');
    }
    EXPECT_TRUE(edits.contains(QString::fromStdString(server.base_url())))
        << edits.toStdString();
    EXPECT_EQ(error_count_, 0);
}

} // namespace
} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    // 与生产 app name 隔离：CloudPage load_configs 读不到真实用户配置
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-cloud-page-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
