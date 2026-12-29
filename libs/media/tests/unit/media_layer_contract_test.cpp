// MED-001: five separated media layers (Stream / Cache / Content / Playback / Swarm).
#include <falcon/media/byte_source.hpp>
#include <falcon/media/cache_store.hpp>
#include <falcon/media/content_manifest.hpp>
#include <falcon/media/playback_policy.hpp>
#include <falcon/media/swarm_source.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using namespace falcon::media;

ContentManifest make_manifest(std::uint64_t now = 1000) {
    ContentManifest m;
    m.issuer = "issuer-a";
    m.content_id = "lesson-001";
    m.version = 7;
    m.total_size = 300;
    m.expires_at_epoch = now + 600;
    m.chunks = {
        {0, 0, 100, std::string(64, 'a')},
        {1, 100, 100, std::string(64, 'b')},
        {2, 200, 100, std::string(64, 'c')},
    };
    return m;
}

class MemoryCacheStore final : public IByteCacheStore {
public:
    bool has_verified_chunk(const CacheChunkKey& key,
                            const std::string& expected_sha256) const override {
        const auto it = records_.find(key.content_id + ":" + std::to_string(key.version) +
                                      ":" + std::to_string(key.chunk_index));
        return it != records_.end() && it->second.sha256 == expected_sha256;
    }
    bool store_verified_chunk(const CacheChunkRecord& record) override {
        records_[record.key.content_id + ":" + std::to_string(record.key.version) +
                 ":" + std::to_string(record.key.chunk_index)] = record;
        return true;
    }
    bool pin_chunk(const CacheChunkKey& key) override {
        for (auto& entry : records_) {
            if (same_cache_key(entry.second.key, key)) {
                entry.second.pinned = true;
                return true;
            }
        }
        return false;
    }
    bool unpin_chunk(const CacheChunkKey& key) override {
        for (auto& entry : records_) {
            if (same_cache_key(entry.second.key, key)) {
                entry.second.pinned = false;
                return true;
            }
        }
        return false;
    }

private:
    std::map<std::string, CacheChunkRecord> records_;
};

class FixedByteSource final : public IByteSource {
public:
    bool supports_random_access() const override { return true; }
    void cancel_pending_reads(std::uint64_t generation) override { last_cancelled_ = generation; }
    ByteReadResult read_at(const ByteReadRequest& request,
                           void* destination,
                           std::size_t capacity) override {
        ByteReadResult result;
        if (!is_valid_read_request(request, destination, capacity)) {
            result.status = ByteReadStatus::Unavailable;
            return result;
        }
        if (request.expected_version != 7) {
            result.status = ByteReadStatus::VersionChanged;
            result.observed_version = 8;
            return result;
        }
        if (request.offset >= payload_.size()) {
            result.status = ByteReadStatus::Eof;
            return result;
        }
        const auto available = payload_.size() - request.offset;
        const auto count = static_cast<std::size_t>(
            std::min<std::uint64_t>(request.max_bytes, available));
        std::memcpy(destination, payload_.data() + request.offset, count);
        result.status = count < request.max_bytes ? ByteReadStatus::ShortRead
                                                  : ByteReadStatus::Ok;
        result.bytes_read = count;
        result.observed_version = 7;
        return result;
    }
    std::uint64_t last_cancelled() const { return last_cancelled_; }

private:
    std::string payload_ = "0123456789";
    std::uint64_t last_cancelled_ = 0;
};

TEST(MediaLayerContractTest, ValidManifestAndOffsetLookup) {
    const auto manifest = make_manifest();
    EXPECT_TRUE(validate_content_manifest(manifest, 1000).ok());
    EXPECT_EQ(find_chunk_for_offset(manifest, 0), 0);
    EXPECT_EQ(find_chunk_for_offset(manifest, 99), 0);
    EXPECT_EQ(find_chunk_for_offset(manifest, 100), 1);
    EXPECT_EQ(find_chunk_for_offset(manifest, 299), 2);
    EXPECT_EQ(find_chunk_for_offset(manifest, 300), -1);
}

TEST(MediaLayerContractTest, RejectsMalformedManifests) {
    const std::uint64_t now = 1000;
    {
        auto m = make_manifest(now);
        m.issuer.clear();
        EXPECT_EQ(validate_content_manifest(m, now).error, ManifestError::MissingIdentity);
    }
    {
        auto m = make_manifest(now);
        m.total_size = 0;
        EXPECT_EQ(validate_content_manifest(m, now).error, ManifestError::InvalidTotalSize);
    }
    {
        auto m = make_manifest(now);
        m.expires_at_epoch = now;
        EXPECT_EQ(validate_content_manifest(m, now).error, ManifestError::ExpiredVersion);
    }
    {
        auto m = make_manifest(now);
        m.chunks.clear();
        EXPECT_EQ(validate_content_manifest(m, now).error, ManifestError::EmptyChunks);
    }
    {
        auto m = make_manifest(now);
        m.chunks[1].offset = 105; // gap then shorter tail
        EXPECT_EQ(validate_content_manifest(m, now).error, ManifestError::Gap);
    }
    {
        auto m = make_manifest(now);
        m.chunks[1].offset = 95; // overlap
        EXPECT_EQ(validate_content_manifest(m, now).error, ManifestError::Overlap);
    }
    {
        auto m = make_manifest(now);
        m.chunks[2].length = 150; // exceeds total_size
        EXPECT_EQ(validate_content_manifest(m, now).error, ManifestError::OutOfBounds);
    }
    {
        auto m = make_manifest(now);
        m.chunks[2].index = 1;
        EXPECT_EQ(validate_content_manifest(m, now).error, ManifestError::DuplicateIndex);
    }
    {
        auto m = make_manifest(now);
        m.chunks[0].sha256.clear();
        EXPECT_EQ(validate_content_manifest(m, now).error, ManifestError::EmptyDigest);
    }
}

TEST(MediaLayerContractTest, StreamLayerRequestSemantics) {
    FixedByteSource source;
    EXPECT_TRUE(source.supports_random_access());
    char buffer[16] = {};
    ByteReadRequest request{3, 4, 50, 1, 7};
    EXPECT_TRUE(is_valid_read_request(request, buffer, sizeof(buffer)));

    const auto ok = source.read_at(request, buffer, sizeof(buffer));
    EXPECT_EQ(ok.status, ByteReadStatus::Ok);
    EXPECT_EQ(ok.bytes_read, 4u);
    EXPECT_EQ(std::string(buffer, 4), "3456");

    ByteReadRequest short_request{8, 8, 50, 1, 7};
    const auto short_read = source.read_at(short_request, buffer, sizeof(buffer));
    EXPECT_EQ(short_read.status, ByteReadStatus::ShortRead);
    EXPECT_EQ(short_read.bytes_read, 2u);

    ByteReadRequest eof_request{10, 2, 50, 1, 7};
    EXPECT_EQ(source.read_at(eof_request, buffer, sizeof(buffer)).status, ByteReadStatus::Eof);

    ByteReadRequest stale_version{0, 2, 50, 1, 6};
    const auto changed = source.read_at(stale_version, buffer, sizeof(buffer));
    EXPECT_EQ(changed.status, ByteReadStatus::VersionChanged);
    EXPECT_EQ(changed.observed_version, 8u);

    ByteReadRequest invalid{0, 32, 50, 1, 7};
    EXPECT_FALSE(is_valid_read_request(invalid, buffer, sizeof(buffer)));
    EXPECT_FALSE(is_valid_read_request(request, nullptr, 0));

    source.cancel_pending_reads(42);
    EXPECT_EQ(source.last_cancelled(), 42u);
}

TEST(MediaLayerContractTest, CacheLayerStoresOnlyKeyedVerifiedChunks) {
    MemoryCacheStore cache;
    const auto manifest = make_manifest();
    const auto& chunk = manifest.chunks[0];
    const CacheChunkKey key{manifest.content_id, manifest.version, chunk.index};
    EXPECT_FALSE(cache.has_verified_chunk(key, chunk.sha256));
    EXPECT_FALSE(cache.pin_chunk(key));

    CacheChunkRecord record{key, chunk.length, chunk.sha256, false};
    ASSERT_TRUE(cache.store_verified_chunk(record));
    EXPECT_TRUE(cache.has_verified_chunk(key, chunk.sha256));
    EXPECT_FALSE(cache.has_verified_chunk(key, std::string(64, 'z')));
    EXPECT_TRUE(cache.pin_chunk(key));

    const CacheChunkKey other{manifest.content_id, manifest.version + 1, chunk.index};
    EXPECT_FALSE(same_cache_key(key, other));
    EXPECT_FALSE(cache.has_verified_chunk(other, chunk.sha256));
    EXPECT_TRUE(cache.unpin_chunk(key));
}

TEST(MediaLayerContractTest, PlaybackPriorityAndSourceArbitration) {
    const auto manifest = make_manifest();
    EXPECT_EQ(priority_for_offset(manifest, 50, 50, 100), PlaybackPriority::CurrentHole);
    EXPECT_EQ(priority_for_offset(manifest, 150, 50, 100), PlaybackPriority::Lookahead);
    EXPECT_EQ(priority_for_offset(manifest, 290, 50, 100), PlaybackPriority::Prefetch);

    PlaybackBudget budget;
    budget.now_epoch = 1000;
    budget.deadline_ms = 80;
    budget.lookahead_bytes = 100;
    budget.allow_origin = true;
    budget.allow_swarm = true;

    ChunkAvailability availability;
    EXPECT_EQ(select_chunk_source(manifest, budget, 110, availability).source,
              ChunkSourceKind::Origin);

    availability.cache_verified = true;
    EXPECT_EQ(select_chunk_source(manifest, budget, 110, availability).source,
              ChunkSourceKind::Cache);

    availability.cache_verified = false;
    availability.swarm_verified_and_authorized = true;
    budget.allow_origin = false;
    EXPECT_EQ(select_chunk_source(manifest, budget, 110, availability).source,
              ChunkSourceKind::Swarm);

    budget.allow_swarm = false;
    const auto denied = select_chunk_source(manifest, budget, 110, availability);
    EXPECT_EQ(denied.source, ChunkSourceKind::Unavailable);
    EXPECT_TRUE(denied.rejected_by_policy);

    budget.allow_swarm = true;
    budget.deadline_ms = 0;
    EXPECT_TRUE(select_chunk_source(manifest, budget, 110, availability).rejected_by_policy);

    budget.deadline_ms = 80;
    budget.now_epoch = 1700; // manifest expired
    EXPECT_TRUE(select_chunk_source(manifest, budget, 110, availability).rejected_by_policy);
}

TEST(MediaLayerContractTest, SwarmAnnounceRequiresVerifiedAuthorizedUnexpired) {
    const auto manifest = make_manifest();
    SwarmChunkAccess access;
    access.content_id = manifest.content_id;
    access.version = manifest.version;
    access.chunk_index = 1;
    access.sha256 = manifest.chunks[1].sha256;
    access.authorized_to_announce = true;
    access.locally_verified = true;
    access.expires_at_epoch = 1500;

    EXPECT_TRUE(may_announce_chunk(access, manifest, 1000));

    access.locally_verified = false;
    EXPECT_FALSE(may_announce_chunk(access, manifest, 1000));
    access.locally_verified = true;

    access.authorized_to_announce = false;
    EXPECT_FALSE(may_announce_chunk(access, manifest, 1000));
    access.authorized_to_announce = true;

    access.expires_at_epoch = 1000;
    EXPECT_FALSE(may_announce_chunk(access, manifest, 1000));
    access.expires_at_epoch = 1500;

    access.sha256 = std::string(64, 'z');
    EXPECT_FALSE(may_announce_chunk(access, manifest, 1000));
    access.sha256 = manifest.chunks[1].sha256;

    access.version = manifest.version + 1;
    EXPECT_FALSE(may_announce_chunk(access, manifest, 1000));
}

TEST(MediaLayerContractTest, LayersAreDistinctTypes) {
    static_assert(!std::is_base_of<IByteSource, IByteCacheStore>::value,
                  "Stream and Cache must be distinct layers");
    static_assert(!std::is_base_of<IByteCacheStore, ISwarmChunkSource>::value,
                  "Cache and Swarm must be distinct layers");
    static_assert(!std::is_base_of<IByteSource, ISwarmChunkSource>::value,
                  "Stream and Swarm must be distinct layers");
    static_assert(!std::is_same<ContentManifest, PlaybackBudget>::value,
                  "Content facts and playback policy must be distinct");
    EXPECT_TRUE(true);
}

} // namespace
