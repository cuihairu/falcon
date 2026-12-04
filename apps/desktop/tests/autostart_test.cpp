/**
 * @file autostart_test.cpp
 * @brief 开机自启动开关回归（todo UI-TRAY-002）
 *
 * 钉住契约（Linux XDG 分支，XDG_CONFIG_HOME 隔离进临时目录）：
 * - 启用 → 注册本体存在且 Exec 为带引号路径；停用 → 注册本体消失
 * - 未注册时停用幂等成功
 * - 含空格路径的引号往返
 * - 命令形态 = 带引号的绝对路径；program 空串回落当前进程
 *
 * Windows 注册面（autostart_win.hpp）不经本测试——由真实 Windows 主机上
 * 的独立探针执行（见 todo UI-TRAY-002 验收行）。
 *
 * 与 download_page_test.cpp 同一 main（QApplication offscreen 回落）。
 */

#include "services/autostart.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <gtest/gtest.h>

#include <memory>
#include <optional>

namespace falcon::desktop {
namespace {

class AutostartTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        if (qEnvironmentVariableIsSet("XDG_CONFIG_HOME")) {
            saved_xdg_ = qEnvironmentVariable("XDG_CONFIG_HOME");
        }
        temp_ = std::make_unique<QTemporaryDir>();
        qputenv("XDG_CONFIG_HOME",
                (temp_->path() + QStringLiteral("/config")).toUtf8());
    }

    void TearDown() override
    {
        if (saved_xdg_.has_value()) {
            qputenv("XDG_CONFIG_HOME", saved_xdg_->toUtf8());
        } else {
            qunsetenv("XDG_CONFIG_HOME");
        }
        temp_.reset();
    }

    std::optional<QString> saved_xdg_;
    std::unique_ptr<QTemporaryDir> temp_;
};

TEST_F(AutostartTest, RoundTripEnableDisable)
{
    ASSERT_FALSE(autostart::enabled());

    QString error;
    ASSERT_TRUE(autostart::set_enabled(
        true, QStringLiteral("/opt/falcon bin/falcon-desktop"), &error))
        << error.toStdString();
    EXPECT_TRUE(autostart::enabled());
    // 路径含空格必须保持引号（否则 autostart .desktop 的 Exec 断裂）
    EXPECT_EQ(autostart::registered_command(),
              QStringLiteral("\"/opt/falcon bin/falcon-desktop\""));

    EXPECT_TRUE(autostart::set_enabled(false, QString(), &error)) << error.toStdString();
    EXPECT_FALSE(autostart::enabled());
    EXPECT_TRUE(autostart::registered_command().isEmpty());
}

TEST_F(AutostartTest, DisableWithoutRegistrationIsIdempotent)
{
    QString error;
    EXPECT_TRUE(autostart::set_enabled(false, QString(), &error)) << error.toStdString();
    EXPECT_FALSE(autostart::enabled());
}

TEST_F(AutostartTest, ReEnableOverwritesEntry)
{
    QString error;
    ASSERT_TRUE(autostart::set_enabled(true, QStringLiteral("/old/path"), &error))
        << error.toStdString();
    ASSERT_TRUE(autostart::set_enabled(true, QStringLiteral("/new/path"), &error))
        << error.toStdString();
    EXPECT_TRUE(autostart::enabled());
    EXPECT_EQ(autostart::registered_command(), QStringLiteral("\"/new/path\""));
}

TEST_F(AutostartTest, QuotedCommandWrapsProgramPath)
{
    EXPECT_EQ(autostart::quoted_command(QStringLiteral("/usr/local/bin/falcon-desktop")),
              QStringLiteral("\"/usr/local/bin/falcon-desktop\""));
    // program 为空回落当前进程（offscreen 测试主程序自身路径）
    const QString fallback = autostart::quoted_command(QString());
    EXPECT_FALSE(fallback.isEmpty());
    EXPECT_EQ(fallback, QStringLiteral("\"%1\"")
                            .arg(QCoreApplication::applicationFilePath()));
}

}  // namespace
}  // namespace falcon::desktop
