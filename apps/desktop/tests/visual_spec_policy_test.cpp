/**
 * @file visual_spec_policy_test.cpp
 * @brief UI-UX-006 Qt-free visual spec policy tests
 */
#include <services/visual_spec_policy.hpp>

#include <gtest/gtest.h>

using namespace falcon::desktop::visual_spec_policy;

TEST(VisualSpecPolicyTest, ContrastRatioMatchesWcagReferenceValues)
{
    EXPECT_NEAR(contrast_ratio(Rgb{0, 0, 0}, Rgb{255, 255, 255}), 21.0, 1e-6);
    EXPECT_NEAR(contrast_ratio(Rgb{255, 255, 255}, Rgb{255, 255, 255}), 1.0, 1e-6);
    EXPECT_NEAR(contrast_ratio(Rgb{119, 119, 119}, Rgb{255, 255, 255}), 4.48, 0.02);
}

TEST(VisualSpecPolicyTest, AuditRejectsLowContrastAndReportsPairName)
{
    const std::vector<ContrastPair> good{
        {"text/card", Rgb{30, 30, 30}, Rgb{250, 250, 250}, min_text_contrast()}};
    EXPECT_TRUE(audit_contrast(good));

    std::vector<std::string> failures;
    const std::vector<ContrastPair> bad{
        {"muted/card", Rgb{170, 170, 170}, Rgb{255, 255, 255}, min_text_contrast()}};
    EXPECT_FALSE(audit_contrast(bad, &failures));
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_EQ(failures[0], "muted/card");
}

TEST(VisualSpecPolicyTest, ShippedScaleAndHitAreaContract)
{
    EXPECT_EQ(min_interactive_height(), 32);
    EXPECT_DOUBLE_EQ(min_text_contrast(), 4.5);
    EXPECT_DOUBLE_EQ(min_ui_contrast(), 3.0);
    EXPECT_TRUE(validate_typography());
    EXPECT_EQ(audit_scale_percents(), (std::vector<int>{100, 125, 150, 200}));

    TypographySpec too_small = shipped_typography();
    too_small.caption = 10;
    EXPECT_FALSE(validate_typography(too_small));
}
