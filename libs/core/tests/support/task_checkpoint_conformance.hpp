#pragma once

#include <falcon/task_checkpoint.hpp>

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

namespace falcon::test {

/// Medium-neutral view of the shared checkpoint fields (ARCH-024).
struct CheckpointSample {
    TaskId id = INVALID_TASK_ID;
    std::string url;
    std::string output_path;
    TaskStatus status = TaskStatus::Paused;
    Bytes downloaded_bytes = 0;
    Bytes total_bytes = 0;
    BytesPerSecond speed = 0;
    std::string error_message;
    TaskPriority priority = TaskPriority::Normal;
};

inline std::vector<CheckpointSample> checkpoint_samples() {
    return {
        {1, "https://example.com/a.bin", "a.bin", TaskStatus::Paused,
         100, 1000, 50, "", TaskPriority::High},
        {2, "https://example.com/b.bin", "b.bin", TaskStatus::Failed,
         200, 500, 0, "legacy error", TaskPriority::Normal},
        {3, "https://example.com/c.bin", "c.bin", TaskStatus::Completed,
         900, 900, 0, "", TaskPriority::Low},
    };
}

inline CheckpointSample active_checkpoint_sample() {
    return {4, "https://example.com/active.bin", "active.bin",
            TaskStatus::Downloading, 300, 800, 77, "", TaskPriority::Critical};
}

/// Adapter implemented once per persistence medium so both run the exact same
/// conformance cases.
class CheckpointMedium {
public:
    virtual ~CheckpointMedium() = default;
    virtual int legacy_version() const = 0;
    /// Active status observed after restoring a legacy record. File restore
    /// degrades to Paused; daemon SQLite preserves Downloading for explicit
    /// TaskRecoveryService restart.
    virtual TaskStatus legacy_active_status_after_restore() const = 0;
    virtual bool write_legacy(int version,
                              const std::vector<CheckpointSample>& records) = 0;
    virtual bool write_current(const std::vector<CheckpointSample>& records) = 0;
    virtual bool corrupt_middle_record() = 0;
    virtual std::vector<CheckpointSample> load() = 0;
};

inline void expect_checkpoint_equal(const CheckpointSample& expected,
                                    const CheckpointSample& actual) {
    EXPECT_EQ(actual.id, expected.id);
    EXPECT_EQ(actual.url, expected.url);
    EXPECT_EQ(actual.output_path, expected.output_path);
    EXPECT_EQ(actual.status, expected.status);
    EXPECT_EQ(actual.downloaded_bytes, expected.downloaded_bytes);
    EXPECT_EQ(actual.total_bytes, expected.total_bytes);
    EXPECT_EQ(actual.speed, expected.speed);
    EXPECT_EQ(actual.error_message, expected.error_message);
    EXPECT_EQ(actual.priority, expected.priority);
}

inline void check_shared_recovery_rules() {
    EXPECT_EQ(kTaskCheckpointVersion, 1);
    EXPECT_EQ(recover_checkpoint_status(0), TaskStatus::Pending);
    EXPECT_EQ(recover_checkpoint_status(1), TaskStatus::Paused);
    EXPECT_EQ(recover_checkpoint_status(2), TaskStatus::Paused);
    EXPECT_EQ(recover_checkpoint_status(3), TaskStatus::Paused);
    EXPECT_EQ(recover_checkpoint_status(4), TaskStatus::Completed);
    EXPECT_EQ(recover_checkpoint_status(5), TaskStatus::Failed);
    EXPECT_EQ(recover_checkpoint_status(6), TaskStatus::Cancelled);
    EXPECT_EQ(recover_checkpoint_status(-1), TaskStatus::Pending);
    EXPECT_EQ(recover_checkpoint_status(99), TaskStatus::Pending);

    EXPECT_EQ(static_cast<int>(TaskPriority::Normal), 1);
    EXPECT_EQ(recover_checkpoint_priority(0), TaskPriority::Low);
    EXPECT_EQ(recover_checkpoint_priority(1), TaskPriority::Normal);
    EXPECT_EQ(recover_checkpoint_priority(2), TaskPriority::High);
    EXPECT_EQ(recover_checkpoint_priority(3), TaskPriority::Critical);
    EXPECT_EQ(recover_checkpoint_priority(-5), TaskPriority::Normal);
    EXPECT_EQ(recover_checkpoint_priority(99), TaskPriority::Normal);

    EXPECT_FALSE(checkpoint_is_newer(1, 5, 1, 5));
    EXPECT_FALSE(checkpoint_is_newer(1, 4, 1, 5));
    EXPECT_FALSE(checkpoint_is_newer(1, 9, 2, 0));
    EXPECT_TRUE(checkpoint_is_newer(1, 6, 1, 5));
    EXPECT_TRUE(checkpoint_is_newer(2, 0, 1, 99));
}

inline void check_legacy_read(CheckpointMedium& medium) {
    auto samples = checkpoint_samples();
    samples.push_back(active_checkpoint_sample());
    ASSERT_TRUE(medium.write_legacy(medium.legacy_version(), samples));

    const auto loaded = medium.load();
    ASSERT_EQ(loaded.size(), samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        auto expected = samples[i];
        // Legacy records have no priority field: restore defaults to Normal.
        expected.priority = TaskPriority::Normal;
        if (expected.status == TaskStatus::Downloading ||
            expected.status == TaskStatus::Preparing) {
            expected.status = medium.legacy_active_status_after_restore();
        }
        expect_checkpoint_equal(expected, loaded[i]);
    }
}

inline void check_current_round_trip(CheckpointMedium& medium) {
    const auto samples = checkpoint_samples();
    ASSERT_TRUE(medium.write_current(samples));
    const auto loaded = medium.load();
    ASSERT_EQ(loaded.size(), samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) {
        expect_checkpoint_equal(samples[i], loaded[i]);
    }
}

inline void check_corrupt_record_isolated(CheckpointMedium& medium) {
    const auto samples = checkpoint_samples();
    ASSERT_TRUE(medium.write_current(samples));
    ASSERT_TRUE(medium.corrupt_middle_record());

    const auto loaded = medium.load();
    std::size_t healthy = 0;
    for (const auto& row : loaded) {
        if (row.id == samples[0].id) {
            expect_checkpoint_equal(samples[0], row);
            ++healthy;
        } else if (row.id == samples[2].id) {
            expect_checkpoint_equal(samples[2], row);
            ++healthy;
        } else if (row.id == samples[1].id) {
            // A damaged record that survives must fall back to safe defaults.
            EXPECT_EQ(row.priority, TaskPriority::Normal);
        }
    }
    EXPECT_EQ(healthy, 2u);
}

} // namespace falcon::test

#define FALCON_REGISTER_CHECKPOINT_CONFORMANCE(SuiteName, FactoryExpression) \
    class SuiteName : public ::testing::Test { \
    public: \
        std::unique_ptr<::falcon::test::CheckpointMedium> make_medium() { \
            return std::unique_ptr<::falcon::test::CheckpointMedium>(FactoryExpression); \
        } \
    }; \
    TEST_F(SuiteName, SharedRecoveryRules) { \
        ::falcon::test::check_shared_recovery_rules(); \
    } \
    TEST_F(SuiteName, LegacyVersionReadsWithSharedDefaults) { \
        auto medium = make_medium(); \
        ASSERT_NE(medium, nullptr); \
        ::falcon::test::check_legacy_read(*medium); \
    } \
    TEST_F(SuiteName, CurrentVersionRoundTrip) { \
        auto medium = make_medium(); \
        ASSERT_NE(medium, nullptr); \
        ::falcon::test::check_current_round_trip(*medium); \
    } \
    TEST_F(SuiteName, CorruptRecordIsIsolated) { \
        auto medium = make_medium(); \
        ASSERT_NE(medium, nullptr); \
        ::falcon::test::check_corrupt_record_isolated(*medium); \
    }
