#include <falcon/download_task.hpp>
#include <falcon/task_state_machine.hpp>

#include <gtest/gtest.h>

namespace falcon::test {
namespace {

class StatusCounter final : public IEventListener {
public:
    void on_status_changed(TaskId, TaskStatus, TaskStatus) override { ++calls; }
    int calls = 0;
};

TEST(TaskStateMachineTest, TransitionTableCoversLifecycleAndTerminalRules) {
    const struct Case { TaskStatus from; TaskStatus to; bool allowed; } cases[] = {
        {TaskStatus::Pending, TaskStatus::Preparing, true},
        {TaskStatus::Pending, TaskStatus::Downloading, true},
        {TaskStatus::Pending, TaskStatus::Cancelled, true},
        {TaskStatus::Preparing, TaskStatus::Downloading, true},
        {TaskStatus::Preparing, TaskStatus::Failed, true},
        {TaskStatus::Downloading, TaskStatus::Paused, true},
        {TaskStatus::Downloading, TaskStatus::Completed, true},
        {TaskStatus::Paused, TaskStatus::Pending, true},
        {TaskStatus::Paused, TaskStatus::Downloading, true},
        {TaskStatus::Failed, TaskStatus::Pending, true},
        {TaskStatus::Completed, TaskStatus::Downloading, false},
        {TaskStatus::Cancelled, TaskStatus::Pending, false},
        {TaskStatus::Downloading, TaskStatus::Pending, false},
        {TaskStatus::Preparing, TaskStatus::Pending, false},
    };
    for (const auto& test : cases) {
        EXPECT_EQ(TaskStateMachine::can_transition(test.from, test.to), test.allowed)
            << to_string(test.from) << " -> " << to_string(test.to);
    }
}

TEST(TaskStateMachineTest, InvalidAndRepeatedTerminalChangesDoNotMutateOrNotify) {
    auto task = std::make_shared<DownloadTask>(11, "https://example.test/state", DownloadOptions{});
    StatusCounter listener;
    task->set_listener(&listener);

    task->set_status(TaskStatus::Preparing);
    task->set_status(TaskStatus::Downloading);
    task->set_status(TaskStatus::Completed);
    ASSERT_EQ(listener.calls, 3);
    EXPECT_TRUE(TaskStateMachine::is_terminal(task->status()));

    task->set_status(TaskStatus::Completed);
    task->set_status(TaskStatus::Failed);
    task->set_status(TaskStatus::Downloading);
    EXPECT_EQ(task->status(), TaskStatus::Completed);
    EXPECT_EQ(listener.calls, 3);
    EXPECT_GT(task->completed_at_epoch(), 0);
}

TEST(TaskStateMachineTest, FailureCanBeResetForANewAttempt) {
    auto task = std::make_shared<DownloadTask>(12, "https://example.test/retry", DownloadOptions{});
    task->set_status(TaskStatus::Failed);
    task->set_status(TaskStatus::Pending);
    EXPECT_EQ(task->status(), TaskStatus::Pending);
    EXPECT_FALSE(TaskStateMachine::can_transition(
        static_cast<TaskStatus>(99), TaskStatus::Pending));
}

} // namespace
} // namespace falcon::test
