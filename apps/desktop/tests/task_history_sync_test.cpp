/**
 * @file task_history_sync_test.cpp
 * @brief UI-SYNC-002：跨设备下载记录同步——帧往返、合并去重（键
 *        (task_id, device)）、新者胜、来源设备分行、开关双向门、形状门。
 *        内存双工管道（incoming-only 纪律见 file_transfer_test），开关走
 *        真实 LocalStore（XDG_CONFIG_HOME 隔离）。纯合并用例零 Qt 事件。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include <QCoreApplication>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "services/file_transfer.hpp"
#include "services/local_store.hpp"
#include "services/task_history_sync.hpp"

namespace falcon::desktop {
namespace {

/// 内存双工：frame_received 只表示 incoming（绝不能 send_frame 直发它）
class PipeTransport : public TransferTransport
{
    Q_OBJECT
public:
    explicit PipeTransport(QObject* parent = nullptr)
        : TransferTransport(parent)
    {
    }
    void send_frame(const QByteArray& frame) override
    {
        emit frame_sent(frame);
    }

public slots:
    void deliver(const QByteArray& frame) { emit frame_received(frame); }

signals:
    void frame_sent(const QByteArray& frame);
};

SyncedDownloadRecord make_record(const QString& id, const QString& device,
                                 const QString& state, qint64 t)
{
    SyncedDownloadRecord record;
    record.task_id = id;
    record.device = device;
    record.name = QStringLiteral("ubuntu-24.04.iso");
    record.state = state;
    record.updated_at = t;
    return record;
}

void set_history_switch(bool on)
{
    LocalStore::instance().set_sync_enabled(QStringLiteral("download_history"),
                                            on);
}

} // namespace

TEST(TaskHistorySyncTest, FrameRoundTripsRecords)
{
    const QList<SyncedDownloadRecord> records{
        make_record("t1", QStringLiteral("书房 NAS"), QStringLiteral("active"),
                    1000),
        make_record(QStringLiteral("任务-二"), QStringLiteral("手机"),
                    QStringLiteral("complete"), 2000),
    };
    const QByteArray frame =
        make_task_sync_frame(QStringLiteral("客厅工作站"), records);
    ASSERT_FALSE(frame.isEmpty());

    QString device;
    QList<SyncedDownloadRecord> parsed;
    ASSERT_TRUE(parse_task_sync_frame(frame, device, parsed));
    EXPECT_EQ(device, QStringLiteral("客厅工作站"));
    ASSERT_EQ(parsed.size(), 2);
    EXPECT_EQ(parsed[0].task_id, QStringLiteral("t1"));
    EXPECT_EQ(parsed[0].device, QStringLiteral("客厅工作站"));  // 帧级来源标签
    EXPECT_EQ(parsed[0].state, QStringLiteral("active"));
    EXPECT_EQ(parsed[0].updated_at, 1000);
    EXPECT_EQ(parsed[1].task_id, QStringLiteral("任务-二"));
    EXPECT_EQ(parsed[1].updated_at, 2000);

    // 乱帧不真、kClipboard 帧不冒充 TASKSYNC
    EXPECT_FALSE(parse_task_sync_frame(QByteArray("\x0A", 1), device, parsed));
    EXPECT_FALSE(parse_task_sync_frame(
        make_transfer_frame(TransferFrame::kClipboard, QJsonObject{},
                            "x"),
        device, parsed));
}

TEST(TaskHistorySyncTest, MakeFrameDropsEmptyIdsAndCapTruncates)
{
    QList<SyncedDownloadRecord> records;
    records.append(make_record(QString(), QStringLiteral("a"),
                               QStringLiteral("active"), 1));
    records.append(make_record(QStringLiteral("real"), QStringLiteral("a"),
                               QStringLiteral("active"), 2));
    QString device;
    QList<SyncedDownloadRecord> parsed;
    ASSERT_TRUE(parse_task_sync_frame(
        make_task_sync_frame(QStringLiteral("d"), records), device, parsed));
    ASSERT_EQ(parsed.size(), 1);
    EXPECT_EQ(parsed.front().task_id, QStringLiteral("real"));

    // 空记录 / 空 device：不出帧
    EXPECT_TRUE(make_task_sync_frame(QStringLiteral("d"), {}).isEmpty());
    EXPECT_TRUE(make_task_sync_frame(
        QStringLiteral("d"), {make_record(QString(), QStringLiteral("a"),
                                          QStringLiteral("active"), 1)})
        .isEmpty());
    EXPECT_TRUE(make_task_sync_frame(QString(), records).isEmpty());

    // 超上限截断，先到先留
    QList<SyncedDownloadRecord> big;
    for (int i = 0; i < kTaskSyncMaxRecords + 5; ++i) {
        big.append(make_record(QString::number(i), QStringLiteral("a"),
                               QStringLiteral("active"), i));
    }
    parsed.clear();
    ASSERT_TRUE(parse_task_sync_frame(
        make_task_sync_frame(QStringLiteral("d"), big), device, parsed));
    EXPECT_EQ(parsed.size(), kTaskSyncMaxRecords);
    EXPECT_EQ(parsed.front().task_id, QStringLiteral("0"));
}

TEST(TaskHistorySyncTest, MergeDedupsSameKeyAndLatestWins)
{
    QList<SyncedDownloadRecord> store{
        make_record(QStringLiteral("t1"), QStringLiteral("A"),
                    QStringLiteral("active"), 100),
    };
    merge_synced_downloads(
        store, {make_record(QStringLiteral("t1"), QStringLiteral("A"),
                            QStringLiteral("complete"), 200)});
    ASSERT_EQ(store.size(), 1);  // 同键不重复
    EXPECT_EQ(store.front().state, QStringLiteral("complete"));
    EXPECT_EQ(store.front().updated_at, 200);

    // 旧帧迟到：不回潮
    merge_synced_downloads(
        store, {make_record(QStringLiteral("t1"), QStringLiteral("A"),
                            QStringLiteral("active"), 50)});
    EXPECT_EQ(store.front().state, QStringLiteral("complete"));

    // 重复推送幂等
    merge_synced_downloads(
        store, {make_record(QStringLiteral("t1"), QStringLiteral("A"),
                            QStringLiteral("complete"), 200)});
    EXPECT_EQ(store.size(), 1);
}

TEST(TaskHistorySyncTest, DifferentDevicesStaySeparateRows)
{
    QList<SyncedDownloadRecord> store;
    merge_synced_downloads(
        store, {make_record(QStringLiteral("t1"), QStringLiteral("A"),
                            QStringLiteral("active"), 100)});
    merge_synced_downloads(
        store, {make_record(QStringLiteral("t1"), QStringLiteral("B"),
                            QStringLiteral("active"), 100)});
    ASSERT_EQ(store.size(), 2);  // 同任务两设备 = 两行
    EXPECT_EQ(store[0].device, QStringLiteral("A"));
    EXPECT_EQ(store[1].device, QStringLiteral("B"));
}

TEST(TaskHistorySyncTest, SwitchGatesBothDirections)
{
    // 同进程用例共享同一 LocalStore 文件：先清库存防跨用例串扰
    LocalStore::instance().save_synced_downloads({});
    PipeTransport a;
    PipeTransport b;
    QObject::connect(&a, &PipeTransport::frame_sent, &b, &PipeTransport::deliver);
    DownloadHistorySyncService sender;
    sender.bind(&a);
    DownloadHistorySyncService receiver;
    receiver.bind(&b);

    const QList<SyncedDownloadRecord> local{
        make_record(QStringLiteral("t1"), QStringLiteral("A"),
                    QStringLiteral("active"), 100),
    };
    const QByteArray inbound = make_task_sync_frame(
        QStringLiteral("B"),
        {make_record(QStringLiteral("t9"), QStringLiteral("B"),
                     QStringLiteral("complete"), 500)});

    int sent = 0;
    QObject::connect(&a, &PipeTransport::frame_sent, [&sent] { ++sent; });

    set_history_switch(false);
    sender.push_records(QStringLiteral("A"), local);
    EXPECT_EQ(sent, 0);  // 开关关：不外发
    b.deliver(inbound);
    EXPECT_TRUE(LocalStore::instance().synced_downloads().isEmpty());  // 不合并

    set_history_switch(true);
    sender.push_records(QStringLiteral("A"), local);  // 出向过线进 b
    EXPECT_EQ(sent, 1);
    b.deliver(inbound);  // 入向恢复合并
    const QVector<SyncedDownloadRecord> stored =
        LocalStore::instance().synced_downloads();
    ASSERT_EQ(stored.size(), 2);  // 推来的 t1 + 注入的 t9
    bool has_pushed = false;
    bool has_injected = false;
    for (const SyncedDownloadRecord& record : stored) {
        has_pushed = has_pushed || record.task_id == QStringLiteral("t1");
        has_injected = has_injected || record.task_id == QStringLiteral("t9");
    }
    EXPECT_TRUE(has_pushed);
    EXPECT_TRUE(has_injected);
}

TEST(TaskHistorySyncTest, ReceiverMergesIntoStoreWithoutDupes)
{
    LocalStore::instance().save_synced_downloads({});  // 清库存防串扰
    PipeTransport b;
    DownloadHistorySyncService receiver;
    receiver.bind(&b);
    set_history_switch(true);

    int merged_emits = 0;
    QObject::connect(&receiver, &DownloadHistorySyncService::merged,
                     [&merged_emits] { ++merged_emits; });

    const QByteArray first = make_task_sync_frame(
        QStringLiteral("A"),
        {make_record(QStringLiteral("t1"), QStringLiteral("A"),
                     QStringLiteral("active"), 100),
         make_record(QStringLiteral("t2"), QStringLiteral("A"),
                     QStringLiteral("active"), 110)});
    const QByteArray again = make_task_sync_frame(
        QStringLiteral("A"),
        {make_record(QStringLiteral("t1"), QStringLiteral("A"),
                     QStringLiteral("complete"), 200)});

    b.deliver(first);
    b.deliver(again);  // 重推同任务：更新不新增
    ASSERT_EQ(merged_emits, 2);
    const QVector<SyncedDownloadRecord> stored =
        LocalStore::instance().synced_downloads();
    ASSERT_EQ(stored.size(), 2);
    for (const SyncedDownloadRecord& record : stored) {
        EXPECT_EQ(record.updated_at,
                  record.task_id == QStringLiteral("t1") ? 200 : 110);
    }
}

// UI-SOC-004: the shared-group `downloads` permission gate. A peer the
// authorizer refuses must not merge records even with the local toggle on,
// and the refusal is observable; an approved peer merges normally.
TEST(TaskHistorySyncTest, GroupPermissionAuthorizerBlocksUnapprovedPeer)
{
    LocalStore::instance().save_synced_downloads({});  // isolate the store
    PipeTransport channel;
    DownloadHistorySyncService receiver;
    receiver.bind(&channel);
    set_history_switch(true);

    QString rejected_device;
    QObject::connect(&receiver, &DownloadHistorySyncService::merge_rejected,
                     [&rejected_device](const QString& device) {
                         rejected_device = device;
                     });

    receiver.set_merge_authorizer([](const QString& peer) {
        return peer == QStringLiteral("trusted");
    });

    const QByteArray from_stranger = make_task_sync_frame(
        QStringLiteral("stranger"),
        {make_record(QStringLiteral("t1"), QStringLiteral("stranger"),
                     QStringLiteral("active"), 100)});
    channel.deliver(from_stranger);
    EXPECT_EQ(rejected_device, QStringLiteral("stranger"));
    EXPECT_TRUE(LocalStore::instance().synced_downloads().isEmpty());

    rejected_device.clear();
    const QByteArray from_trusted = make_task_sync_frame(
        QStringLiteral("trusted"),
        {make_record(QStringLiteral("t1"), QStringLiteral("trusted"),
                     QStringLiteral("active"), 100)});
    channel.deliver(from_trusted);
    EXPECT_TRUE(rejected_device.isEmpty());
    ASSERT_EQ(LocalStore::instance().synced_downloads().size(), 1);
    EXPECT_EQ(LocalStore::instance().synced_downloads().front().task_id,
              QStringLiteral("t1"));
}

} // namespace falcon::desktop

#include "task_history_sync_test.moc"

int main(int argc, char** argv)
{
    // LocalStore（local_store.json）随 AppConfigLocation 落进临时目录
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("falcon"));
    QCoreApplication::setApplicationName(
        QStringLiteral("falcon-task-history-sync-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
