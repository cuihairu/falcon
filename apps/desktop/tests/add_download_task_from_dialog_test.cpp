/**
 * @file add_download_task_from_dialog_test.cpp
 * @brief 添加任务对话框 → 下载引擎 的选项映射回归（UI-DL / UI-RD-002 差异 44）
 *
 * 钉住对话框字段落到引擎的这层接线：保存路径、文件名、User Agent、
 * 对话框设定的下载目录都真实生效——回环 MockHttpServer 承接请求，
 * 断言落盘文件内容与服务端收到的 UA 头。对话框字段本身（UA 为纯
 * 输入框预填 Falcon/1.0 等）已由 add_download_dialog_test.cpp 覆盖，
 * 本层只验「对话框 → DownloadOptions → 引擎」不丢字段。
 *
 * 不出网；事件循环泵等待任务终态（引擎下载跑在内部线程）。
 */

#include "dialogs/add_download_dialog.hpp"
#include "mock_http_server.hpp"
#include "utils/url_detector.hpp"
#include "http_handler.hpp"

#include <falcon/download_engine.hpp>

#include <gtest/gtest.h>

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>

#include <functional>
#include <map>

#include <chrono>
#include <string>
#include <thread>

namespace falcon::desktop {
namespace {

/// 泵事件循环直到谓词为真或超时（引擎状态经 Qt 无关线程推进，UI 侧只需
/// 让 QApplication 持续活着即可，此处统一泵事件保证跨平台一致性）
bool pump_until(const std::function<bool()>& done, int timeout_ms)
{
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > timeout_ms) {
            return false;
        }
        QApplication::processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

/// 与 main_window.cpp 的对话框分支同构：对话框字段 → DownloadOptions
falcon::DownloadOptions options_from_dialog(AddDownloadDialog& dialog)
{
    falcon::DownloadOptions options;
    options.max_connections = static_cast<std::size_t>(dialog.get_connections());
    options.output_directory = dialog.get_save_path().toStdString();
    options.output_filename = dialog.get_file_name().toStdString();
    options.user_agent = dialog.get_user_agent().toStdString();
    options.referer = dialog.get_referrer().toStdString();
    options.max_retries = 0;
    return options;
}

/// 只装 HTTP 侧处理器（http 处理器内含 HLS 委托，不装 BT 等重依赖）；
/// 经工厂注册——引擎按 URL 首次使用时创建处理器
void install_http_handlers(falcon::DownloadEngine& engine)
{
    engine.register_handler_factory([]() {
        return falcon::protocols::create_http_handler();
    });
}

TEST(AddDownloadTaskFromDialogTest, DialogFieldsReachEngineAndFileLands)
{
    QTemporaryDir save_dir;
    ASSERT_TRUE(save_dir.isValid());

    MockHttpServer server([](const std::string& method, const std::string&,
                              const std::map<std::string, std::string>& headers) {
        if (method != "GET" && method != "HEAD") {
            return MockHttpServer::Response{405, ""};
        }
        MockHttpServer::Response resp;
        resp.status = 200;
        resp.body = std::string(4096, 'x');
        resp.headers["Content-Type"] = "application/octet-stream";
        (void)headers;
        return resp;
    });
    ASSERT_TRUE(server.start());

    const QString url = QString::fromStdString(server.base_url() + "/remote-name.bin");
    UrlInfo info = UrlDetector::parse_url(url);
    ASSERT_TRUE(info.is_valid);

    AddDownloadDialog dialog(info);
    dialog.set_request_user_agent(QStringLiteral("Falcon-Test-AGENT/9.9"));
    dialog.set_default_save_path(save_dir.path());

    falcon::DownloadEngine engine;
    // 只注册 HTTP 处理链（http 处理器内含 HLS 委托；不注册 BT 等重插件）
    install_http_handlers(engine);
    engine.set_cleanup_interval(std::chrono::hours(24 * 365));
    auto task = engine.add_task(url.toStdString(), options_from_dialog(dialog));
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(pump_until([&]() {
        const auto status = task->status();
        return status == falcon::TaskStatus::Completed ||
               status == falcon::TaskStatus::Failed ||
               status == falcon::TaskStatus::Cancelled;
    }, 15000)) << "download did not reach a terminal state: "
                << task->error_message();
    EXPECT_EQ(task->status(), falcon::TaskStatus::Completed)
        << "error: " << task->error_message()
        << " output_path: " << task->output_path();

    // 保存路径来自对话框；文件名取 URL 末段
    const QString expected = QDir(save_dir.path()).filePath(QStringLiteral("remote-name.bin"));
    ASSERT_TRUE(QFile::exists(expected)) << expected.toStdString();
    QFile file(expected);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_EQ(file.size(), 4096);

    // UA 头逐字来自对话框字段
    EXPECT_EQ(server.last_request_header("user-agent"), "Falcon-Test-AGENT/9.9");
}

}  // namespace
}  // namespace falcon::desktop

/// 自定义 main（QApplication 级，无 gtest_main；app name 与生产隔离）
int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-add-task-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
