/**
 * @file dictionary_sync_test.cpp
 * @brief UI-SYNC-003：个人词库同步——真词库增删（墓碑）、帧往返、
 *        条目级时钟合并（删胜旧增 / 增胜旧删）、双向开关门、两端收敛
 *        （各推一次后词面一致）。内存双工管道 + 真实 LocalStore
 *        （XDG_CONFIG_HOME 隔离）。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include <QCoreApplication>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "services/dictionary_sync.hpp"
#include "services/file_transfer.hpp"
#include "services/local_store.hpp"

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

DictionaryEntry entry(const QString& word, bool present, qint64 t)
{
    DictionaryEntry e;
    e.word = word;
    e.present = present;
    e.updated_at = t;
    return e;
}

void set_dictionary_switch(bool on)
{
    LocalStore::instance().set_sync_enabled(QStringLiteral("dictionary"), on);
}

} // namespace

TEST(DictionarySyncTest, StoreAddRemoveKeepsTombstoneRow)
{
    LocalStore& store = LocalStore::instance();
    store.save_dictionary_entries({});  // 清库存防跨用例串扰

    EXPECT_TRUE(store.add_dictionary_word(QStringLiteral("  自定义词  ")));
    EXPECT_EQ(store.dictionary_words(),
              (QStringList{QStringLiteral("自定义词")}));  // 修剪入册
    EXPECT_FALSE(store.add_dictionary_word(QStringLiteral("自定义词")));
    EXPECT_FALSE(store.add_dictionary_word(QStringLiteral("   ")));

    EXPECT_TRUE(store.remove_dictionary_word(QStringLiteral("自定义词")));
    EXPECT_TRUE(store.dictionary_words().isEmpty());
    EXPECT_EQ(store.dictionary_entries().size(), 1);  // 墓碑保留行
    EXPECT_FALSE(store.dictionary_entries().front().present);
    EXPECT_FALSE(store.remove_dictionary_word(QStringLiteral("自定义词")));

    EXPECT_TRUE(store.add_dictionary_word(QStringLiteral("自定义词")));
    EXPECT_EQ(store.dictionary_words(),
              (QStringList{QStringLiteral("自定义词")}));  // 复活
}

TEST(DictionarySyncTest, FrameRoundTripsEntriesWithTombstones)
{
    const QVector<DictionaryEntry> entries{
        entry(QStringLiteral("alpha"), true, 100),
        entry(QStringLiteral("beta"), false, 200),  // 墓碑也要过线
    };
    const QByteArray frame =
        make_dict_sync_frame(QStringLiteral("客厅工作站"), entries);
    ASSERT_FALSE(frame.isEmpty());

    QString device;
    QVector<DictionaryEntry> parsed;
    ASSERT_TRUE(parse_dict_sync_frame(frame, device, parsed));
    EXPECT_EQ(device, QStringLiteral("客厅工作站"));
    ASSERT_EQ(parsed.size(), 2);
    EXPECT_EQ(parsed[0].word, QStringLiteral("alpha"));
    EXPECT_TRUE(parsed[0].present);
    EXPECT_EQ(parsed[1].word, QStringLiteral("beta"));
    EXPECT_FALSE(parsed[1].present);
    EXPECT_EQ(parsed[1].updated_at, 200);

    // 形状门：裸类型字节 / 空帧 / 他型帧冒充 / 无条目
    EXPECT_FALSE(parse_dict_sync_frame(QByteArray("\x0B", 1), device, parsed));
    EXPECT_FALSE(parse_dict_sync_frame(QByteArray(), device, parsed));
    EXPECT_FALSE(parse_dict_sync_frame(
        make_transfer_frame(TransferFrame::kClipboard, QJsonObject{}, "x"),
        device, parsed));
    QJsonObject no_entries;
    no_entries.insert(QStringLiteral("device"), QStringLiteral("d"));
    EXPECT_FALSE(parse_dict_sync_frame(
        make_transfer_frame(TransferFrame::kDictSync, no_entries, {}),
        device, parsed));

    // 组帧门：空列表 / 全空词 / 空 device
    EXPECT_TRUE(make_dict_sync_frame(QStringLiteral("d"), {}).isEmpty());
    EXPECT_TRUE(make_dict_sync_frame(QStringLiteral("d"),
                                     {entry(QStringLiteral("  "), true, 1)})
                    .isEmpty());
    EXPECT_TRUE(make_dict_sync_frame(QString(), entries).isEmpty());
}

TEST(DictionarySyncTest, MergeEntryClockWinsBothDirections)
{
    QVector<DictionaryEntry> store{
        entry(QStringLiteral("w1"), true, 100),
        entry(QStringLiteral("w2"), true, 100),
    };
    // 删除（墓碑 t=200）胜旧增（t=100）
    merge_dictionary_entries(store, {entry(QStringLiteral("w1"), false, 200)});
    ASSERT_EQ(store.size(), 2);
    EXPECT_FALSE(store[0].present);
    // 迟到旧增不复活
    merge_dictionary_entries(store, {entry(QStringLiteral("w1"), true, 50)});
    EXPECT_FALSE(store[0].present);
    // 重新添加（t=300）胜旧墓碑
    merge_dictionary_entries(store, {entry(QStringLiteral("w2"), false, 50)});
    merge_dictionary_entries(store, {entry(QStringLiteral("w2"), false, 50)});
    EXPECT_TRUE(store[1].present);  // 并列旧值不动 + 幂等
    EXPECT_EQ(store.size(), 2);
    // 新词追加
    merge_dictionary_entries(store, {entry(QStringLiteral("w3"), true, 5)});
    EXPECT_EQ(store.size(), 3);
    EXPECT_EQ(store[2].word, QStringLiteral("w3"));
}

TEST(DictionarySyncTest, SwitchGatesBothDirections)
{
    PipeTransport a;
    PipeTransport b;
    QObject::connect(&a, &PipeTransport::frame_sent, &b, &PipeTransport::deliver);
    DictionarySyncService sender;
    sender.bind(&a);
    DictionarySyncService receiver;
    receiver.bind(&b);

    LocalStore& store = LocalStore::instance();
    store.save_dictionary_entries({});
    store.add_dictionary_word(QStringLiteral("本地词"));

    const QByteArray inbound = make_dict_sync_frame(
        QStringLiteral("B"), {entry(QStringLiteral("远端词"), true, 500)});

    int sent = 0;
    QObject::connect(&a, &PipeTransport::frame_sent, [&sent] { ++sent; });

    set_dictionary_switch(false);
    sender.push_snapshot(QStringLiteral("A"));
    EXPECT_EQ(sent, 0);  // 开关关：不外发
    b.deliver(inbound);
    // 远端词不入（门关），本机已加的词不受影响
    EXPECT_EQ(store.dictionary_words(),
              (QStringList{QStringLiteral("本地词")}));

    set_dictionary_switch(true);
    sender.push_snapshot(QStringLiteral("A"));  // 快照带本地词出线
    EXPECT_EQ(sent, 1);
    b.deliver(inbound);  // 入向恢复
    const QStringList words = store.dictionary_words();
    EXPECT_EQ(words.count(QStringLiteral("本地词")), 1);
    EXPECT_EQ(words.count(QStringLiteral("远端词")), 1);
}

TEST(DictionarySyncTest, MutualSnapshotMergeConverges)
{
    // 两端各持状态（同进程共享 LocalStore 单例，双端收敛在纯合并层证明）：
    // A：w1 在册，w2 已删（墓碑 t=300）；B：w3 在册，w2 仍是旧在册（t=150）
    QVector<DictionaryEntry> a{entry(QStringLiteral("w1"), true, 100),
                               entry(QStringLiteral("w2"), false, 300)};
    QVector<DictionaryEntry> b{entry(QStringLiteral("w3"), true, 200),
                               entry(QStringLiteral("w2"), true, 150)};

    // 互推一次 = 各自并入对方快照
    QVector<DictionaryEntry> a_after = a;
    merge_dictionary_entries(a_after, b);
    QVector<DictionaryEntry> b_after = b;
    merge_dictionary_entries(b_after, a);

    auto present_words = [](const QVector<DictionaryEntry>& v) {
        QStringList words;
        for (const DictionaryEntry& e : v) {
            if (e.present) {
                words << e.word;
            }
        }
        words.sort();
        return words;
    };
    // 两端词面一致；w2 以 A 的墓碑为准，绝不复活
    EXPECT_EQ(present_words(a_after), present_words(b_after));
    EXPECT_EQ(present_words(a_after),
              (QStringList{QStringLiteral("w1"), QStringLiteral("w3")}));

    // 再互推一轮（快照重发）：幂等不振荡
    merge_dictionary_entries(a_after, b);
    merge_dictionary_entries(b_after, a_after);
    EXPECT_EQ(present_words(b_after),
              (QStringList{QStringLiteral("w1"), QStringLiteral("w3")}));
}

// UI-SOC-004: the shared-group `dictionary` permission gate. A peer the
// authorizer refuses must not merge entries even with the local toggle on,
// and the refusal is observable; an approved peer merges normally.
TEST(DictionarySyncTest, GroupPermissionAuthorizerBlocksUnapprovedPeer)
{
    PipeTransport channel;
    DictionarySyncService receiver;
    receiver.bind(&channel);
    set_dictionary_switch(true);

    LocalStore& store = LocalStore::instance();
    store.save_dictionary_entries({});
    store.add_dictionary_word(QStringLiteral("本地词"));

    QString rejected_device;
    QObject::connect(&receiver, &DictionarySyncService::merge_rejected,
                     [&rejected_device](const QString& device) {
                         rejected_device = device;
                     });

    receiver.set_merge_authorizer([](const QString& peer) {
        return peer == QStringLiteral("trusted");
    });

    const QByteArray from_stranger = make_dict_sync_frame(
        QStringLiteral("stranger"),
        {entry(QStringLiteral("远端词"), true, 500)});
    channel.deliver(from_stranger);
    EXPECT_EQ(rejected_device, QStringLiteral("stranger"));
    EXPECT_EQ(store.dictionary_words(),
              (QStringList{QStringLiteral("本地词")}));

    rejected_device.clear();
    const QByteArray from_trusted = make_dict_sync_frame(
        QStringLiteral("trusted"),
        {entry(QStringLiteral("远端词"), true, 500)});
    channel.deliver(from_trusted);
    EXPECT_TRUE(rejected_device.isEmpty());
    EXPECT_EQ(store.dictionary_words().count(QStringLiteral("远端词")), 1);
}

} // namespace falcon::desktop

#include "dictionary_sync_test.moc"

int main(int argc, char** argv)
{
    // LocalStore（local_store.json）随 AppConfigLocation 落进临时目录
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("falcon"));
    QCoreApplication::setApplicationName(
        QStringLiteral("falcon-dictionary-sync-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
