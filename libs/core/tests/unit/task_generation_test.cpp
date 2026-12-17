#include <falcon/download_task.hpp>

#include <gtest/gtest.h>

namespace falcon::test {
namespace {

TEST(TaskGenerationTest, StaleProgressFailureAndCompletionCannotChangeCurrentSnapshot) {
    auto task = std::make_shared<DownloadTask>(23, "https://example.test/generation", DownloadOptions{});
    ASSERT_TRUE(task->set_output_path(0, "target.bin"));

    const auto first_generation = task->begin_attempt();
    ASSERT_TRUE(task->set_status(first_generation, TaskStatus::Downloading));
    ASSERT_TRUE(task->update_progress(first_generation, 20, 100, 7));
    ASSERT_TRUE(task->set_error(first_generation, "first attempt failed"));
    ASSERT_TRUE(task->set_status(first_generation, TaskStatus::Failed));
    ASSERT_TRUE(task->set_status(first_generation, TaskStatus::Pending));

    const auto current_generation = task->begin_attempt();
    ASSERT_GT(current_generation, first_generation);
    ASSERT_TRUE(task->set_status(current_generation, TaskStatus::Downloading));
    ASSERT_TRUE(task->update_progress(current_generation, 5, 100, 2));
    task->set_output_path("target.bin");
    const auto before = task->snapshot("node-test");

    EXPECT_FALSE(task->update_progress(first_generation, 99, 100, 999));
    EXPECT_FALSE(task->set_error(first_generation, "stale failure"));
    EXPECT_FALSE(task->set_status(first_generation, TaskStatus::Completed));
    EXPECT_FALSE(task->set_output_path(first_generation, "stale.bin"));

    const auto after = task->snapshot("node-test");
    EXPECT_EQ(after.revision, before.revision);
    EXPECT_EQ(after.generation, current_generation);
    EXPECT_EQ(after.status, TaskStatus::Downloading);
    EXPECT_EQ(after.downloaded_bytes, 5U);
    EXPECT_EQ(after.total_bytes, 100U);
    EXPECT_EQ(after.speed, 2U);
    EXPECT_TRUE(after.error_message.empty());
    EXPECT_EQ(after.output_path, "target.bin");
}

TEST(TaskGenerationTest, CurrentAttemptCallbacksCannotMutatePausedOrCancelledTask) {
    auto task = std::make_shared<DownloadTask>(24, "memory://stopped", DownloadOptions{});
    const auto generation = task->begin_attempt();
    ASSERT_TRUE(task->set_status(generation, TaskStatus::Downloading));
    ASSERT_TRUE(task->update_progress(generation, 3, 10, 1));
    ASSERT_TRUE(task->pause());

    const auto paused = task->snapshot("node-test");
    EXPECT_FALSE(task->update_progress(generation, 4, 10, 1));
    EXPECT_FALSE(task->set_output_path(generation, "late.bin"));
    EXPECT_FALSE(task->set_error(generation, "late error"));
    EXPECT_EQ(task->snapshot("node-test").revision, paused.revision);

    auto cancelled = std::make_shared<DownloadTask>(25, "memory://cancelled", DownloadOptions{});
    const auto cancelled_generation = cancelled->begin_attempt();
    ASSERT_TRUE(cancelled->set_status(cancelled_generation, TaskStatus::Downloading));
    ASSERT_TRUE(cancelled->cancel());
    const auto terminal = cancelled->snapshot("node-test");
    EXPECT_FALSE(cancelled->update_progress(cancelled_generation, 10, 10, 1));
    EXPECT_FALSE(cancelled->set_output_path(cancelled_generation, "late.bin"));
    EXPECT_FALSE(cancelled->set_error(cancelled_generation, "late error"));
    EXPECT_EQ(cancelled->snapshot("node-test").revision, terminal.revision);
}

} // namespace
} // namespace falcon::test
