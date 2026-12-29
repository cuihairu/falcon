// MED-004: source and chunk validation; bad chunks never reach player or announce.
#include <falcon/media/chunk_verifier.hpp>

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using namespace falcon::media;

constexpr const char* kShaAbcd = "88d4266fd4e6338d13b845fcf289579d209c897823b9217da3e161936f031589";
constexpr const char* kShaAbce = "84e73dc50f2be9000ab2a87f8026c1f45e1fec954af502e9904031645b190d4f";
constexpr const char* kShaEfgh =
    "e5e088a0b66163a0a26a5e053d2a4496dc16ab6e0e3dd1adf2d16aa84a078c9d";

ContentManifest make_manifest(std::uint64_t expires = 2000) {
    ContentManifest m;
    m.issuer = "issuer-a";
    m.content_id = "clip-001";
    m.version = 3;
    m.total_size = 8;
    m.expires_at_epoch = expires;
    m.chunks = {
        {0, 0, 4, kShaAbcd},
        {1, 4, 4, kShaEfgh},
    };
    return m;
}

ChunkSubmission make_submission(std::string source = "origin-cdn",
                                ChunkIndex index = 0,
                                std::string bytes = "abcd") {
    ChunkSubmission s;
    s.content_id = "clip-001";
    s.version = 3;
    s.chunk_index = index;
    s.offset = index == 0 ? 0 : 4;
    s.source_id = std::move(source);
    s.bytes.assign(bytes.begin(), bytes.end());
    return s;
}

TEST(ChunkVerifierTest, Sha256HexMatchesKnownVector) {
    const std::string payload = "abcd";
    EXPECT_EQ(sha256_hex(payload.data(), payload.size()), kShaAbcd);
}

TEST(ChunkVerifierTest, VerifiedChunkIsDeliverableAndAnnounceable) {
    ChunkVerifier verifier({"origin-cdn", "peer-1"});
    const auto manifest = make_manifest();
    EXPECT_TRUE(verifier.submit(manifest, make_submission(), 1000).ok());
    EXPECT_TRUE(verifier.is_deliverable_to_player("clip-001", 3, 0, 1000));
    EXPECT_TRUE(verifier.may_announce("clip-001", 3, 0, 1000, true));
    EXPECT_FALSE(verifier.may_announce("clip-001", 3, 0, 1000, false));
    EXPECT_FALSE(verifier.is_deliverable_to_player("clip-001", 3, 1, 1000));
}

TEST(ChunkVerifierTest, DigestMismatchIsRejectedAndRevokesPreviousVerification) {
    ChunkVerifier verifier({"origin-cdn"});
    const auto manifest = make_manifest();
    ASSERT_TRUE(verifier.submit(manifest, make_submission(), 1000).ok());
    EXPECT_TRUE(verifier.may_announce("clip-001", 3, 0, 1000, true));

    const auto bad = verifier.submit(manifest, make_submission("origin-cdn", 0, "abce"), 1000);
    EXPECT_EQ(bad.reason, ChunkRejectReason::DigestMismatch);
    EXPECT_EQ(bad.expected_sha256, kShaAbcd);
    EXPECT_EQ(bad.observed_sha256, kShaAbce);
    EXPECT_EQ(verifier.rejection_count(), 1u);
    EXPECT_FALSE(verifier.is_deliverable_to_player("clip-001", 3, 0, 1000));
    EXPECT_FALSE(verifier.may_announce("clip-001", 3, 0, 1000, true));
}

TEST(ChunkVerifierTest, WrongOffsetOrLengthIsRejected) {
    ChunkVerifier verifier({"origin-cdn"});
    const auto manifest = make_manifest();
    auto short_chunk = make_submission();
    short_chunk.bytes = {'a', 'b'};
    EXPECT_EQ(verifier.submit(manifest, short_chunk, 1000).reason,
              ChunkRejectReason::WrongLength);

    auto wrong_offset = make_submission();
    wrong_offset.offset = 4;
    EXPECT_EQ(verifier.submit(manifest, wrong_offset, 1000).reason,
              ChunkRejectReason::WrongLength);
    EXPECT_FALSE(verifier.is_deliverable_to_player("clip-001", 3, 0, 1000));
}

TEST(ChunkVerifierTest, UnauthorizedSourceIsRejected) {
    ChunkVerifier verifier({"origin-cdn"});
    const auto manifest = make_manifest();
    EXPECT_EQ(verifier.submit(manifest, make_submission("rogue-peer"), 1000).reason,
              ChunkRejectReason::SourceNotAuthorized);
    EXPECT_EQ(verifier.submit(manifest, make_submission(""), 1000).reason,
              ChunkRejectReason::SourceNotAuthorized);
    EXPECT_FALSE(verifier.is_deliverable_to_player("clip-001", 3, 0, 1000));
}

TEST(ChunkVerifierTest, ExpiredManifestAndUnknownChunkAreRejected) {
    ChunkVerifier verifier({"origin-cdn"});
    const auto manifest = make_manifest(1500);
    ASSERT_TRUE(verifier.submit(manifest, make_submission(), 1000).ok());
    EXPECT_FALSE(verifier.is_deliverable_to_player("clip-001", 3, 0, 1500));
    EXPECT_FALSE(verifier.may_announce("clip-001", 3, 0, 1500, true));
    EXPECT_EQ(verifier.submit(manifest, make_submission(), 1500).reason,
              ChunkRejectReason::ExpiredManifest);

    auto unknown = make_submission();
    unknown.chunk_index = 9;
    EXPECT_EQ(verifier.submit(manifest, unknown, 1000).reason,
              ChunkRejectReason::UnknownChunk);
}

TEST(ChunkVerifierTest, IdentityMismatchAndInvalidManifestAreRejected) {
    ChunkVerifier verifier({"origin-cdn"});
    const auto manifest = make_manifest();
    auto wrong_version = make_submission();
    wrong_version.version = 4;
    EXPECT_EQ(verifier.submit(manifest, wrong_version, 1000).reason,
              ChunkRejectReason::InvalidManifest);

    auto broken = make_manifest();
    broken.chunks[1].offset = 5;
    EXPECT_EQ(verifier.submit(broken, make_submission(), 1000).reason,
              ChunkRejectReason::InvalidManifest);
}

TEST(ChunkVerifierTest, SecondChunkVerifiedIndependently) {
    ChunkVerifier verifier({"origin-cdn"});
    const auto manifest = make_manifest();
    EXPECT_TRUE(verifier.submit(manifest, make_submission("origin-cdn", 1, "efgh"), 1000)
                    .ok());
    EXPECT_TRUE(verifier.is_deliverable_to_player("clip-001", 3, 1, 1000));
    EXPECT_FALSE(verifier.is_deliverable_to_player("clip-001", 3, 0, 1000));
    EXPECT_TRUE(verifier.may_announce("clip-001", 3, 1, 1000, true));
}

} // namespace
