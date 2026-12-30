/**
 * @file autostart_test.cpp
 * @brief Autostart toggle regression tests (todo UI-TRAY-002).
 *
 * Pins the Linux XDG contract (XDG_CONFIG_HOME isolated into a temp dir):
 * - Enabling creates the desktop entry with a quoted Exec path; disabling removes it.
 * - Disabling when unregistered is idempotent.
 * - Quoting round-trips for paths containing spaces.
 * - Command form is a quoted absolute path; an empty program falls back to the
 *   current process path.
 *
 * The Windows registry surface (autostart_win.hpp) is not exercised here; it is
 * verified by the dedicated host probe (see the UI-TRAY-002 acceptance line).
 *
 * Shares main() with download_page_test.cpp (QApplication offscreen fallback).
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
#ifdef Q_OS_WIN
        // This suite covers the XDG desktop-entry surface only. Querying or
        // mutating the real HKCU Run key here would depend on (and disturb) the
        // host user's autostart state; the Windows probe covers that surface.
        GTEST_SKIP() << "Linux XDG autostart surface; Windows registry is covered by the host probe";
#endif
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
    // Paths with spaces must stay quoted (otherwise the .desktop Exec line breaks).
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
    // An empty program falls back to the current process path (the offscreen test binary).
    const QString fallback = autostart::quoted_command(QString());
    EXPECT_FALSE(fallback.isEmpty());
    EXPECT_EQ(fallback, QStringLiteral("\"%1\"")
                            .arg(QCoreApplication::applicationFilePath()));
}

}  // namespace
}  // namespace falcon::desktop
