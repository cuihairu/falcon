#include <falcon/task_manager.hpp>

#include <gtest/gtest.h>

namespace falcon::test {
namespace {

TEST(TaskSnapshotTest, NodeScopedKeysAndPointInTimeValues) {
    TaskManagerConfig config_a;
    config_a.node_id = "node-alpha";
    config_a.cleanup_interval = std::chrono::seconds(0);
    TaskManagerConfig config_b = config_a;
    config_b.node_id = "node-beta";
    TaskManager manager_a(config_a);
    TaskManager manager_b(config_b);

    auto task_a = std::make_shared<DownloadTask>(17, "https://example.test/a", DownloadOptions{});
    auto task_b = std::make_shared<DownloadTask>(17, "https://example.test/b", DownloadOptions{});
    ASSERT_EQ(manager_a.add_task(task_a), 17U);
    ASSERT_EQ(manager_b.add_task(task_b), 17U);
    EXPECT_EQ(manager_a.node_id(), "node-alpha");
    EXPECT_EQ(manager_a.add_task(std::make_shared<DownloadTask>(
        17, "https://example.test/duplicate", DownloadOptions{})), INVALID_TASK_ID);

    task_a->set_output_path("before.bin");
    task_a->update_progress(3, 10, 2);
    auto first = manager_a.get_task_snapshot(17);
    auto second = manager_b.get_task_snapshot(17);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    EXPECT_EQ(first->key.task_id, second->key.task_id);
    EXPECT_NE(first->key, second->key);
    EXPECT_EQ(first->key.node_id, "node-alpha");

    TaskCommand cancel_command{42, first->key, TaskCommandKind::Cancel};
    EXPECT_EQ(cancel_command.task, first->key);
    EXPECT_EQ(cancel_command.command_id, 42U);

    task_a->update_progress(8, 10, 4);
    task_a->set_output_path("after.bin");
    EXPECT_EQ(first->downloaded_bytes, 3U);
    EXPECT_FLOAT_EQ(first->progress, 0.3f);
    EXPECT_EQ(first->output_path, "before.bin");

    auto current = manager_a.get_task_snapshot(17);
    ASSERT_TRUE(current);
    EXPECT_EQ(current->downloaded_bytes, 8U);
    EXPECT_EQ(current->output_path, "after.bin");
    EXPECT_FALSE(manager_a.get_task_snapshot(999));
}

TEST(TaskSnapshotTest, EmptyConfigurationCreatesDistinctInstanceIDs) {
    TaskManager first;
    TaskManager second;
    EXPECT_FALSE(first.node_id().empty());
    EXPECT_FALSE(second.node_id().empty());
    EXPECT_NE(first.node_id(), second.node_id());
}

} // namespace
} // namespace falcon::test
