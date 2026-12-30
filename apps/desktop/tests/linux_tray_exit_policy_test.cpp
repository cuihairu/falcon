/**
 * @file linux_tray_exit_policy_test.cpp
 * @brief UI-UX-009 Qt-free Linux no-tray exit confirmation policy tests
 */
#include <services/linux_tray_exit_policy.hpp>

#include <gtest/gtest.h>
#include <string>

using namespace falcon::desktop::linux_tray_exit_policy;

TEST(LinuxTrayExitPolicyTest, PromptOnlyWhenCloseToTrayConfiguredWithoutTray)
{
    EXPECT_FALSE(prompt_required(false, false));
    EXPECT_FALSE(prompt_required(true, false));
    EXPECT_FALSE(prompt_required(true, true));
    EXPECT_TRUE(prompt_required(false, true));
}

TEST(LinuxTrayExitPolicyTest, PromptMatchesPrototypeThreeChoicesAndHonestNotice)
{
    const auto prompt = make_prompt();
    EXPECT_EQ(prompt.title, "退出 Falcon？");
    EXPECT_EQ(prompt.cancel_label, "取消");
    EXPECT_EQ(prompt.minimize_label, "最小化");
    EXPECT_EQ(prompt.exit_label, "退出");
    EXPECT_NE(prompt.cancel_label, prompt.minimize_label);
    EXPECT_NE(prompt.minimize_label, prompt.exit_label);
    EXPECT_NE(prompt.cancel_label, prompt.exit_label);
    EXPECT_NE(prompt.body.find("系统托盘"), std::string::npos);
    EXPECT_NE(prompt.body.find("最小化"), std::string::npos);
    EXPECT_NE(prompt.body.find("停止本次传输"), std::string::npos);

    // 原型中的「模拟传输」不能直接带入生产文案
    EXPECT_EQ(prompt.body.find("模拟"), std::string::npos);
    EXPECT_NE(fallback_notice().find("关闭时会询问是否退出"), std::string::npos);
}

TEST(LinuxTrayExitPolicyTest, ButtonIndexMapsToUnambiguousChoice)
{
    EXPECT_EQ(choice_from_button(0), Choice::Cancel);
    EXPECT_EQ(choice_from_button(1), Choice::Minimize);
    EXPECT_EQ(choice_from_button(2), Choice::Exit);
    EXPECT_EQ(choice_from_button(-1), Choice::Cancel);
    EXPECT_EQ(choice_from_button(99), Choice::Cancel);
}
