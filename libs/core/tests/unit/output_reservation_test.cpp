#include <falcon/output_reservation.hpp>
#include <falcon/exceptions.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace falcon {
namespace {

class OutputReservationTest : public ::testing::Test {
protected:
    void SetUp() override {
        const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        directory_ = std::filesystem::temp_directory_path() /
                     ("falcon-output-reservation-" + std::to_string(nonce));
        std::filesystem::create_directories(directory_);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(directory_, ec);
    }

    std::filesystem::path directory_;
};

TEST_F(OutputReservationTest, ExclusiveReservationPreservesExistingFinalFile) {
    const auto final_path = directory_ / "kept.bin";
    {
        std::ofstream existing(final_path, std::ios::binary);
        existing << "original";
    }

    auto first = OutputReservation::acquire(final_path.string(), true);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(first->final_path(), final_path.string());
    EXPECT_EQ(first->temporary_path(), final_path.string() + ".falcon.tmp");
    EXPECT_TRUE(std::filesystem::is_regular_file(first->temporary_path()));
    EXPECT_THROW(OutputReservation::acquire(final_path.string(), true), FileIOException);

    {
        std::ofstream temp(first->temporary_path(), std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(temp.is_open());
        temp << "replacement";
    }
    std::ifstream existing(final_path, std::ios::binary);
    const std::string contents((std::istreambuf_iterator<char>(existing)), {});
    EXPECT_EQ(contents, "original");

    first.reset();
    EXPECT_THROW(OutputReservation::acquire(final_path.string(), false), FileIOException);
}

TEST_F(OutputReservationTest, ConcurrentTasksHaveOnlyOneWriterForTarget) {
    const auto final_path = (directory_ / "shared.bin").string();
    std::atomic<int> acquired{0};
    std::atomic<int> rejected{0};
    std::shared_ptr<OutputReservation> winner;
    std::mutex winner_mutex;
    std::vector<std::thread> threads;
    for (int i = 0; i < 2; ++i) {
        threads.emplace_back([&] {
            try {
                auto reservation = OutputReservation::acquire(final_path, false);
                ++acquired;
                std::lock_guard<std::mutex> lock(winner_mutex);
                winner = std::move(reservation);
            } catch (const FileIOException&) {
                ++rejected;
            }
        });
    }
    for (auto& thread : threads) thread.join();

    EXPECT_EQ(acquired.load(), 1);
    EXPECT_EQ(rejected.load(), 1);
    ASSERT_NE(winner, nullptr);
    EXPECT_TRUE(std::filesystem::is_regular_file(winner->temporary_path()));
}

TEST_F(OutputReservationTest, ReleasingReservationAllowsLaterTaskToAcquire) {
    const auto final_path = (directory_ / "sequential.bin").string();
    {
        auto first = OutputReservation::acquire(final_path, false);
        ASSERT_NE(first, nullptr);
    }
    EXPECT_NO_THROW(OutputReservation::acquire(final_path, false));
}


TEST_F(OutputReservationTest, SkipsTempPrecreateWhenCommitIntentPending) {
    const std::string target = (directory_ / "recover-target.bin").string();
    std::ofstream(target + ".falcon.commit") << "pending-intent\n";
    {
        auto r = OutputReservation::acquire(target, true);
        EXPECT_FALSE(std::filesystem::exists(target + ".falcon.tmp"));
    }
    EXPECT_FALSE(std::filesystem::exists(target + ".falcon.tmp"));
}

TEST_F(OutputReservationTest, RejectsInvalidDirectoryAndNonRegularFinalPath) {
    const auto missing_dir = (directory_ / "does-not-exist" / "target.bin").string();
    EXPECT_THROW(OutputReservation::acquire(missing_dir, false), FileIOException);

    const auto directory_target = (directory_ / "directory-as-file").string();
    std::filesystem::create_directories(directory_target);
    EXPECT_THROW(OutputReservation::acquire(directory_target, true), FileIOException);
}

TEST_F(OutputReservationTest, RejectsTemporaryPathThatCannotBeCreated) {
    const auto target = (directory_ / "conflicting-temp.bin").string();
    std::filesystem::create_directories(target + ".falcon.tmp");
    EXPECT_THROW(OutputReservation::acquire(target, false), FileIOException);
}
}  // namespace
}  // namespace falcon
