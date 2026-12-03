/**
 * @file deep_link_test.cpp
 * @brief falcon:// 深链参数提取回归（LINK-007 桌面入口）
 *
 * 验收实锤的坑：QUrlQuery::queryItemValue 默认 PrettyDecoded 只还原
 * 查询分隔符（%3D→=），thunder:// 内层 ':'/'/' 的百分号编码（%3A/%2F）
 * 原样残留，open_url 判 Invalid URL。falcon_deep_link_url 必须
 * FullyDecoded——编码形态与未编码形态解出同一链接。
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "utils/deep_link.hpp"

#include <gtest/gtest.h>

#include <QString>

using falcon::desktop::falcon_deep_link_url;

TEST(DeepLinkTest, DecodesPercentEncodedThunderLink)
{
    // 经典迅雷链接的百分号编码形态（':'→%3A '/'→%2F 尾部'='→%3D）
    EXPECT_EQ(falcon_deep_link_url(
                  QString("falcon://add?url=thunder%3A%2F%2FQUFodHRwOi8vMTI3LjA"
                          "uMC4xOjg4OTkvaW5uZXIuYmluWlo%3D")),
              QString("thunder://QUFodHRwOi8vMTI3LjAuMC4xOjg4OTkvaW5uZXIuYmlu"
                      "Wlo="));
}

TEST(DeepLinkTest, DecodesRawFormKeepingBase64Padding)
{
    // 未编码形态：QUrlQuery 在首个 '=' 处断键值，base64 尾部补位 '=' 完整
    // 保留——两种形态必须解出同一链接
    EXPECT_EQ(falcon_deep_link_url(
                  QString("falcon://add?url=thunder://QUFodHRwOi8vMTI3LjAuMC4x"
                          "Ojg4OTkvaW5uZXIuYmluWlo=")),
              QString("thunder://QUFodHRwOi8vMTI3LjAuMC4xOjg4OTkvaW5uZXIuYmlu"
                      "Wlo="));
}

TEST(DeepLinkTest, DecodesHttpLinkWithEncodedQuery)
{
    // 内层 http 链接带编码 query（签名参数），逐字符还原
    EXPECT_EQ(falcon_deep_link_url(
                  QString("falcon://add?url=http%3A%2F%2Fexample.com%2Fa%2Bb"
                          ".zip%3Fsig%3D%2Fenc%2Bed")),
              QString("http://example.com/a+b.zip?sig=/enc+ed"));
}

TEST(DeepLinkTest, MissingUrlParamYieldsEmpty)
{
    EXPECT_EQ(falcon_deep_link_url(QString("falcon://add")), QString());
    EXPECT_EQ(falcon_deep_link_url(QString("falcon://add?other=x")), QString());
}

TEST(DeepLinkTest, MalformedInputYieldsEmpty)
{
    EXPECT_EQ(falcon_deep_link_url(QString()), QString());
    EXPECT_EQ(falcon_deep_link_url(QString("plain text not a url")), QString());
}
