#include <falcon/resume_interval_contract.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <numeric>
#include <random>

using namespace falcon;

namespace {

void expect_partition(const ResumeIntervalPlan& p, Bytes total) {
    std::vector<ByteInterval> all = p.verified;
    all.insert(all.end(), p.written_only.begin(), p.written_only.end());
    all.insert(all.end(), p.missing.begin(), p.missing.end());
    all = merge_byte_intervals(all, total);
    ASSERT_EQ(all.size(), total > 0 ? 1u : 0u);
    if (total > 0) {
        EXPECT_EQ(all[0].begin, 0u);
        EXPECT_EQ(all[0].end, total);
    }
    EXPECT_EQ(p.verified_bytes() + p.written_only_bytes() + p.missing_bytes(), total);
    for (size_t i = 1; i < p.verified.size(); ++i) {
        EXPECT_GT(p.verified[i].begin, p.verified[i - 1].end);
    }
    // verified and written_only are pairwise disjoint
    for (const auto& v : p.verified) {
        for (const auto& w : p.written_only) {
            EXPECT_TRUE(v.end <= w.begin || w.end <= v.begin);
        }
    }
}

} // namespace

TEST(ResumeIntervalContract105aTest, OutOfOrderDuplicatesAndOverlapsProduceCanonicalResult) {
    const Bytes total = 1000;
    const Bytes disk = 1000;
    const std::vector<ByteInterval> written = {{200, 400}, {0, 150}, {100, 250}, {350, 450}};
    const std::vector<ByteInterval> verified = {{220, 300}, {0, 100}, {300, 320}, {0, 100}};

    auto base = reconcile_resume_intervals(total, disk, "sha", "sha", written, verified);
    expect_partition(base, total);

    std::vector<ByteInterval> shuf_w = written;
    std::vector<ByteInterval> shuf_v = verified;
    shuf_w.insert(shuf_w.end(), written.begin(), written.end());
    shuf_v.insert(shuf_v.end(), verified.begin(), verified.end());
    std::mt19937 rng(42);
    std::shuffle(shuf_w.begin(), shuf_w.end(), rng);
    std::shuffle(shuf_v.begin(), shuf_v.end(), rng);

    auto shuffled = reconcile_resume_intervals(total, disk, "sha", "sha", shuf_w, shuf_v);
    EXPECT_EQ(base.version_valid, shuffled.version_valid);
    EXPECT_TRUE(base.verified == shuffled.verified);
    EXPECT_TRUE(base.written_only == shuffled.written_only);
    EXPECT_TRUE(base.missing == shuffled.missing);
    expect_partition(shuffled, total);
}

TEST(ResumeIntervalContract105aTest, TruncatedFileNeverCreditsBytesBeyondDiskSize) {
    auto p = reconcile_resume_intervals(
        1000, 300, "v1", "v1",
        {{0, 400}, {500, 800}},   // [0,400) truncated to [0,300), [500,800) entirely beyond EOF discarded
        {{100, 250}, {320, 450}}); // verified [320,450) beyond EOF discarded
    EXPECT_TRUE(p.version_valid);
    EXPECT_EQ(p.verified, (std::vector<ByteInterval>{{100, 250}}));
    EXPECT_EQ(p.written_only, (std::vector<ByteInterval>{{0, 100}, {250, 300}}));
    EXPECT_EQ(p.missing, (std::vector<ByteInterval>{{300, 1000}}));
    EXPECT_EQ(p.resumable_bytes(), 300u);
    expect_partition(p, 1000);
}

TEST(ResumeIntervalContract105aTest, VersionChangeDiscardsAllPriorIntervals) {
    auto p = reconcile_resume_intervals(
        1000, 1000, "new-etag", "old-etag",
        {{0, 900}}, {{0, 500}});
    EXPECT_FALSE(p.version_valid);
    EXPECT_TRUE(p.verified.empty());
    EXPECT_TRUE(p.written_only.empty());
    EXPECT_EQ(p.missing, (std::vector<ByteInterval>{{0, 1000}}));
    EXPECT_EQ(p.missing_bytes(), 1000u);
}

TEST(ResumeIntervalContract105aTest, RandomizedSamplesRespectPartitionAndInvariants) {
    std::mt19937 rng(105);
    for (int iter = 0; iter < 300; ++iter) {
        const Bytes total = 1 + (rng() % 5000);
        const Bytes disk = rng() % 6000;  // shorter than total, equal to, and longer than
        std::vector<ByteInterval> w, v;
        for (int k = 0, n = rng() % 25; k < n; ++k) {
            Bytes a = rng() % 7000, b = rng() % 7000;
            if (a > b) std::swap(a, b);
            w.push_back({a, b});
        }
        for (int k = 0, n = rng() % 20; k < n; ++k) {
            Bytes a = rng() % 7000, b = rng() % 7000;
            if (a > b) std::swap(a, b);
            v.push_back({a, b});
        }
        const bool mismatch = (rng() % 4 == 0);
        auto p = reconcile_resume_intervals(total, disk,
                                            "expected-v", mismatch ? "other-v" : "expected-v",
                                            w, v);
        expect_partition(p, total);
        if (mismatch) {
            EXPECT_FALSE(p.version_valid);
            EXPECT_EQ(p.missing_bytes(), total);
        } else {
            EXPECT_EQ(p.sum(p.unverified_intervals(total)), p.written_only_bytes() + p.missing_bytes());
        }
    }
}
