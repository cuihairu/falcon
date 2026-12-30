/**
 * @file mcp_template_policy_test.cpp
 * @brief UI-UX-004 Qt-free MCP template badge and copy guard tests
 */
#include <services/mcp_template_policy.hpp>

#include <gtest/gtest.h>

using namespace falcon::desktop::mcp_template_policy;

TEST(McpTemplatePolicyTest, DetectsPlaceholdersAndLabelsTemplate)
{
    const std::string config =
        "{\n    \"args\": [\"--secret\", \"<你的 RPC 密钥>\"]\n}";
    EXPECT_TRUE(has_placeholder(config));
    EXPECT_NE(template_notice(true).find("模板"), std::string::npos);
    EXPECT_EQ(template_notice(false), "配置预览");
    EXPECT_FALSE(has_placeholder("{\n    \"url\": \"http://127.0.0.1:6800/mcp\"\n}"));
}

TEST(McpTemplatePolicyTest, CopyGuardRejectsLineNumbersAndRealSecrets)
{
    EXPECT_TRUE(copy_is_clean("{\n    \"secret\": \"<你的 RPC 密钥>\"\n}", "real-secret"));
    EXPECT_FALSE(copy_is_clean("1| {\n2| \"secret\": \"<你的 RPC 密钥>\"", "real-secret"));
    EXPECT_FALSE(copy_is_clean("{\n    \"secret\": \"real-secret\"\n}", "real-secret"));
    EXPECT_TRUE(copy_is_clean("", ""));
}
