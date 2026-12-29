// MED-005: in-memory + disk cache index; crash/restart never exposes half-written chunks.
#include <falcon/media/chunk_verifier.hpp>
#include <falcon/media/indexed_byte_cache.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

using namespace falcon::media;

class TempCacheDir {
public:
    TempCacheDir()
        : path_(fs::temp_directory_path() /
                ("falcon_med005_" + std::to_string(
                    std::chrono::steady_clock::now().time_since_epoch().count()) +
                 "_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)))) {
        fs::create_directories(path_);
    }
    ~TempCacheDir() { std::error_code ec; fs::remove_all(path_, ec); }
    const std::string& str() const { return path_.string(); }
    fs::path path() const { return path_; }

private:
    fs::path path_;
};

constexpr const char* kShaAbcd = "88d4266fd4e6338d13b845fcf289579d209c897823b9217da3e161936f031589";

CacheChunkKey make_key(const std::string& content = "lesson-1",
                       ContentVersion version = 2,
                       ChunkIndex index = 0) {
    return {content, version, index};
}

void write_file(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << bytes;
}

TEST(IndexedByteCacheTest, StagingNotVisibleUntilCommit) {
    TempCacheDir dir;
    const auto key = make_key();
    IndexedByteCache cache(dir.str());
    ASSERT_TRUE(cache.recover());
    write_file(cache.staging_path(key), "abcd");

    EXPECT_FALSE(cache.has_verified_chunk(key, kShaAbcd));
    EXPECT_TRUE(fs::exists(cache.staging_path(key)));
    EXPECT_TRUE(cache.commit_verified_chunk(key, 4, kShaAbcd));
    EXPECT_FALSE(fs::exists(cache.staging_path(key)));
    EXPECT_TRUE(cache.has_verified_chunk(key, kShaAbcd));
    EXPECT_EQ(cache.verified_count(), 1u);
}

TEST(IndexedByteCacheTest, BadStagingDigestIsRejectedAndRemoved) {
    TempCacheDir dir;
    const auto key = make_key();
    IndexedByteCache cache(dir.str());
    ASSERT_TRUE(cache.recover());
    write_file(cache.staging_path(key), "abce");

    EXPECT_FALSE(cache.commit_verified_chunk(key, 4, kShaAbcd));
    EXPECT_FALSE(fs::exists(cache.staging_path(key)));
    EXPECT_FALSE(cache.has_verified_chunk(key, kShaAbcd));
    EXPECT_EQ(cache.verified_count(), 0u);
}

TEST(IndexedByteCacheTest, StoreVerifiedChunkRequiresRealFile) {
    TempCacheDir dir;
    const auto key = make_key();
    IndexedByteCache cache(dir.str());
    ASSERT_TRUE(cache.recover());
    CacheChunkRecord record{key, 4, kShaAbcd, false};
    EXPECT_FALSE(cache.store_verified_chunk(record));

    write_file(cache.staging_path(key), "abcd");
    EXPECT_TRUE(cache.store_verified_chunk(record));
    EXPECT_TRUE(cache.has_verified_chunk(key, kShaAbcd));
}

TEST(IndexedByteCacheTest, PinAndUnpinSurviveRecovery) {
    TempCacheDir dir;
    const auto key = make_key();
    {
        IndexedByteCache cache(dir.str());
        ASSERT_TRUE(cache.recover());
        write_file(cache.staging_path(key), "abcd");
        ASSERT_TRUE(cache.commit_verified_chunk(key, 4, kShaAbcd));
        ASSERT_TRUE(cache.pin_chunk(key));
        EXPECT_TRUE(cache.is_pinned(key));
    }
    IndexedByteCache reopened(dir.str());
    ASSERT_TRUE(reopened.recover());
    EXPECT_TRUE(reopened.has_verified_chunk(key, kShaAbcd));
    EXPECT_TRUE(reopened.is_pinned(key));
    EXPECT_TRUE(reopened.unpin_chunk(key));
    EXPECT_FALSE(reopened.is_pinned(key));

    IndexedByteCache third(dir.str());
    ASSERT_TRUE(third.recover());
    EXPECT_FALSE(third.is_pinned(key));
    EXPECT_TRUE(third.has_verified_chunk(key, kShaAbcd));
}

TEST(IndexedByteCacheTest, TornJournalTailIsTruncatedOnRecovery) {
    TempCacheDir dir;
    const auto key = make_key();
    {
        IndexedByteCache cache(dir.str());
        ASSERT_TRUE(cache.recover());
        write_file(cache.staging_path(key), "abcd");
        ASSERT_TRUE(cache.commit_verified_chunk(key, 4, kShaAbcd));
    }
    {
        std::ofstream out(dir.path() / "cache-index.journal",
                          std::ios::binary | std::ios::app);
        out << "V|74657374|9|0|4|" << kShaAbcd << "|deadbeef"; // no trailing newline
    }
    IndexedByteCache reopened(dir.str());
    ASSERT_TRUE(reopened.recover());
    EXPECT_GT(reopened.truncated_tail_bytes(), 0u);
    EXPECT_EQ(reopened.rejected_records(), 0u);
    EXPECT_EQ(reopened.verified_count(), 1u);
    EXPECT_TRUE(reopened.has_verified_chunk(key, kShaAbcd));
}

TEST(IndexedByteCacheTest, ShortOrCorruptedChunkFileNotExposedOnRecovery) {
    TempCacheDir dir;
    const auto key = make_key();
    {
        IndexedByteCache cache(dir.str());
        ASSERT_TRUE(cache.recover());
        write_file(cache.staging_path(key), "abcd");
        ASSERT_TRUE(cache.commit_verified_chunk(key, 4, kShaAbcd));
    }
    write_file(dir.path() / "6c6573736f6e2d31_2_0.chunk", "ab"); // truncated file
    IndexedByteCache reopened(dir.str());
    ASSERT_TRUE(reopened.recover());
    EXPECT_EQ(reopened.verified_count(), 0u);
    EXPECT_FALSE(reopened.has_verified_chunk(key, kShaAbcd));
}

TEST(IndexedByteCacheTest, CorruptedJournalLineRejected) {
    TempCacheDir dir;
    const auto key = make_key();
    {
        IndexedByteCache cache(dir.str());
        ASSERT_TRUE(cache.recover());
        write_file(cache.staging_path(key), "abcd");
        ASSERT_TRUE(cache.commit_verified_chunk(key, 4, kShaAbcd));
    }
    {
        std::ofstream out(dir.path() / "cache-index.journal",
                          std::ios::binary | std::ios::app);
        out << "V|74657374|9|0|4|" << kShaAbcd << "|badchecksum\n";
    }
    IndexedByteCache reopened(dir.str());
    ASSERT_TRUE(reopened.recover());
    EXPECT_EQ(reopened.rejected_records(), 1u);
    EXPECT_EQ(reopened.verified_count(), 1u);
    EXPECT_TRUE(reopened.has_verified_chunk(key, kShaAbcd));
}

TEST(IndexedByteCacheTest, AbortWriteRemovesStagingAndMultipleChunksStayIsolated) {
    TempCacheDir dir;
    const auto k0 = make_key("lesson-1", 2, 0);
    const auto k1 = make_key("lesson-1", 2, 1);
    const auto k2 = make_key("lesson-2", 1, 0);
    IndexedByteCache cache(dir.str());
    ASSERT_TRUE(cache.recover());

    write_file(cache.staging_path(k0), "abcd");
    EXPECT_TRUE(cache.abort_write(k0));
    EXPECT_FALSE(fs::exists(cache.staging_path(k0)));
    EXPECT_FALSE(cache.has_verified_chunk(k0, kShaAbcd));

    write_file(cache.staging_path(k0), "abcd");
    ASSERT_TRUE(cache.commit_verified_chunk(k0, 4, kShaAbcd));
    write_file(cache.staging_path(k1), "abcd");
    ASSERT_TRUE(cache.commit_verified_chunk(k1, 4, kShaAbcd));
    write_file(cache.staging_path(k2), "abcd");
    ASSERT_TRUE(cache.commit_verified_chunk(k2, 4, kShaAbcd));
    ASSERT_TRUE(cache.pin_chunk(k1));

    IndexedByteCache reopened(dir.str());
    ASSERT_TRUE(reopened.recover());
    EXPECT_EQ(reopened.verified_count(), 3u);
    EXPECT_TRUE(reopened.has_verified_chunk(k0, kShaAbcd));
    EXPECT_TRUE(reopened.has_verified_chunk(k1, kShaAbcd));
    EXPECT_TRUE(reopened.has_verified_chunk(k2, kShaAbcd));
    EXPECT_TRUE(reopened.is_pinned(k1));
    EXPECT_FALSE(reopened.is_pinned(k0));
    EXPECT_FALSE(reopened.has_verified_chunk(make_key("lesson-2", 2, 0), kShaAbcd));
}

} // namespace
