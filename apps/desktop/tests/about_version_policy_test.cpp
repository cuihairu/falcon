/**
 * @file about_version_policy_test.cpp
 * @brief UI-UX-004 Qt-free about/version copy policy tests
 */
#include <services/about_version_policy.hpp>

#include <gtest/gtest.h>

using namespace falcon::desktop::about_version_policy;

TEST(AboutVersionPolicyTest, FormatIncludesBuildInfoAndTimezone)
{
    VersionInfo info;
    info.desktop_version = "0.1.0";
    info.build_version = "0.1.0";
    info.build_date = "2026-12-30";
    info.build_commit = "747e6d57";
    info.platform = "Windows 11 / windows";
    info.core_version = "0.1.0";
    info.qt_compiled_version = "6.8.0";
    info.qt_runtime_version = "6.8.0";
    info.timezone = "Asia/Shanghai";
    const auto text = format_version_info(info);
    EXPECT_TRUE(is_safe_version_text(text));
    EXPECT_NE(text.find("747e6d57"), std::string::npos);
    EXPECT_NE(text.find("2026-12-30"), std::string::npos);
    EXPECT_NE(text.find("Asia/Shanghai"), std::string::npos);
    EXPECT_NE(text.find("Qt 编译版本: 6.8.0"), std::string::npos);
    EXPECT_NE(text.find("Qt 运行库版本: 6.8.0"), std::string::npos);
}

TEST(AboutVersionPolicyTest, UnknownFieldsAreExplicitAndStillSafe)
{
    VersionInfo info;
    info.desktop_version = "0.1.0";
    const auto text = format_version_info(info);
    EXPECT_TRUE(is_safe_version_text(text));
    EXPECT_NE(text.find("构建提交: 未知"), std::string::npos);
    EXPECT_NE(text.find("编译日期: 未知"), std::string::npos);
}

TEST(AboutVersionPolicyTest, PrivacyGuardRejectsPathsDeviceIdsAndCredentials)
{
    EXPECT_FALSE(is_safe_version_text("桌面版本: 0.1.0\n目录: C:\\Users\\cui\n时区: Asia/Shanghai"));
    EXPECT_FALSE(is_safe_version_text("桌面版本: 0.1.0\n目录: /home/cui\n时区: Asia/Shanghai"));
    EXPECT_FALSE(is_safe_version_text("桌面版本: 0.1.0\ndevice_id: abc\n时区: Asia/Shanghai"));
    EXPECT_FALSE(is_safe_version_text("桌面版本: 0.1.0\ntoken: abc\n时区: Asia/Shanghai"));
    EXPECT_FALSE(is_safe_version_text("桌面版本: 0.1.0\nsecret: abc\n时区: Asia/Shanghai"));
    EXPECT_FALSE(is_safe_version_text("桌面版本: 0.1.0\npassword: abc\n时区: Asia/Shanghai"));
    EXPECT_FALSE(is_safe_version_text("时区: Asia/Shanghai"));
}
