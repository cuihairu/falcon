/**
 * @file settings_page_ai_mcp_test.cpp
 * @brief 设置页「AI 与 MCP」区块回归测试
 *
 * 覆盖（对应 settings_page_ai_mcp.cpp 的如实边界）：
 * - 区块与控件就位（objectName 锚点）
 * - 复选框初始态反映 daemon.json 的 mcp.enabled
 * - apply 补丁写 daemon.json 且保留其余键
 * - MCP 地址由 daemon RPC URL 推导（去 /jsonrpc 接 /mcp）
 * - 客户端接入配置预览随下拉切换（Desktop/Code/Cursor/通用）
 * - 访问令牌回显为密码模式且与 RPC 密钥同源
 * - daemon 未启用时状态行如实提示、测试连接按钮禁用
 *
 * 隔离：get_default_config_dir() 在 Windows 取 %APPDATA%，main 里把
 * APPDATA 指到临时目录，测试不碰真实用户配置。
 */
#include "pages/settings_page.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSettings>
#include <QMessageBox>
#include <QTimer>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

namespace fs = std::filesystem;

/// 测试隔离配置目录（main 注入 APPDATA/HOME 后生效）
fs::path config_dir()
{
#ifdef _WIN32
    return fs::path(qgetenv("APPDATA").constData()) / "falcon";
#else
    return fs::path(qgetenv("HOME").constData()) / ".config" / "falcon";
#endif
}

void write_daemon_json(const std::string& body)
{
    std::error_code ec;
    fs::create_directories(config_dir(), ec);
    std::ofstream out(config_dir() / "daemon.json", std::ios::trunc);
    out << body;
}

std::string read_daemon_json()
{
    std::ifstream in(config_dir() / "daemon.json");
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

} // namespace

TEST(AiMcpSettingsPage, SectionAndControlsExist) {
    falcon::desktop::SettingsPage page;
    EXPECT_NE(page.findChild<QGroupBox*>(QStringLiteral("aiMcpSection")), nullptr);
    EXPECT_NE(page.findChild<QCheckBox*>(QStringLiteral("mcpEnabled")), nullptr);
    EXPECT_NE(page.findChild<QLabel*>(QStringLiteral("mcpStatus")), nullptr);
    EXPECT_NE(page.findChild<QLineEdit*>(QStringLiteral("mcpEndpoint")), nullptr);
    EXPECT_NE(page.findChild<QLineEdit*>(QStringLiteral("mcpSecretEcho")), nullptr);
    EXPECT_NE(page.findChild<QComboBox*>(QStringLiteral("mcpClientCombo")), nullptr);
    EXPECT_NE(page.findChild<QPlainTextEdit*>(QStringLiteral("mcpConfigPreview")), nullptr);
    EXPECT_NE(page.findChild<QPushButton*>(QStringLiteral("mcpTestConnection")), nullptr);
    EXPECT_NE(page.findChild<QLabel*>(QStringLiteral("mcpTestResult")), nullptr);
}

TEST(AiMcpSettingsPage, CheckboxReflectsDaemonJson) {
    // 无配置文件 → 默认未启用（与 daemon 缺省一致）
    std::error_code ec;
    fs::remove(config_dir() / "daemon.json", ec);
    {
        falcon::desktop::SettingsPage page;
        EXPECT_FALSE(page.is_mcp_enabled());
    }
    // mcp.enabled=true 且夹带无关键 → 复选框回读 true
    write_daemon_json(R"({"rpc":{"port":6800},"mcp":{"enabled":true}})");
    {
        falcon::desktop::SettingsPage page;
        EXPECT_TRUE(page.is_mcp_enabled());
    }
}

TEST(AiMcpSettingsPage, ApplyPatchesDaemonJsonPreservingOtherKeys) {
    write_daemon_json(R"({"rpc":{"port":6800,"secret":"keep-me"},"mcp":{"enabled":false}})");
    falcon::desktop::SettingsPage page;
    ASSERT_FALSE(page.is_mcp_enabled());

    page.set_mcp_enabled(true);
    QString error;
    ASSERT_TRUE(page.apply_mcp_settings(&error)) << error.toStdString();

    const std::string patched = read_daemon_json();
    // mcp.enabled 翻转，其余键原样保留
    EXPECT_NE(patched.find("\"enabled\": true"), std::string::npos);
    EXPECT_NE(patched.find("\"keep-me\""), std::string::npos);
    EXPECT_NE(patched.find("\"port\": 6800"), std::string::npos);

    // 再关回去
    page.set_mcp_enabled(false);
    ASSERT_TRUE(page.apply_mcp_settings(&error)) << error.toStdString();
    EXPECT_NE(read_daemon_json().find("\"enabled\": false"), std::string::npos);
}

TEST(AiMcpSettingsPage, EndpointDerivesFromDaemonRpcUrl) {
    falcon::desktop::SettingsPage page;
    page.set_daemon_mode_enabled(true);

    page.set_daemon_rpc_url(QStringLiteral("http://127.0.0.1:6800/jsonrpc"));
    EXPECT_EQ(page.get_mcp_endpoint(), QStringLiteral("http://127.0.0.1:6800/mcp"));

    page.set_daemon_rpc_url(QStringLiteral("http://192.168.1.10:6800/jsonrpc"));
    EXPECT_EQ(page.get_mcp_endpoint(), QStringLiteral("http://192.168.1.10:6800/mcp"));

    // 空 URL 回落本机默认
    page.set_daemon_rpc_url(QString());
    EXPECT_EQ(page.get_mcp_endpoint(), QStringLiteral("http://127.0.0.1:6800/mcp"));
}

TEST(AiMcpSettingsPage, ConfigPreviewFollowsClientSelection) {
    falcon::desktop::SettingsPage page;
    page.set_daemon_mode_enabled(true);
    page.set_daemon_rpc_url(QStringLiteral("http://127.0.0.1:6800/jsonrpc"));

    auto* combo = page.findChild<QComboBox*>(QStringLiteral("mcpClientCombo"));
    auto* preview = page.findChild<QPlainTextEdit*>(QStringLiteral("mcpConfigPreview"));
    ASSERT_NE(combo, nullptr);
    ASSERT_NE(preview, nullptr);
    ASSERT_EQ(combo->count(), 4);

    combo->setCurrentIndex(0); // Claude Desktop：stdio 包装器 JSON
    QString text = preview->toPlainText();
    EXPECT_TRUE(text.contains(QStringLiteral("mcpServers")));
    EXPECT_TRUE(text.contains(QStringLiteral("falcon-mcp")));
    // stdio 包装器取 RPC 根地址（去 /jsonrpc 尾）
    EXPECT_TRUE(text.contains(QStringLiteral("http://127.0.0.1:6800")));

    combo->setCurrentIndex(1); // Claude Code：CLI 一行
    text = preview->toPlainText();
    EXPECT_TRUE(text.contains(QStringLiteral("claude mcp add")));
    EXPECT_TRUE(text.contains(QStringLiteral("--transport stdio")));

    combo->setCurrentIndex(2); // Cursor：与 Desktop 同构
    text = preview->toPlainText();
    EXPECT_TRUE(text.contains(QStringLiteral("mcpServers")));

    combo->setCurrentIndex(3); // 通用客户端：Streamable HTTP 直连 /mcp + Bearer
    text = preview->toPlainText();
    EXPECT_TRUE(text.contains(QStringLiteral("streamable-http")));
    EXPECT_TRUE(text.contains(QStringLiteral("http://127.0.0.1:6800/mcp")));
    EXPECT_TRUE(text.contains(QStringLiteral("Bearer")));

    // 密钥以占位符呈现，真实密钥不落预览
    EXPECT_FALSE(text.contains(QStringLiteral("super-secret")));
}

TEST(AiMcpSettingsPage, SecretEchoIsPasswordModeAndMirrorsRpcSecret) {
    falcon::desktop::SettingsPage page;
    auto* echo = page.findChild<QLineEdit*>(QStringLiteral("mcpSecretEcho"));
    ASSERT_NE(echo, nullptr);
    EXPECT_EQ(echo->echoMode(), QLineEdit::Password);
    EXPECT_TRUE(echo->isReadOnly());

    page.set_daemon_rpc_secret(QStringLiteral("super-secret"));
    EXPECT_EQ(echo->text(), QStringLiteral("super-secret"));
}

TEST(AiMcpSettingsPage, DaemonOffDisablesTestAndStatesIt) {
    falcon::desktop::SettingsPage page;
    auto* test_button = page.findChild<QPushButton*>(QStringLiteral("mcpTestConnection"));
    ASSERT_NE(test_button, nullptr);

    page.set_daemon_mode_enabled(false);
    EXPECT_FALSE(test_button->isEnabled());
    EXPECT_TRUE(page.get_mcp_status_text().contains(
        QString::fromUtf8("未启用 Daemon")));

    page.set_daemon_mode_enabled(true);
    EXPECT_TRUE(test_button->isEnabled());
    // 未配置密钥时如实提示 /mcp 将拒绝所有请求
    page.set_daemon_rpc_secret(QString());
    EXPECT_TRUE(page.get_mcp_status_text().contains(
        QString::fromUtf8("未配置 RPC 密钥")));
}

TEST(AiMcpSettingsPage, TogglingSwitchWritesDaemonJsonImmediatelyAndRollsBackOnError) {
    write_daemon_json(R"({"rpc":{"port":6801,"secret":"keep"},"mcp":{"enabled":false}})");
    falcon::desktop::SettingsPage page;
    page.set_daemon_mode_enabled(true);
    auto* box = page.findChild<QCheckBox*>(QStringLiteral("mcpEnabled"));
    ASSERT_NE(box, nullptr);
    ASSERT_FALSE(page.is_mcp_enabled());

    // no Apply click needed: toggling the switch alone writes to disk while preserving other keys
    box->click();
    EXPECT_TRUE(page.is_mcp_enabled());
    const std::string on_json = read_daemon_json();
    EXPECT_NE(on_json.find("\"enabled\": true"), std::string::npos);
    EXPECT_NE(on_json.find("6801"), std::string::npos);
    EXPECT_NE(on_json.find("keep"), std::string::npos);
    EXPECT_TRUE(page.get_mcp_status_text().contains(
        QString::fromUtf8("目标配置：已启用")));

    box->click();
    EXPECT_FALSE(page.is_mcp_enabled());
    EXPECT_NE(read_daemon_json().find("\"enabled\": false"), std::string::npos);
    EXPECT_TRUE(page.get_mcp_status_text().contains(
        QString::fromUtf8("目标配置：未启用")));

    // corrupted JSON makes patch parse fail: switch rolls back and warns (auto-close modal box)
    write_daemon_json("{bad-json");
    {
        falcon::desktop::SettingsPage broken_page;
        broken_page.set_daemon_mode_enabled(true);
        auto* broken_box = broken_page.findChild<QCheckBox*>(QStringLiteral("mcpEnabled"));
        ASSERT_NE(broken_box, nullptr);
        bool warning_closed = false;
        QTimer timer;
        timer.setInterval(20);
        QObject::connect(&timer, &QTimer::timeout, &broken_page, [&]() {
            if (auto* modal = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                modal->reject();
                warning_closed = true;
            }
        });
        timer.start();
        broken_box->click();
        timer.stop();
        EXPECT_TRUE(warning_closed);
        EXPECT_FALSE(broken_box->isChecked()) << "写盘失败后勾选态必须回滚";
        EXPECT_FALSE(broken_page.is_mcp_enabled());
    }
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir config_root;
    if (!config_root.isValid()) return 1;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    qputenv("XDG_DATA_HOME", config_root.path().toUtf8());
    // get_default_config_dir() 直接读环境变量（不经 QStandardPaths），
    // Windows 用 APPDATA、其余平台用 HOME 指到临时目录。
#ifdef _WIN32
    qputenv("APPDATA", config_root.path().toUtf8());
#else
    qputenv("HOME", config_root.path().toUtf8());
#endif
    QApplication app(argc, argv);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config_root.path());
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("FalconTeam"));
    QCoreApplication::setApplicationName(QStringLiteral("Falcon"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
