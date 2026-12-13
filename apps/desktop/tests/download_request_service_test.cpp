#include "services/download_request_service.hpp"

#include <gtest/gtest.h>

namespace falcon::desktop {

TEST(DownloadRequestServiceTest, AppliesDefaultsAndLeavesSeedPolicyUnspecified) {
    DownloadRequestDefaults defaults;
    defaults.max_connections = 8;
    defaults.output_directory = "C:/Downloads";
    defaults.speed_limit = 2 * 1024 * 1024;
    defaults.timeout_seconds = 45;
    defaults.max_retries = 6;

    const auto options = DownloadRequestService::build_options(defaults);

    EXPECT_EQ(options.max_connections, 8u);
    EXPECT_EQ(options.output_directory, "C:/Downloads");
    EXPECT_EQ(options.speed_limit, 2u * 1024u * 1024u);
    EXPECT_EQ(options.timeout_seconds, 45u);
    EXPECT_EQ(options.max_retries, 6u);
    EXPECT_EQ(options.seed_ratio, -1.0);
    EXPECT_FALSE(options.auto_file_renaming);
}

TEST(DownloadRequestServiceTest, RedownloadOverrideUsesDirectoryAndSafeRename) {
    DownloadRequestDefaults defaults;
    defaults.output_directory = "C:/Downloads";

    const auto options = DownloadRequestService::build_options(
        defaults, QStringLiteral("D:/Archive"), true);

    EXPECT_EQ(options.output_directory, "D:/Archive");
    EXPECT_TRUE(options.auto_file_renaming);
}

TEST(DownloadRequestServiceTest, EmptyOverrideKeepsConfiguredDirectory) {
    DownloadRequestDefaults defaults;
    defaults.output_directory = "C:/Downloads";

    const auto options = DownloadRequestService::build_options(defaults, {}, true);

    EXPECT_EQ(options.output_directory, "C:/Downloads");
    EXPECT_TRUE(options.auto_file_renaming);
}

} // namespace falcon::desktop
