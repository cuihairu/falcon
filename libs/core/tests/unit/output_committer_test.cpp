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

TEST(OutputCommitterTest, RejectsEmptyPathsAndMissingOrNonRegularSource)
{
    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::commit("", "dest.bin", &error));
    EXPECT_EQ(error, "Output commit paths must not be empty");
    EXPECT_FALSE(falcon::OutputCommitter::commit("source.tmp", "", &error));
    EXPECT_EQ(error, "Output commit paths must not be empty");
    EXPECT_FALSE(falcon::OutputCommitter::commit("missing.tmp", "dest.bin", &error));
    EXPECT_EQ(error, "Output commit source is missing or not a regular file");

    TempDir dir;
    EXPECT_FALSE(falcon::OutputCommitter::commit(dir.path.string(), "dest.bin", &error));
    EXPECT_EQ(error, "Output commit source is missing or not a regular file");
}

TEST(OutputCommitterTest, CrossDirectoryCopyFailureLeavesOriginalIntact)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "missing_dir" / "result.bin";
    write(source, "payload");
    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::commit(source.string(), destination.string(), &error));
    EXPECT_NE(error.find("Cannot stage output"), std::string::npos);
    EXPECT_EQ(read(source), "payload");
}

TEST(OutputCommitterTest, CommitFailsWhenIntentPathIsOccupiedByDirectory)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "result.bin";
    write(source, "payload");
    fs::create_directory(destination.string() + ".falcon.commit");
    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::commit(source.string(), destination.string(), &error));
    EXPECT_NE(error.find("Atomic output rename failed"), std::string::npos);
    EXPECT_EQ(read(source), "payload");
}

TEST(OutputCommitterTest, RecoverRejectsMissingMalformedAndConflictingIntents)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "result.bin";
    const auto intent = fs::path(destination.string() + ".falcon.commit");
    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::recover(destination.string(), &error));
    EXPECT_EQ(error, "No pending output commit intent");

    write(source, "payload");
    write(destination, "existing");
    const auto source_size = fs::file_size(source);
    const auto source_modified = static_cast<std::int64_t>(
        fs::last_write_time(source).time_since_epoch().count());

    // Extra trailing line makes the intent invalid.
    write(intent, source.string() + "\n" + destination.string() + "\n" +
                  std::to_string(source_size) + "\n" +
                  std::to_string(source_modified) + "\n0\n0\n0\nextra\n");
    EXPECT_FALSE(falcon::OutputCommitter::recover(destination.string(), &error));
    EXPECT_EQ(error, "Invalid output commit intent");

    // A directory cannot be a pending commit source.
    const auto source_dir = dir.path / "source_dir";
    fs::create_directory(source_dir);
    write(intent, source_dir.string() + "\n" + destination.string() + "\n0\n0\n0\n0\n0\n");
    EXPECT_FALSE(falcon::OutputCommitter::recover(destination.string(), &error));
    EXPECT_EQ(error, "Pending output commit source is not a regular file");

    // Source changed after the intent was written.
    write(intent, source.string() + "\n" + destination.string() + "\n" +
                  std::to_string(source_size + 100) + "\n" +
                  std::to_string(source_modified) + "\n1\n0\n0\n");
    EXPECT_FALSE(falcon::OutputCommitter::recover(destination.string(), &error));
    EXPECT_EQ(error, "Pending output commit source changed after intent was written");

    // Destination appeared after an intent that expected no destination.
    write(intent, source.string() + "\n" + destination.string() + "\n" +
                  std::to_string(source_size) + "\n" +
                  std::to_string(source_modified) + "\n0\n0\n0\n");
    EXPECT_FALSE(falcon::OutputCommitter::recover(destination.string(), &error));
    EXPECT_EQ(error, "Destination changed after output commit intent was written");

    // Neither staged source nor destination exists anymore.
    fs::remove(source);
    fs::remove(destination);
    EXPECT_FALSE(falcon::OutputCommitter::recover(destination.string(), &error));
    EXPECT_EQ(error, "Pending output commit source and destination are both unavailable");
}

TEST(OutputCommitterTest, CompleteRejectsNonEmptyIntentDirectory)
{
    TempDir dir;
    const auto destination = dir.path / "result.bin";
    const auto intent = fs::path(destination.string() + ".falcon.commit");
    fs::create_directory(intent);
    write(intent / "child", "data");
    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::complete(destination.string(), &error));
    EXPECT_FALSE(error.empty());
}

TEST(OutputCommitterTest, CommitFailsWhenSourceCannotBeOpenedForDurableFlush)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "result.bin";
    write(source, "read-only payload");
#ifdef _WIN32
    fs::permissions(source, fs::perms::owner_read, fs::perm_options::replace);
#else
    // POSIX durable flush opens the intent with O_RDONLY, so deny all bits
    // instead of leaving owner_read intact.
    fs::permissions(source, fs::perms::none, fs::perm_options::replace);
#endif

    // Elevated accounts (for example root in a Linux CI container) bypass
    // permission checks; skip instead of asserting a denial that cannot occur.
    {
        std::ifstream probe(source, std::ios::binary);
        if (probe.good()) {
            fs::permissions(source,
                            fs::perms::owner_read | fs::perms::owner_write,
                            fs::perm_options::replace);
            GTEST_SKIP() << "Current user bypasses source permission denial";
        }
    }

    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::commit(source.string(),
                                                 destination.string(), &error));
    EXPECT_NE(error.find("Cannot open commit intent for durable flush"),
              std::string::npos);
    if (fs::exists(source)) {
        fs::permissions(source, fs::perms::owner_read | fs::perms::owner_write,
                        fs::perm_options::replace);
    }
}

TEST(OutputCommitterTest, CommitFailsWhenIntentTempPathIsOccupied)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "result.bin";
    write(source, "payload");
    const auto intent_tmp = fs::path(destination.string() + ".falcon.commit.tmp");
    fs::create_directory(intent_tmp);
    write(intent_tmp / "child", "occupied");

    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::commit(source.string(),
                                                 destination.string(), &error));
    EXPECT_NE(error.find("Cannot create output commit intent"), std::string::npos);
}

#if defined(__linux__)
TEST(OutputCommitterTest, CommitFailsWhenIntentWriteCannotBeFlushed)
{
    TempDir dir;
    const auto source = dir.path / "result.tmp";
    const auto destination = dir.path / "result.bin";
    write(source, "payload");
    std::error_code ec;
    std::filesystem::create_symlink("/dev/full",
                                    destination.string() + ".falcon.commit.tmp", ec);
    ASSERT_FALSE(ec) << ec.message();

    std::string error;
    EXPECT_FALSE(falcon::OutputCommitter::commit(source.string(),
                                                 destination.string(), &error));
    EXPECT_NE(error.find("Cannot write output commit intent"), std::string::npos);
}
#endif
