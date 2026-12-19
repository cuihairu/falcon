#include <falcon/output_committer.hpp>
#include <falcon/detail/injection.hpp>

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
    EXPECT_TRUE(fs::exists(destination.string() + ".falcon.commit"));
    ASSERT_TRUE(falcon::OutputCommitter::complete(destination.string(), &error)) << error;
    EXPECT_FALSE(fs::exists(destination.string() + ".falcon.commit"));
}

TEST(OutputCommitterTest, DoesNotOverwriteDestinationChangedAfterIntent)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "result.bin";
    write(source, "complete payload");
    write(destination, "original destination");
    const auto source_size = fs::file_size(source);
    // libc++ reports file_clock::rep as __int128 on macOS; stream the same
    // std::int64_t that OutputCommitter writes/parses instead of the raw rep
    // (ambiguous operator<< there).
    const auto source_modified = static_cast<std::int64_t>(
        fs::last_write_time(source).time_since_epoch().count());
    const auto old_size = fs::file_size(destination);
    const auto old_modified = static_cast<std::int64_t>(
        fs::last_write_time(destination).time_since_epoch().count());
    {
        std::ofstream intent(destination.string() + ".falcon.commit", std::ios::binary);
        intent << source.string() << '\n' << destination.string() << '\n'
               << source_size << '\n' << source_modified << "\n1\n"
               << old_size << '\n' << old_modified << '\n';
    }
    write(destination, "user changed this file");

    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::recover(destination.string(), &error));
    EXPECT_EQ(read(source), "complete payload");
    EXPECT_EQ(read(destination), "user changed this file");
    EXPECT_TRUE(fs::exists(destination.string() + ".falcon.commit"));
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
    ASSERT_TRUE(falcon::OutputCommitter::complete(destination.string(), &error)) << error;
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
    EXPECT_FALSE(fs::is_regular_file(destination));
    EXPECT_TRUE(fs::exists(destination.string() + ".falcon.copy.tmp"));
}

TEST(OutputCommitterTest, RecoversRenameCompletedBeforeIntentCleanup)
{
    TempDir dir;
    const auto staged = dir.path / "result.bin.falcon.copy.tmp";
    const auto destination = dir.path / "result.bin";
    write(destination, "published payload"); // crash happened just after rename
    const auto size = fs::file_size(destination);
    const auto modified = static_cast<std::int64_t>(
        fs::last_write_time(destination).time_since_epoch().count());
    {
        std::ofstream intent(destination.string() + ".falcon.commit", std::ios::binary);
        intent << staged.string() << '\n' << destination.string() << '\n'
               << size << '\n' << modified << "\n0\n0\n0\n";
    }

    std::string error;
    ASSERT_TRUE(falcon::OutputCommitter::recover(destination.string(), &error)) << error;
    EXPECT_EQ(read(destination), "published payload");
    EXPECT_FALSE(fs::exists(destination.string() + ".falcon.commit"));
}

TEST(OutputCommitterTest, DoesNotTreatUnrelatedDestinationAsCommitted)
{
    TempDir dir;
    const auto staged = dir.path / "result.bin.falcon.copy.tmp";
    const auto destination = dir.path / "result.bin";
    write(destination, "unrelated old file");
    {
        std::ofstream intent(destination.string() + ".falcon.commit", std::ios::binary);
        intent << staged.string() << '\n' << destination.string() << '\n'
               << 12345 << '\n' << 987654321 << "\n0\n0\n0\n";
    }

    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::recover(destination.string(), &error));
    EXPECT_EQ(read(destination), "unrelated old file");
    EXPECT_TRUE(fs::exists(destination.string() + ".falcon.commit"));
}

TEST(OutputCommitterTest, DurableFlushFailureKeepsSourceAndPublishesNothing)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "result.bin";
    write(source, "payload");
    std::string error;
    falcon::detail::ScopedInjection inject(
        falcon::detail::InjectPoint::OutputCommitFlush);
    EXPECT_FALSE(falcon::OutputCommitter::commit(source.string(), destination.string(), &error));
    EXPECT_NE(error.find("disk-full"), std::string::npos);
    EXPECT_EQ(read(source), "payload");
    EXPECT_FALSE(fs::exists(destination));
}
