#include "../src/rpc/json_rpc_server_detail.hpp"
#include "../src/application/download_task_service.hpp"

#include <rpc/rpc_snapshots.hpp>


#include <gtest/gtest.h>

namespace {

using falcon::TaskSnapshot;
using falcon::TaskStatus;
using falcon::daemon::rpc::snapshot_from_status_json;
using falcon::daemon::rpc::snapshot_from_core_task;
using falcon::daemon::rpc::detail::task_to_status_json;


TEST(DownloadTaskSnapshotTest, RpcAndClientDecodeShareCanonicalSnapshotValues) {
    const TaskStatus states[] = {
        TaskStatus::Pending,
        TaskStatus::Downloading,
        TaskStatus::Paused,
        TaskStatus::Completed,
        TaskStatus::Failed,
        TaskStatus::Cancelled,
    };

    for (const auto state : states) {
        TaskSnapshot core;
        core.key = {"snapshot-node", 91};
        core.url = "https://example.test/file.bin";
        core.status = state;
        core.priority = falcon::TaskPriority::High;
        core.downloaded_bytes = 40;
        core.total_bytes = 100;
        core.speed = 17;
        core.progress = 0.4f;
        core.output_path = "file.bin";
        core.error_message = state == TaskStatus::Failed ? "source failed" : "";

        const auto wire = task_to_status_json(core);
        const auto client = snapshot_from_status_json(wire);
        const auto in_process = snapshot_from_core_task(core);
        ASSERT_TRUE(client) << "state=" << static_cast<int>(state);
        EXPECT_EQ(in_process.downloaded_bytes, client->downloaded_bytes);
        EXPECT_EQ(in_process.total_bytes, client->total_bytes);
        EXPECT_EQ(in_process.speed, client->speed);
        EXPECT_EQ(in_process.error_message, client->error_message);
        EXPECT_EQ(in_process.is_finished(), client->is_finished());
        EXPECT_EQ(client->downloaded_bytes, core.downloaded_bytes);
        EXPECT_EQ(client->total_bytes, core.total_bytes);
        EXPECT_EQ(client->speed, core.speed);
        EXPECT_EQ(client->error_message, core.error_message);
        EXPECT_EQ(client->status, core.status == TaskStatus::Downloading
                                      ? TaskStatus::Downloading
                                      : core.status);
        EXPECT_EQ(wire.at("completedLength").get<std::string>(), "40");
        EXPECT_EQ(wire.at("errorMessage").get<std::string>(), core.error_message);
        EXPECT_EQ(wire.at("status").get<std::string>(),
                  falcon::daemon::rpc::detail::rpc_status_from_task(core));
    }
}

#ifdef FALCON_HAS_SQLITE3
TEST(DownloadTaskSnapshotTest, StoredHistoryUsesTheSameCoreRpcProjection) {
    falcon::daemon::TaskRecord record;
    record.id = 92;
    record.url = "https://example.test/history.bin";
    record.output_path = "history.bin";
    record.status = TaskStatus::Failed;
    record.progress = 0.375;
    record.total_bytes = 800;
    record.downloaded_bytes = 300;
    record.speed = 12;
    record.error_message = "history source failed";

    const auto stored = falcon::daemon::application::task_snapshot_from_record(
        record, "snapshot-node");
    TaskSnapshot live;
    live.key = {"snapshot-node", record.id};
    live.url = record.url;
    live.output_path = record.output_path;
    live.status = record.status;
    live.priority = falcon::TaskPriority::Normal;
    live.progress = static_cast<float>(record.progress);
    live.total_bytes = record.total_bytes;
    live.downloaded_bytes = record.downloaded_bytes;
    live.speed = record.speed;
    live.error_message = record.error_message;

    const auto stored_json = task_to_status_json(stored);
    const auto live_json = task_to_status_json(live);
    EXPECT_EQ(stored_json, live_json);
}
#endif


} // namespace
