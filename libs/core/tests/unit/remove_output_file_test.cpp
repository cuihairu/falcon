// Tests for the shared output-removal helper used after failed commits.

#include <falcon/detail/remove_output_file.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

TEST(RemoveOutputFileTest, HandlesEmptyMissingDirectoryAndRegularFile) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        ("falcon-remove-output-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const auto file = dir / "output.bin";
    const auto missing = dir / "missing.bin";

    EXPECT_TRUE(falcon::detail::remove_output_file("").empty());
    EXPECT_TRUE(falcon::detail::remove_output_file(missing).empty());
    EXPECT_EQ(falcon::detail::remove_output_file(dir),
              "Output path is not a regular file");

    {
        std::ofstream out(file, std::ios::binary);
        out << "payload";
    }
    EXPECT_TRUE(falcon::detail::remove_output_file(file).empty());
    EXPECT_FALSE(fs::exists(file));

    std::error_code ec;
    fs::remove_all(dir, ec);
}

}  // namespace
