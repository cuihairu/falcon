#include <falcon/pull/transfer_planner.hpp>

#include <gtest/gtest.h>

namespace {

using falcon::protocols::TransferExecution;
using falcon::protocols::TransferPlanInput;
using falcon::protocols::TransferPlanReason;
using falcon::protocols::TransferPlanner;

TransferPlanInput eligible_multi_source_input() {
    TransferPlanInput input;
    input.multi_source_enabled = true;
    input.length_known = true;
    input.supports_ranges = true;
    input.has_sha256 = true;
    input.source_count = 2;
    input.total_size = input.shard_size;
    input.max_connections = 4;
    return input;
}

TEST(TransferPlannerTest, ChoosesMultiSourceOnlyWhenEveryGatePasses) {
    auto input = eligible_multi_source_input();
    EXPECT_EQ(TransferPlanner::plan(input).execution,
              TransferExecution::MultiSourceShards);

    input.length_known = false;
    auto result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::SingleStream);
    EXPECT_EQ(result.reason, TransferPlanReason::UnknownLength);

    input = eligible_multi_source_input();
    input.supports_ranges = false;
    result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::SingleStream);
    EXPECT_EQ(result.reason, TransferPlanReason::RangeUnsupported);

    input = eligible_multi_source_input();
    input.has_sha256 = false;
    result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::SingleSourceRanges);
    EXPECT_EQ(result.reason, TransferPlanReason::DigestUnavailable);

    input = eligible_multi_source_input();
    input.source_count = 1;
    result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::SingleSourceRanges);
    EXPECT_EQ(result.reason, TransferPlanReason::InsufficientSources);
}

TEST(TransferPlannerTest, HonorsDisabledMultiSourceAndSingleSourceSegmentation) {
    auto input = eligible_multi_source_input();
    input.multi_source_enabled = false;
    auto result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::SingleSourceRanges);
    EXPECT_EQ(result.reason, TransferPlanReason::MultiSourceDisabled);

    input.resume_enabled = false;
    result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::SingleStream);
    EXPECT_EQ(result.reason, TransferPlanReason::ResumeDisabled);

    input.resume_enabled = true;
    input.max_connections = 1;
    result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::SingleStream);
    EXPECT_EQ(result.reason, TransferPlanReason::SingleConnection);
}

TEST(TransferPlannerTest, UsesExactShardThresholdBoundary) {
    auto input = eligible_multi_source_input();
    input.total_size = input.shard_size - 1;
    auto result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::MultiSourcePickOne);
    EXPECT_EQ(result.reason, TransferPlanReason::BelowShardThreshold);

    input.total_size = input.shard_size;
    result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::MultiSourceShards);
    EXPECT_EQ(result.reason, TransferPlanReason::ShardThresholdMet);

    input.total_size = input.shard_size + 1;
    result = TransferPlanner::plan(input);
    EXPECT_EQ(result.execution, TransferExecution::MultiSourceShards);
}

}  // namespace
