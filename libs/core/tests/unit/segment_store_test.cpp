#include <falcon/segment_store.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace falcon {
namespace {

class SegmentStoreTest : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = std::filesystem::temp_directory_path() /
            ("falcon-segment-store-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()) + ".tmp");
        std::ofstream seed(path_, std::ios::binary | std::ios::trunc);
        seed << "........";
    }

    void TearDown() override {
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }

    std::string contents() const {
        std::ifstream input(path_, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    }

    std::filesystem::path path_;
};

TEST_F(SegmentStoreTest, CrashBeforeWriteDoesNotRegisterRangeOrChangeData) {
    std::vector<SegmentRangeRecord> records;
    SegmentStore store(path_, [&](const auto& record) {
        records.push_back(record);
        return true;
    }, [](SegmentCommitPoint point) {
        if (point == SegmentCommitPoint::BeforeDataWrite) {
            throw std::runtime_error("simulated crash");
        }
    });

    EXPECT_THROW(store.write_at(2, "DATA", 4), std::runtime_error);
    EXPECT_TRUE(records.empty());
    EXPECT_EQ(contents(), "........");
}

TEST_F(SegmentStoreTest, CrashAfterDataDurabilityLeavesNoPrematureRangeRecord) {
    std::vector<SegmentRangeRecord> records;
    SegmentStore store(path_, [&](const auto& record) {
        records.push_back(record);
        return true;
    }, [](SegmentCommitPoint point) {
        if (point == SegmentCommitPoint::AfterDataPersisted) {
            throw std::runtime_error("simulated crash");
        }
    });

    store.write_at(2, "DATA", 4);
    EXPECT_THROW(store.commit_range(2, 4, "source-a"), std::runtime_error);
    EXPECT_TRUE(records.empty());
    EXPECT_EQ(contents(), "..DATA..");
}

TEST_F(SegmentStoreTest, RangeRegistrationHappensAfterDurableData) {
    std::vector<SegmentRangeRecord> records;
    SegmentStore store(path_, [&](const auto& record) {
        EXPECT_EQ(contents(), "..DATA..");
        records.push_back(record);
        return true;
    }, [](SegmentCommitPoint point) {
        if (point == SegmentCommitPoint::AfterRangeRegistered) {
            throw std::runtime_error("simulated crash");
        }
    });

    store.write_at(2, "DATA", 4);
    EXPECT_THROW(store.commit_range(2, 4, "source-a"), std::runtime_error);
    ASSERT_EQ(records.size(), 1U);
    EXPECT_EQ(records.front().offset, 2U);
    EXPECT_EQ(records.front().length, 4U);
    EXPECT_EQ(contents(), "..DATA..");
}

TEST_F(SegmentStoreTest, SuccessfulCommitRegistersRangeAndRejectsInvalidRanges) {
    std::vector<SegmentRangeRecord> persisted;
    SegmentStore store(path_,
                       [&](const auto& record) {
                           persisted.push_back(record);
                           return true;
                       },
                       {});

    EXPECT_THROW(store.commit_range(0, 0, "empty"), std::invalid_argument);
    EXPECT_THROW(store.commit_range(UINT64_MAX, 4, "overflow"),
                 std::invalid_argument);

    store.write_at(2, "DATA", 4);
    ASSERT_TRUE(store.commit_range(2, 4, "source-ok"));
    ASSERT_EQ(persisted.size(), 1U);
    const auto ranges = store.committed_ranges();
    ASSERT_EQ(ranges.size(), 1U);
    EXPECT_EQ(ranges.front().offset, 2U);
    EXPECT_EQ(ranges.front().length, 4U);
    EXPECT_EQ(ranges.front().source, "source-ok");
}

} // namespace
} // namespace falcon
