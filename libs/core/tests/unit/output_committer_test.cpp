#include <falcon/output_committer.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;

namespace {

class TempDir {
public:
    TempDir()
    {
        path = fs::temp_directory_path() /
               ("falcon_output_committer_" +
                std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(path);
    }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
    fs::path path;
};

void write(const fs::path& path, const std::string& content)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
}

std::string read(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace

TEST(OutputCommitterTest, WritesIntentThenAtomicallyPublishesAndCleansIntent)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "result.bin";
    write(source, "complete payload");

    std::string error;
    ASSERT_TRUE(falcon::OutputCommitter::commit(source.string(), destination.string(), &error))
        << error;
    EXPECT_FALSE(fs::exists(source));
    EXPECT_EQ(read(destination), "complete payload");
    EXPECT_FALSE(fs::exists(destination.string() + ".falcon.commit"));
}

TEST(OutputCommitterTest, FailedRenameKeepsIntentAndCanRecover)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "result.bin";
    fs::create_directory(destination); // blocks replacement on both platforms
    write(source, "complete payload");

    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::commit(source.string(), destination.string(), &error));
    EXPECT_TRUE(fs::exists(destination.string() + ".falcon.commit"));
    EXPECT_EQ(read(source), "complete payload");

    fs::remove(destination);
    ASSERT_TRUE(falcon::OutputCommitter::recover(destination.string(), &error)) << error;
    EXPECT_EQ(read(destination), "complete payload");
    EXPECT_FALSE(fs::exists(destination.string() + ".falcon.commit"));
}

TEST(OutputCommitterTest, CopiesCrossDirectorySourceBeforePublishing)
{
    TempDir dir;
    const auto other = dir.path / "other";
    fs::create_directory(other);
    const auto source = other / "result.tmp";
    const auto destination = dir.path / "result.bin";
    write(source, "payload");
    std::string error;
    ASSERT_TRUE(falcon::OutputCommitter::commit(source.string(), destination.string(), &error))
        << error;
    EXPECT_FALSE(fs::exists(source));
    EXPECT_EQ(read(destination), "payload");
    EXPECT_FALSE(fs::exists(destination.string() + ".falcon.copy.tmp"));
}

TEST(OutputCommitterTest, FailedCrossDirectoryPublishKeepsOriginalSource)
{
    TempDir dir;
    const auto other = dir.path / "other";
    fs::create_directory(other);
    const auto source = other / "result.tmp";
    const auto destination = dir.path / "result.bin";
    fs::create_directory(destination);
    write(source, "payload");

    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::commit(source.string(), destination.string(), &error));
    EXPECT_EQ(read(source), "payload");
    EXPECT_TRUE(fs::exists(destination.string() + ".falcon.copy.tmp"));
    EXPECT_TRUE(fs::exists(destination.string() + ".falcon.commit"));
    EXPECT_FALSE(fs::is_regular_file(destination));
}
