/**
 * @file completed_file_policy_test.cpp
 * @brief UI-UX-003 Qt-free completed-file naming and multi-suffix classification tests
 */

#include "services/completed_file_policy.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace falcon::desktop::completed_file_policy {
namespace {

TEST(CompletedFilePolicyTest, PathSegmentsHandleBothSeparators) {
    EXPECT_EQ(basename("C:\\Downloads\\iso\\mint.iso"), "mint.iso");
    EXPECT_EQ(basename("/mnt/nas/share/archive.tar.gz"), "archive.tar.gz");
    EXPECT_EQ(parent_name("C:\\Downloads\\iso\\mint.iso"), "iso");
    EXPECT_EQ(parent_name("/mnt/nas/share/archive.tar.gz"), "share");
    EXPECT_EQ(folder_of("/mnt/nas/share/archive.tar.gz"), "/mnt/nas/share");
    EXPECT_EQ(folder_of("mint.iso"), ".");
}

TEST(CompletedFilePolicyTest, DuplicateBasenamesDisambiguateWithParent) {
    const std::vector<std::string> paths{
        "/mnt/nas/alpha/dataset.zip",
        "/archive/beta/dataset.zip",
        "/home/Downloads/unique.tar.gz"};
    EXPECT_EQ(display_name(paths[0], paths), "alpha/dataset.zip");
    EXPECT_EQ(display_name(paths[1], paths), "beta/dataset.zip");
    EXPECT_EQ(display_name(paths[2], paths), "unique.tar.gz");
    EXPECT_EQ(display_name("/home/Downloads/solo.iso", {"/home/Downloads/solo.iso"}),
              "solo.iso");
}

TEST(CompletedFilePolicyTest, MultiSuffixArchiveAndDiskImageClassification) {
    EXPECT_EQ(kind_of("sources-2.4.tar.gz"), Kind::Archive);
    EXPECT_EQ(kind_of("backup.TAR.BZ2"), Kind::Archive);
    EXPECT_EQ(kind_of("data.tar.xz"), Kind::Archive);
    EXPECT_EQ(kind_of("data.tar.zst"), Kind::Archive);
    EXPECT_EQ(kind_of("split.zip.001"), Kind::Archive);
    EXPECT_EQ(kind_of("split.7z.001"), Kind::Archive);
    EXPECT_EQ(kind_of("dataset.zip"), Kind::Archive);
    EXPECT_TRUE(is_archive("dataset.zip"));
    EXPECT_FALSE(is_disk_image("dataset.zip"));

    EXPECT_EQ(kind_of("linuxmint-22.iso"), Kind::DiskImage);
    EXPECT_EQ(kind_of("disk.IMG"), Kind::DiskImage);
    EXPECT_TRUE(is_disk_image("linuxmint-22.iso"));
    EXPECT_EQ(kind_of("movie.mp4"), Kind::Video);
    EXPECT_EQ(kind_of("setup.exe"), Kind::Software);
    EXPECT_EQ(kind_of("model.weights"), Kind::Docs);
    EXPECT_STREQ(kind_label(Kind::Archive), "压缩包");
    EXPECT_STREQ(kind_label(Kind::DiskImage), "镜像");
}

} // namespace
} // namespace falcon::desktop::completed_file_policy
