#include <falcon/pull/range_plan.hpp>

#include <gtest/gtest.h>

using falcon::protocols::RangePlan;
using falcon::Bytes;

TEST(RangePlan, PartitionsCompleteFileWithShortTail) {
    const RangePlan plan(10, {4, 4, 2});
    const auto& ranges = plan.ranges();
    ASSERT_EQ(ranges.size(), 3u);
    EXPECT_EQ(ranges[0].index, 0u);
    EXPECT_EQ(ranges[0].begin, 0u);
    EXPECT_EQ(ranges[0].end, 4u);
    EXPECT_EQ(ranges[1].begin, ranges[0].end);
    EXPECT_EQ(ranges[1].end, 8u);
    EXPECT_EQ(ranges[2].begin, ranges[1].end);
    EXPECT_EQ(ranges[2].end, 10u);
    EXPECT_EQ(ranges[2].size(), 2u);
    EXPECT_EQ(ranges.back().end, plan.total_size());
}

TEST(RangePlan, FixedChunksCoverBytesExactlyOnceAndLeaveShortTail) {
    const RangePlan plan(10, 4);
    const auto& ranges = plan.ranges();
    ASSERT_EQ(ranges.size(), 3u);
    Bytes cursor = 0;
    for (const auto& range : ranges) {
        EXPECT_EQ(range.begin, cursor);
        EXPECT_GT(range.end, range.begin);
        cursor = range.end;
    }
    EXPECT_EQ(cursor, 10u);
    EXPECT_EQ(ranges[0].size(), 4u);
    EXPECT_EQ(ranges[1].size(), 4u);
    EXPECT_EQ(ranges[2].size(), 2u);
}

TEST(RangePlan, OutOfOrderAndDuplicateProgressIsUniqueAndBounded) {
    RangePlan plan(10, {4, 4, 2});

    // A short final range completes first; completion order does not change
    // coverage accounting.
    EXPECT_EQ(plan.set_progress(2, 2), 2u);
    EXPECT_EQ(plan.set_progress(0, 4), 6u);
    EXPECT_EQ(plan.set_progress(0, 4), 6u);  // duplicate completion
    EXPECT_EQ(plan.set_progress(1, 100), 10u);  // clamp to this range
    EXPECT_EQ(plan.set_progress(2, 100), 10u);  // duplicate cannot exceed EOF
    EXPECT_EQ(plan.effective_progress(), 10u);

    // A retry can truncate a range's on-disk prefix; progress follows its
    // current byte count rather than accumulating duplicate callback deltas.
    EXPECT_EQ(plan.set_progress(1, 0), 6u);
}

TEST(RangePlan, RejectsIncompleteEmptyAndOversizedPartitions) {
    EXPECT_THROW(RangePlan(10, {}), std::invalid_argument);
    EXPECT_THROW(RangePlan(10, {4, 5}), std::invalid_argument);
    EXPECT_THROW(RangePlan(10, {4, 7}), std::invalid_argument);
    EXPECT_THROW(RangePlan(10, {4, 0, 6}), std::invalid_argument);
    EXPECT_THROW(RangePlan(0, {1}), std::invalid_argument);
}

TEST(RangePlan, RejectsProgressForUnknownRange) {
    RangePlan plan(3, {1, 2});
    EXPECT_THROW(plan.set_progress(2, 1), std::out_of_range);
}
