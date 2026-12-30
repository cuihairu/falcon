#include <falcon/positioned_output.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace falcon {
namespace {

class PositionedOutputTest : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = std::filesystem::temp_directory_path() /
            ("falcon-positioned-output-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()) + ".tmp");
        std::ofstream seed(path_, std::ios::binary | std::ios::trunc);
        seed << "..............";
    }

    void TearDown() override {
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }

    std::filesystem::path path_;
};

TEST_F(PositionedOutputTest, MergesOutOfOrderOverlappingAndRepeatedWrites) {
    {
        PositionedOutput output(path_);
        EXPECT_EQ(output.written_bytes(), 0U); // Existing/preallocated bytes are not progress.

        output.write_at(4, "EFGH", 4);
        EXPECT_EQ(output.written_bytes(), 4U);
        output.write_at(0, "ABCD", 4);
        EXPECT_EQ(output.written_bytes(), 8U);
        output.write_at(2, "xy", 2);
        EXPECT_EQ(output.written_bytes(), 8U);
        output.write_at(4, "EFGH", 4);
        EXPECT_EQ(output.written_bytes(), 8U);
        output.write_at(6, "GHIJ", 4);
        EXPECT_EQ(output.written_bytes(), 10U);
    }

    std::ifstream input(path_, std::ios::binary);
    const std::string contents((std::istreambuf_iterator<char>(input)), {});
    EXPECT_EQ(contents.substr(0, 10), "ABxyEFGHIJ");
}

TEST_F(PositionedOutputTest, RejectsInvalidRangesWithoutChangingProgress) {
    PositionedOutput output(path_);
    EXPECT_THROW(output.write_at(std::numeric_limits<std::uint64_t>::max(), "x", 1),
                 std::overflow_error);
    EXPECT_THROW(output.write_at(0, nullptr, 1), std::invalid_argument);
    EXPECT_EQ(output.written_bytes(), 0U);
}

TEST_F(PositionedOutputTest, VectorOverloadWritesBytesAtOffset) {
    {
        PositionedOutput output(path_);
        const std::vector<std::uint8_t> bytes = {'W', 'X', 'Y', 'Z'};
        output.write_at(2, bytes);
        EXPECT_EQ(output.written_bytes(), 4U);
    }

    std::ifstream input(path_, std::ios::binary);
    const std::string contents((std::istreambuf_iterator<char>(input)), {});
    EXPECT_EQ(contents.substr(0, 6), "..WXYZ");
}

} // namespace
} // namespace falcon
