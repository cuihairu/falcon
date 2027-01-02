// Falcon JSON → TaskSnapshot/GlobalStats 转换层单元测试（纯函数，无 IO）

#include "rpc/rpc_snapshots.hpp"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

namespace {

using json = nlohmann::json;
using falcon::daemon::rpc::TaskSnapshot;
using falcon::daemon::rpc::snapshot_from_status_json;
using falcon::daemon::rpc::task_state_from_rpc_json;
using falcon::daemon::rpc::snapshots_from_status_array;
using falcon::daemon::rpc::stats_from_global_stat_json;
using falcon::daemon::rpc::task_id_from_gid;
using falcon::daemon::rpc::task_status_from_rpc_string;

TEST(RpcTaskStateContract, ParsesLargeCountersAndPreservesMissingVsZero) {
    json status = {{"gid", "0000000000000001"}, {"status", "active"},
                   {"totalLength", "18446744073709551615"},
                   {"completedLength", "0"}, {"downloadSpeed", "17"},
                   {"numSeeders", "0"}};
    auto state = task_state_from_rpc_json(status);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->total_bytes, UINT64_MAX);
    ASSERT_TRUE(state->peer_count);
    EXPECT_EQ(*state->peer_count, 0u);
    status.erase("numSeeders");
    state = task_state_from_rpc_json(status);
    ASSERT_TRUE(state);
    EXPECT_FALSE(state->peer_count);
}

TEST(RpcTaskStateContract, RejectsOverflowAndUnknownState) {
    json status = {{"gid", "1"}, {"status", "active"},
                   {"totalLength", "18446744073709551616"}};
    EXPECT_FALSE(task_state_from_rpc_json(status));
    status["totalLength"] = "0";
    status["status"] = "mystery";
    EXPECT_FALSE(task_state_from_rpc_json(status));
}

json make_status() {
    return json{
        {"gid", "000000000000002a"},
        {"status", "active"},
        {"priority", 2},
        {"totalLength", "1000"},
        {"completedLength", "250"},
        {"downloadSpeed", "512"},
        {"errorMessage", ""},
        {"files", json::array({json{
            {"path", "/downloads/file.bin"},
            {"length", "1000"},
            {"completedLength", "250"},
            {"selected", "true"},
            {"uris", json::array({json{{"uri", "http://example.com/file.bin"},
                                       {"status", "used"}}})},
        }})},
    };
}

TEST(RpcSnapshotsTest, ParsesFullStatusObject) {
    auto snap = snapshot_from_status_json(make_status());
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->id, 42u);
    EXPECT_EQ(snap->status, falcon::TaskStatus::Downloading);
    EXPECT_EQ(snap->url, "http://example.com/file.bin");
    EXPECT_EQ(snap->output_path, "/downloads/file.bin");
    EXPECT_EQ(snap->total_bytes, 1000u);
    EXPECT_EQ(snap->downloaded_bytes, 250u);
    EXPECT_EQ(snap->speed, 512u);
    EXPECT_DOUBLE_EQ(snap->progress, 0.25);
    EXPECT_EQ(snap->priority, falcon::TaskPriority::High);
    EXPECT_FALSE(snap->is_finished());
}

TEST(RpcSnapshotsTest, MapsAllRpcStatusStrings) {
    EXPECT_EQ(task_status_from_rpc_string("active"), falcon::TaskStatus::Downloading);
    EXPECT_EQ(task_status_from_rpc_string("waiting"), falcon::TaskStatus::Pending);
    EXPECT_EQ(task_status_from_rpc_string("paused"), falcon::TaskStatus::Paused);
    EXPECT_EQ(task_status_from_rpc_string("complete"), falcon::TaskStatus::Completed);
    EXPECT_EQ(task_status_from_rpc_string("error"), falcon::TaskStatus::Failed);
    EXPECT_EQ(task_status_from_rpc_string("removed"), falcon::TaskStatus::Cancelled);
    EXPECT_FALSE(task_status_from_rpc_string("bogus").has_value());
}

TEST(RpcSnapshotsTest, CompletedWithoutProgressDataIsFull) {
    auto status = make_status();
    status["status"] = "complete";
    status["completedLength"] = "1000";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    EXPECT_DOUBLE_EQ(snap->progress, 1.0);
    EXPECT_TRUE(snap->is_finished());

    // complete 但长度为 0（未知大小）也应显示完成
    status["totalLength"] = "0";
    status["completedLength"] = "0";
    snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    EXPECT_DOUBLE_EQ(snap->progress, 1.0);
}

TEST(RpcSnapshotsTest, ErrorStatusCarriesMessage) {
    auto status = make_status();
    status["status"] = "error";
    status["errorMessage"] = "host unreachable";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->status, falcon::TaskStatus::Failed);
    EXPECT_EQ(snap->error_message, "host unreachable");
    EXPECT_TRUE(snap->is_finished());
}

TEST(RpcSnapshotsTest, RejectsMalformedObjects) {
    EXPECT_FALSE(snapshot_from_status_json(json::array()).has_value());
    EXPECT_FALSE(snapshot_from_status_json(json{{"status", "active"}}).has_value());
    EXPECT_FALSE(snapshot_from_status_json(json{{"gid", "zzzz", "status", "active"}}).has_value());

    auto bad_status = make_status();
    bad_status["status"] = "???";
    EXPECT_FALSE(snapshot_from_status_json(bad_status).has_value());
}

TEST(RpcSnapshotsTest, ParsesArraysAndSkipsBadEntries) {
    auto good = make_status();
    auto arr = json::array({good, json{{"gid", "no-status"}}, "garbage"});
    auto snaps = snapshots_from_status_array(arr);
    ASSERT_EQ(snaps.size(), 1u);
    EXPECT_EQ(snaps[0].id, 42u);

    // 非数组输入 → 空列表
    EXPECT_TRUE(snapshots_from_status_array(json::object()).empty());
}

TEST(RpcSnapshotsTest, ToleratesNumericAndEmptyFields) {
    auto status = make_status();
    status["totalLength"] = 4096;       // 数字而非字符串
    status["completedLength"] = nullptr; // 缺失按 0
    status["downloadSpeed"] = "";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->total_bytes, 4096u);
    EXPECT_EQ(snap->downloaded_bytes, 0u);
    EXPECT_EQ(snap->speed, 0u);
}

// 字符串字段的非数字形态：完全非数字（stoull 抛 invalid_argument）
// 按异常回退 0；前导数字后缀垃圾按 stoull 截断语义取前导值
TEST(RpcSnapshotsTest, NonNumericStringFieldsFallBackToZero) {
    auto status = make_status();
    status["totalLength"] = "abc";
    status["completedLength"] = "12abc";
    status["downloadSpeed"] = "xyz";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->total_bytes, 0u);
    EXPECT_EQ(snap->downloaded_bytes, 12u);
    EXPECT_EQ(snap->speed, 0u);
}

TEST(RpcSnapshotsTest, ParsesGlobalStat) {
    auto stats = stats_from_global_stat_json(json{
        {"downloadSpeed", "2048"},
        {"numActive", "2"},
        {"numWaiting", "5"},
        {"numStopped", "11"},
    });
    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->download_speed, 2048u);
    EXPECT_EQ(stats->active_tasks, 2u);
    EXPECT_EQ(stats->waiting_tasks, 5u);
    EXPECT_EQ(stats->stopped_tasks, 11u);
    EXPECT_EQ(stats->total_tasks(), 18u);

    EXPECT_FALSE(stats_from_global_stat_json(json::array()).has_value());

    // 空对象合法：字段缺失按 0
    auto empty = stats_from_global_stat_json(json::object());
    ASSERT_TRUE(empty.has_value());
    EXPECT_EQ(empty->total_tasks(), 0u);
}

TEST(RpcSnapshotsTest, ParsesGidForms) {
    EXPECT_EQ(task_id_from_gid("00000000000000ff"), falcon::TaskId{255});
    EXPECT_EQ(task_id_from_gid("ff"), falcon::TaskId{255});
    EXPECT_EQ(task_id_from_gid("0xFF"), falcon::TaskId{255});
    EXPECT_FALSE(task_id_from_gid("0000000000000000").has_value());
    EXPECT_FALSE(task_id_from_gid("12345678901234567").has_value()); // >16 位
    EXPECT_FALSE(task_id_from_gid("xyz").has_value());
    EXPECT_FALSE(task_id_from_gid("").has_value());
}

// tellStatus 精简视图可能没有 files/uris——url 从扩展字段回退，
// output_path 无可回退来源按空串解析（快照其余字段照常生成）
TEST(RpcSnapshotsTest, FallsBackToUrlExtensionWithoutFiles) {
    auto status = make_status();
    status.erase("files");
    status["url"] = "http://example.com/file.bin";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->url, "http://example.com/file.bin");
    EXPECT_EQ(snap->output_path, "");
    EXPECT_EQ(snap->id, 42u);
    EXPECT_EQ(snap->status, falcon::TaskStatus::Downloading);
}

} // namespace

// Falcon 扩展做种字段：seededSeconds(数字)/seedingActive(布尔)/
// seedStopReason(字符串) 原样读入快照（非 BT 缺省为零/空）。
TEST(RpcSnapshotsTest, ParsesSeedMetricExtensionFields) {
    auto status = make_status();
    status["seedUploadedBytes"] = "7777";
    status["uploadSpeed"] = "904";
    status["uploadActive"] = true;
    status["seedDownloadedBytes"] = "8888";
    status["seedTotalSize"] = "9999";
    status["seededSeconds"] = 12.5;
    status["seedingActive"] = true;
    status["seedStopReason"] = "stop-seeding";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->seed_uploaded_bytes, 7777u);
    EXPECT_EQ(snap->upload_speed, 904u);
    EXPECT_TRUE(snap->upload_active);
    EXPECT_EQ(snap->seed_downloaded_bytes, 8888u);
    EXPECT_EQ(snap->seed_total_size, 9999u);
    EXPECT_EQ(snap->seeded_seconds, 12.5);
    EXPECT_TRUE(snap->seeding_active);
    EXPECT_EQ(snap->seed_stop_reason, "stop-seeding");
}

// 做种字段类型不符：seededSeconds 字符串 / seedingActive 数字 /
// seedStopReason 非字符串 → 保持默认值（零/空），不抛。
TEST(RpcSnapshotsTest, SeedMetricFieldsWrongTypesKeepDefaults) {
    auto status = make_status();
    status["seededSeconds"] = "not-a-number";
    status["seedingActive"] = 1;
    status["seedStopReason"] = 42;
    status["uploadSpeed"] = "not-a-number";
    status["uploadActive"] = 1;
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    EXPECT_EQ(snap->seeded_seconds, 0.0);
    EXPECT_FALSE(snap->seeding_active);
    EXPECT_TRUE(snap->seed_stop_reason.empty());
    EXPECT_EQ(snap->upload_speed, 0u);
    EXPECT_FALSE(snap->upload_active);
}

// Falcon 扩展字段 completedAt：字符串 epoch 秒 → 快照 completed_at
// （todo UI-DL-002；桌面「完成时间」列数据源）
TEST(RpcSnapshotsTest, CompletedAtParsesFromExtensionField) {
    auto status = make_status();
    status["completedAt"] = "1764730000";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    ASSERT_TRUE(snap->completed_at.has_value());
    EXPECT_EQ(*snap->completed_at, 1764730000u);
}

// 旧版 daemon 无 completedAt 字段 → unset（UI 显示空值）；
// 0 值与非法字符串同样按 unset 收口
TEST(RpcSnapshotsTest, CompletedAtAbsentOrInvalidMeansUnset) {
    auto snap = snapshot_from_status_json(make_status());
    ASSERT_TRUE(snap.has_value());
    EXPECT_FALSE(snap->completed_at.has_value());

    auto zero = make_status();
    zero["completedAt"] = "0";
    auto zero_snap = snapshot_from_status_json(zero);
    ASSERT_TRUE(zero_snap.has_value());
    EXPECT_FALSE(zero_snap->completed_at.has_value());

    auto garbage = make_status();
    garbage["completedAt"] = "not-a-number";
    auto garbage_snap = snapshot_from_status_json(garbage);
    ASSERT_TRUE(garbage_snap.has_value());
    EXPECT_FALSE(garbage_snap->completed_at.has_value());
}

// Falcon 扩展节点计数字段（todo UI-DL-004）：numSeeders/connections
// 字符串形式（与 aria2 数字字符串化约定一致）→ 快照可空计数
TEST(RpcSnapshotsTest, PeerCountFieldsParseFromExtensionFields) {
    auto status = make_status();
    status["numSeeders"] = "3";
    status["connections"] = "10";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    ASSERT_TRUE(snap->num_seeders.has_value());
    EXPECT_EQ(*snap->num_seeders, 3u);
    ASSERT_TRUE(snap->num_connections.has_value());
    EXPECT_EQ(*snap->num_connections, 10u);
}

// 来源细分节点计数字段（todo UI-FIND-002）：dhtNodes/trackerNodes/
// pexNodes 字符串/数字双形态 → 快照可空计数；缺失 = unset（未知来源
// 显示空值）
TEST(RpcSnapshotsTest, PeerSourceFieldsParseAndStayUnsetWhenAbsent) {
    auto status = make_status();
    status["dhtNodes"] = "6";
    status["trackerNodes"] = 4;
    status["pexNodes"] = "1";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    ASSERT_TRUE(snap->num_dht.has_value());
    EXPECT_EQ(*snap->num_dht, 6u);
    ASSERT_TRUE(snap->num_tracker.has_value());
    EXPECT_EQ(*snap->num_tracker, 4u);
    ASSERT_TRUE(snap->num_pex.has_value());
    EXPECT_EQ(*snap->num_pex, 1u);

    auto absent = make_status();
    auto absent_snap = snapshot_from_status_json(absent);
    ASSERT_TRUE(absent_snap.has_value());
    EXPECT_FALSE(absent_snap->num_dht.has_value());
    EXPECT_FALSE(absent_snap->num_tracker.has_value());
    EXPECT_FALSE(absent_snap->num_pex.has_value());

    auto garbage = make_status();
    garbage["pexNodes"] = "not-a-number";
    auto garbage_snap = snapshot_from_status_json(garbage);
    ASSERT_TRUE(garbage_snap.has_value());
    EXPECT_FALSE(garbage_snap->num_pex.has_value());
}

// 0 是真实计数（已连接但无可用种子）→ 有值，不与缺失混淆
TEST(RpcSnapshotsTest, PeerCountZeroIsAPresentCount) {
    auto status = make_status();
    status["numSeeders"] = 0;
    status["connections"] = "0";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    ASSERT_TRUE(snap->num_seeders.has_value());
    EXPECT_EQ(*snap->num_seeders, 0u);
    ASSERT_TRUE(snap->num_connections.has_value());
    EXPECT_EQ(*snap->num_connections, 0u);
}

// 缺失（单源协议/旧 daemon）/ 非法字符串 / 负数 → unset（UI 显示空值）
TEST(RpcSnapshotsTest, PeerCountFieldsAbsentOrInvalidMeansUnset) {
    auto snap = snapshot_from_status_json(make_status());
    ASSERT_TRUE(snap.has_value());
    EXPECT_FALSE(snap->num_seeders.has_value());
    EXPECT_FALSE(snap->num_connections.has_value());

    auto garbage = make_status();
    garbage["numSeeders"] = "not-a-number";
    auto garbage_snap = snapshot_from_status_json(garbage);
    ASSERT_TRUE(garbage_snap.has_value());
    EXPECT_FALSE(garbage_snap->num_seeders.has_value());

    auto negative = make_status();
    negative["connections"] = -1;
    auto negative_snap = snapshot_from_status_json(negative);
    ASSERT_TRUE(negative_snap.has_value());
    EXPECT_FALSE(negative_snap->num_connections.has_value());
}

// Falcon 扩展校验字段组：进行中和终态均可读入，旧 daemon 缺省时保持 unset
TEST(RpcSnapshotsTest, VerificationFieldsParseFromExtensionFields) {
    auto status = make_status();
    status["verificationAlgorithm"] = "sha-256";
    status["verificationExpected"] = "aa11";
    status["verificationCalculated"] = "bb22";
    status["verificationStatus"] = "passed";
    auto snap = snapshot_from_status_json(status);
    ASSERT_TRUE(snap.has_value());
    ASSERT_TRUE(snap->verification.has_value());
    EXPECT_EQ(snap->verification->algorithm, "sha-256");
    EXPECT_EQ(snap->verification->expected, "aa11");
    EXPECT_EQ(snap->verification->calculated, "bb22");
    EXPECT_EQ(snap->verification->status,
              TaskSnapshot::VerificationSnapshot::Status::Passed);

    status["verificationStatus"] = "failed";
    auto failed = snapshot_from_status_json(status);
    ASSERT_TRUE(failed.has_value());
    ASSERT_TRUE(failed->verification.has_value());
    EXPECT_EQ(failed->verification->status,
              TaskSnapshot::VerificationSnapshot::Status::Failed);

    status["verificationStatus"] = "in_progress";
    status.erase("verificationCalculated");
    auto in_progress = snapshot_from_status_json(status);
    ASSERT_TRUE(in_progress.has_value());
    ASSERT_TRUE(in_progress->verification.has_value());
    EXPECT_EQ(in_progress->verification->status,
              TaskSnapshot::VerificationSnapshot::Status::InProgress);
    EXPECT_TRUE(in_progress->verification->calculated.empty());
}

// 缺失（无校验源协议/旧 daemon）或 status 非法 → 整组 unset
TEST(RpcSnapshotsTest, VerificationFieldsAbsentOrInvalidMeansUnset) {
    auto snap = snapshot_from_status_json(make_status());
    ASSERT_TRUE(snap.has_value());
    EXPECT_FALSE(snap->verification.has_value());

    auto garbage = make_status();
    garbage["verificationStatus"] = "maybe";
    auto garbage_snap = snapshot_from_status_json(garbage);
    ASSERT_TRUE(garbage_snap.has_value());
    EXPECT_FALSE(garbage_snap->verification.has_value());
}

// ---------------------------------------------------------------------------
// task_to_status_json（引擎侧序列化，json_rpc_server_detail.hpp 内联函数）
// ---------------------------------------------------------------------------

#include "rpc/json_rpc_server_detail.hpp"

#include <chrono>
#include <memory>

TEST(RpcSnapshotsTest, EngineStatusJsonWritesCompletedAtOnceFinished) {
    falcon::DownloadOptions options;
    const auto task = std::make_shared<falcon::DownloadTask>(
        0x2a, "http://example.com/done.bin", options);
    const auto before = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    task->set_status(falcon::TaskStatus::Completed);

    const json out = falcon::daemon::rpc::detail::task_to_status_json(
        task->snapshot(falcon::NodeId{}));
    ASSERT_TRUE(out.contains("completedAt"));
    const auto epoch = std::stoull(out["completedAt"].get<std::string>());
    EXPECT_GE(epoch, before);
    EXPECT_LE(epoch, before + 5);
}

TEST(RpcSnapshotsTest, EngineStatusJsonOmitsCompletedAtWhenUnfinished) {
    falcon::DownloadOptions options;
    const auto task = std::make_shared<falcon::DownloadTask>(
        0x2b, "http://example.com/active.bin", options);
    task->set_status(falcon::TaskStatus::Downloading);

    const json out = falcon::daemon::rpc::detail::task_to_status_json(
        task->snapshot(falcon::NodeId{}));
    EXPECT_FALSE(out.contains("completedAt"));
}

// 引擎任务已发布节点计数（todo UI-DL-004）→ tellStatus 写出
// numSeeders/connections（RPC 同名字段，字符串化形式）
TEST(RpcSnapshotsTest, EngineStatusJsonWritesPeerCountsWhenPublished) {
    falcon::DownloadOptions options;
    const auto task = std::make_shared<falcon::DownloadTask>(
        0x2c, "magnet:?xt=urn:btih:abc", options);
    task->set_status(falcon::TaskStatus::Downloading);

    falcon::PeerCounts peers;
    peers.seeders = 3;
    peers.connections = 10;
    task->update_peer_counts(peers);

    const json out = falcon::daemon::rpc::detail::task_to_status_json(
        task->snapshot(falcon::NodeId{}));
    ASSERT_TRUE(out.contains("numSeeders"));
    EXPECT_EQ(out["numSeeders"].get<std::string>(), "3");
    ASSERT_TRUE(out.contains("connections"));
    EXPECT_EQ(out["connections"].get<std::string>(), "10");
}

// 单源协议（HTTP/FTP）从未发布 → 字段整体省略，桌面端区分「缺失」与 0
TEST(RpcSnapshotsTest, EngineStatusJsonOmitsPeerCountsWhenUnpublished) {
    falcon::DownloadOptions options;
    const auto task = std::make_shared<falcon::DownloadTask>(
        0x2d, "http://example.com/single.bin", options);
    task->set_status(falcon::TaskStatus::Downloading);

    const json out = falcon::daemon::rpc::detail::task_to_status_json(
        task->snapshot(falcon::NodeId{}));
    EXPECT_FALSE(out.contains("numSeeders"));
    EXPECT_FALSE(out.contains("connections"));
}

// Real per-endpoint connection rows survive the daemon tellStatus roundtrip.
TEST(RpcSnapshotsTest, ConnectionRowsRoundtripThroughStatusJson) {
    falcon::DownloadOptions options;
    const auto task = std::make_shared<falcon::DownloadTask>(
        0x2e, "magnet:?xt=urn:btih:rows", options);
    task->set_status(falcon::TaskStatus::Downloading);

    falcon::PeerCounts peers;
    peers.seeders = 2;
    peers.connections = 2;
    peers.dht = 1;
    peers.connection_rows = {
        {"203.0.113.24:51413", "qBittorrent/4.6", "dht", "downloading",
         2048, 512, 65536, 1024, 0.75},
        {"udp://tracker.ubuntu.com:6969", "Tracker", "tracker", "active",
         0, 0, 0, 0, 0.0},
    };
    task->update_peer_counts(peers);

    const json out = falcon::daemon::rpc::detail::task_to_status_json(
        task->snapshot(falcon::NodeId{}));
    ASSERT_TRUE(out.contains("connectionRows"));
    const auto snap = falcon::daemon::rpc::snapshot_from_status_json(out);
    ASSERT_TRUE(snap.has_value());
    ASSERT_EQ(snap->connection_rows.size(), 2u);
    EXPECT_EQ(snap->connection_rows[0].endpoint, "203.0.113.24:51413");
    EXPECT_EQ(snap->connection_rows[0].client, "qBittorrent/4.6");
    EXPECT_EQ(snap->connection_rows[0].source, "dht");
    EXPECT_EQ(snap->connection_rows[0].down_speed, 2048u);
    EXPECT_DOUBLE_EQ(snap->connection_rows[0].progress, 0.75);
    EXPECT_EQ(snap->connection_rows[1].endpoint, "udp://tracker.ubuntu.com:6969");

    // Old daemons omit the field and decode to an empty vector.
    json legacy = out;
    legacy.erase("connectionRows");
    const auto old_snap = falcon::daemon::rpc::snapshot_from_status_json(legacy);
    ASSERT_TRUE(old_snap.has_value());
    EXPECT_TRUE(old_snap->connection_rows.empty());
}

// 引擎任务已发布校验结果（todo UI-DL-005）→ tellStatus 写出四字段组
TEST(RpcSnapshotsTest, EngineStatusJsonWritesVerificationWhenPublished) {
    falcon::DownloadOptions options;
    const auto task = std::make_shared<falcon::DownloadTask>(
        0x2e, "doc.meta4", options);
    task->set_status(falcon::TaskStatus::Downloading);

    falcon::VerificationInfo info;
    info.algorithm = "sha-256";
    info.expected_hash = "aa11";
    info.status = falcon::VerificationStatus::InProgress;
    task->update_verification(info);
    const json running = falcon::daemon::rpc::detail::task_to_status_json(
        task->snapshot(falcon::NodeId{}));
    EXPECT_EQ(running["verificationStatus"], "in_progress");
    EXPECT_FALSE(running.contains("verificationCalculated"));

    info.calculated_hash = "aa11";
    info.status = falcon::VerificationStatus::Passed;
    task->update_verification(info);
    task->set_status(falcon::TaskStatus::Completed);

    const json out = falcon::daemon::rpc::detail::task_to_status_json(
        task->snapshot(falcon::NodeId{}));
    ASSERT_TRUE(out.contains("verificationAlgorithm"));
    EXPECT_EQ(out["verificationAlgorithm"].get<std::string>(), "sha-256");
    ASSERT_TRUE(out.contains("verificationExpected"));
    EXPECT_EQ(out["verificationExpected"].get<std::string>(), "aa11");
    ASSERT_TRUE(out.contains("verificationCalculated"));
    EXPECT_EQ(out["verificationCalculated"].get<std::string>(), "aa11");
    ASSERT_TRUE(out.contains("verificationStatus"));
    EXPECT_EQ(out["verificationStatus"].get<std::string>(), "passed");
}

// 未发布校验结果 → 字段组整体省略（无校验源协议，UI 显示空值）
TEST(RpcSnapshotsTest, EngineStatusJsonOmitsVerificationWhenUnpublished) {
    falcon::DownloadOptions options;
    const auto task = std::make_shared<falcon::DownloadTask>(
        0x2f, "http://example.com/single.bin", options);
    task->set_status(falcon::TaskStatus::Downloading);

    const json out = falcon::daemon::rpc::detail::task_to_status_json(
        task->snapshot(falcon::NodeId{}));
    EXPECT_FALSE(out.contains("verificationAlgorithm"));
    EXPECT_FALSE(out.contains("verificationExpected"));
    EXPECT_FALSE(out.contains("verificationCalculated"));
    EXPECT_FALSE(out.contains("verificationStatus"));
}

// Cover remaining defensive branches: failed verification mapping, non-numeric
// global counters, invalid optional peer counts, and invalid task-state counters.
TEST(RpcSnapshotsTest, MapsFailedVerificationAndRejectsNonNumericDefensiveFields) {
    falcon::DownloadOptions options;
    const auto task = std::make_shared<falcon::DownloadTask>(
        0x31, "http://example.com/verify.bin", options);
    falcon::VerificationInfo verification;
    verification.status = falcon::VerificationStatus::Failed;
    verification.algorithm = "sha256";
    verification.expected_hash = "expected";
    verification.calculated_hash = "actual";
    task->update_verification(verification);
    const auto snap = falcon::daemon::rpc::snapshot_from_core_task(
        task->snapshot(falcon::NodeId{}));
    ASSERT_TRUE(snap.verification.has_value());
    EXPECT_EQ(snap.verification->status, TaskSnapshot::VerificationSnapshot::Status::Failed);
    EXPECT_EQ(snap.verification->algorithm, "sha256");
    EXPECT_EQ(snap.verification->expected, "expected");
    EXPECT_EQ(snap.verification->calculated, "actual");

    const auto stats = stats_from_global_stat_json(
        json{{"downloadSpeed", "not-a-number"}, {"numActive", "12"}});
    ASSERT_TRUE(stats.has_value());
    EXPECT_EQ(stats->download_speed, std::uint64_t{0});
    EXPECT_EQ(stats->active_tasks, std::size_t{12});

    const auto status = snapshot_from_status_json(
        json{{"gid", "0000000000000031"}, {"status", "active"},
             {"numSeeders", true}, {"connections", -1}});
    ASSERT_TRUE(status.has_value());
    EXPECT_FALSE(status->num_seeders.has_value());
    EXPECT_FALSE(status->num_connections.has_value());

    const auto invalid_counter = task_state_from_rpc_json(
        json{{"gid", "0000000000000031"}, {"status", "active"},
             {"totalLength", true}, {"completedLength", "0"},
             {"downloadSpeed", "0"}});
    EXPECT_FALSE(invalid_counter.has_value());
}

TEST(RpcSnapshotsTest, AcceptsSignedCountersAndRejectsNegativeValues) {
    const auto signed_ok = task_state_from_rpc_json(
        json{{"gid", "0000000000000032"}, {"status", "active"},
             {"totalLength", 4096}, {"completedLength", 128},
             {"downloadSpeed", 64}});
    ASSERT_TRUE(signed_ok.has_value());
    EXPECT_EQ(signed_ok->total_bytes, std::uint64_t{4096});
    EXPECT_EQ(signed_ok->completed_bytes, std::uint64_t{128});
    EXPECT_EQ(signed_ok->download_bytes_per_second, std::uint64_t{64});

    const auto signed_negative = task_state_from_rpc_json(
        json{{"gid", "0000000000000032"}, {"status", "active"},
             {"totalLength", -1}, {"completedLength", "0"},
             {"downloadSpeed", "0"}});
    EXPECT_FALSE(signed_negative.has_value());
}
