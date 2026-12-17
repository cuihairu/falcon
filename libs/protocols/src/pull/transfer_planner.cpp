#include <falcon/pull/transfer_planner.hpp>

namespace falcon::protocols {
namespace {

TransferPlan single_source_plan(const TransferPlanInput& input,
                                TransferPlanReason fallback_reason) noexcept {
    if (input.resume_enabled && input.supports_ranges && input.length_known &&
        input.total_size > input.min_segment_size && input.max_connections > 1) {
        return {TransferExecution::SingleSourceRanges, fallback_reason};
    }
    if (!input.resume_enabled) {
        return {TransferExecution::SingleStream, TransferPlanReason::ResumeDisabled};
    }
    if (!input.supports_ranges) {
        return {TransferExecution::SingleStream, TransferPlanReason::RangeUnsupported};
    }
    if (!input.length_known) {
        return {TransferExecution::SingleStream, TransferPlanReason::UnknownLength};
    }
    if (input.max_connections <= 1) {
        return {TransferExecution::SingleStream, TransferPlanReason::SingleConnection};
    }
    return {TransferExecution::SingleStream, TransferPlanReason::BelowSegmentThreshold};
}

}  // namespace

TransferPlan TransferPlanner::plan(const TransferPlanInput& input) noexcept {
    if (!input.multi_source_enabled) {
        return single_source_plan(input, TransferPlanReason::MultiSourceDisabled);
    }
    if (!input.length_known || input.total_size == 0) {
        return single_source_plan(input, TransferPlanReason::UnknownLength);
    }
    if (!input.supports_ranges) {
        return single_source_plan(input, TransferPlanReason::RangeUnsupported);
    }
    if (!input.has_sha256) {
        return single_source_plan(input, TransferPlanReason::DigestUnavailable);
    }
    if (input.source_count < 2) {
        return single_source_plan(input, TransferPlanReason::InsufficientSources);
    }
    if (input.shard_size != 0 && input.total_size >= input.shard_size) {
        return {TransferExecution::MultiSourceShards,
                TransferPlanReason::ShardThresholdMet};
    }
    return {TransferExecution::MultiSourcePickOne,
            TransferPlanReason::BelowShardThreshold};
}

}  // namespace falcon::protocols
