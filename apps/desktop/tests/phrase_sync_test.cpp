/**
 * @file phrase_sync_test.cpp
 * @brief UI-SYNC-004：常用语同步——真库增/改/删（id 跨修改稳定）、帧
 *        往返、条目级时钟合并（改胜旧值 / 删胜旧改 / 增胜旧墓碑）、
 *        双向传播门（关闭不改本机数据）、两端收敛。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include <QCoreApplication>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "services/file_transfer.hpp"
#include "services/local_store.hpp"
#include "services/phrase_sync.hpp"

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

PhraseEntry entry(const QString& id, const QString& text, bool present,
                  qint64 t)
{
    PhraseEntry e;
    e.id = id;
    e.text = text;
    e.present = present;
    e.updated_at = t;
    return e;
}

void set_phrases_switch(bool on)
{
    LocalStore::instance().set_sync_enabled(QStringLiteral("phrases"), on);
}

} // namespace

TEST(PhraseSyncTest, StoreAddModifyRemoveLifecycle)
{
    LocalStore& store = LocalStore::instance();
    store.save_phrase_entries({});  // 清库存防跨用例串扰

    const QString id = store.add_phrase(QStringLiteral("  收到，马上看  "));
    EXPECT_FALSE(id.isEmpty());
    EXPECT_EQ(store.phrases(), (QStringList{QStringLiteral("收到，马上看")}));
    EXPECT_TRUE(store.add_phrase(QStringLiteral("   ")).isEmpty());  // 非法拒绝

    EXPECT_TRUE(store.modify_phrase(id, QStringLiteral("稍后回复您")));
    EXPECT_EQ(store.phrases(), (QStringList{QStringLiteral("稍后回复您")}));
    EXPECT_FALSE(store.modify_phrase(QStringLiteral("ph_none"), QStringLiteral("x")));

    EXPECT_TRUE(store.remove_phrase(id));
    EXPECT_TRUE(store.phrases().isEmpty());
    EXPECT_EQ(store.phrase_entries().size(), 1);  // 墓碑保留行
    EXPECT_FALSE(store.remove_phrase(id));
    EXPECT_FALSE(store.modify_phrase(id, QStringLiteral("复活改")));  // 已删不可改
}

TEST(PhraseSyncTest, FrameRoundTripsEntries)
{
    const QVector<PhraseEntry> entries{
        entry(QStringLiteral("ph_1"), QStringLiteral("你好"), true, 100),
        entry(QStringLiteral("ph_2"), QStringLiteral("已删短语"), false, 200),
    };
    const QByteArray frame =
        make_phrase_sync_frame(QStringLiteral("客厅工作站"), entries);
    ASSERT_FALSE(frame.isEmpty());

    QString device;
    QVector<PhraseEntry> parsed;
    ASSERT_TRUE(parse_phrase_sync_frame(frame, device, parsed));
    EXPECT_EQ(device, QStringLiteral("客厅工作站"));
    ASSERT_EQ(parsed.size(), 2);
    EXPECT_EQ(parsed[0].id, QStringLiteral("ph_1"));
    EXPECT_EQ(parsed[0].text, QStringLiteral("你好"));
    EXPECT_TRUE(parsed[0].present);
    EXPECT_EQ(parsed[1].id, QStringLiteral("ph_2"));
    EXPECT_FALSE(parsed[1].present);
    EXPECT_EQ(parsed[1].updated_at, 200);

    // 形状门：裸类型字节 / 空帧 / 他型冒充 / 无 entries
    EXPECT_FALSE(parse_phrase_sync_frame(QByteArray("\x0C", 1), device, parsed));
    EXPECT_FALSE(parse_phrase_sync_frame(QByteArray(), device, parsed));
    EXPECT_FALSE(parse_phrase_sync_frame(
        make_transfer_frame(TransferFrame::kDictSync, QJsonObject{}, "x"),
        device, parsed));
    QJsonObject no_entries;
    no_entries.insert(QStringLiteral("device"), QStringLiteral("d"));
    EXPECT_FALSE(parse_phrase_sync_frame(
        make_transfer_frame(TransferFrame::kPhraseSync, no_entries, {}),
        device, parsed));

    // 组帧门：空列表 / 全空 id / 空 device
    EXPECT_TRUE(make_phrase_sync_frame(QStringLiteral("d"), {}).isEmpty());
    EXPECT_TRUE(make_phrase_sync_frame(QStringLiteral("d"),
                                       {entry(QString(), QStringLiteral("x"),
                                              true, 1)})
                    .isEmpty());
    EXPECT_TRUE(make_phrase_sync_frame(QString(), entries).isEmpty());
}

TEST(PhraseSyncTest, MergeEntryClockWinsAllThreeOps)
{
    QVector<PhraseEntry> store{
        entry(QStringLiteral("a"), QStringLiteral("旧文"), true, 100),
        entry(QStringLiteral("b"), QStringLiteral("在用"), true, 100),
        entry(QStringLiteral("c"), QStringLiteral("保留"), true, 100),
    };
    // 改（t=200）胜旧值
    merge_phrase_entries(store, {entry(QStringLiteral("a"), QStringLiteral("新文"), true, 200)});
    EXPECT_EQ(store[0].text, QStringLiteral("新文"));
    // 迟到旧改不回潮
    merge_phrase_entries(store, {entry(QStringLiteral("a"), QStringLiteral("过期"), true, 50)});
    EXPECT_EQ(store[0].text, QStringLiteral("新文"));
    // 删（t=300）胜旧改
    merge_phrase_entries(store, {entry(QStringLiteral("b"), QStringLiteral("任意"), false, 300)});
    EXPECT_FALSE(store[1].present);
    // 迟到旧改不复活已删
    merge_phrase_entries(store, {entry(QStringLiteral("b"), QStringLiteral("迟到改"), true, 250)});
    EXPECT_FALSE(store[1].present);
    // 并列不动 + 幂等
    merge_phrase_entries(store, {entry(QStringLiteral("c"), QStringLiteral("保留"), true, 100)});
    EXPECT_EQ(store[2].text, QStringLiteral("保留"));
    EXPECT_EQ(store.size(), 3);
    // 新 id 追加
    merge_phrase_entries(store, {entry(QStringLiteral("d"), QStringLiteral("追加"), true, 5)});
    EXPECT_EQ(store.size(), 4);
}

TEST(PhraseSyncTest, SwitchGatesPropagationKeepsLocalData)
{
    PipeTransport a;
    PipeTransport b;
    QObject::connect(&a, &PipeTransport::frame_sent, &b, &PipeTransport::deliver);
    PhraseSyncService sender;
    sender.bind(&a);
    PhraseSyncService receiver;
    receiver.bind(&b);

    LocalStore& store = LocalStore::instance();
    store.save_phrase_entries({});
    const QString local_id = store.add_phrase(QStringLiteral("本机短语"));

    const QByteArray inbound = make_phrase_sync_frame(
        QStringLiteral("B"), {entry(QStringLiteral("pb"), QStringLiteral("远端短语"), true, 500)});

    int sent = 0;
    QObject::connect(&a, &PipeTransport::frame_sent, [&sent] { ++sent; });

    set_phrases_switch(false);
    sender.push_snapshot(QStringLiteral("A"));
    EXPECT_EQ(sent, 0);  // 关：不外发
    b.deliver(inbound);
    // 关：不入；**本机数据原样保留**（开关只是传播门）
    EXPECT_EQ(store.phrases(), (QStringList{QStringLiteral("本机短语")}));

    set_phrases_switch(true);
    sender.push_snapshot(QStringLiteral("A"));
    EXPECT_EQ(sent, 1);
    b.deliver(inbound);
    const QStringList texts = store.phrases();
    EXPECT_EQ(texts.count(QStringLiteral("本机短语")), 1);
    EXPECT_EQ(texts.count(QStringLiteral("远端短语")), 1);
}

TEST(PhraseSyncTest, MutualSnapshotMergeConverges)
{
    // A：a 改成「A2」(t=300)；b 已删（墓碑 t=350）；B：a 还是旧文 (t=100)，
    // b 改成「B 改」(t=200)，c 新增 —— 互推一轮后两端 id→文本一致
    QVector<PhraseEntry> a{entry(QStringLiteral("a"), QStringLiteral("A2"), true, 300),
                           entry(QStringLiteral("b"), QString(), false, 350)};
    QVector<PhraseEntry> b{entry(QStringLiteral("a"), QStringLiteral("旧文"), true, 100),
                           entry(QStringLiteral("b"), QStringLiteral("B 改"), true, 200),
                           entry(QStringLiteral("c"), QStringLiteral("新增"), true, 50)};

    QVector<PhraseEntry> a_after = a;
    merge_phrase_entries(a_after, b);
    QVector<PhraseEntry> b_after = b;
    merge_phrase_entries(b_after, a);

    auto present_texts = [](const QVector<PhraseEntry>& v) {
        QStringList texts;
        for (const PhraseEntry& e : v) {
            if (e.present) {
                texts << QStringLiteral("%1=%2").arg(e.id, e.text);
            }
        }
        texts.sort();
        return texts;
    };
    EXPECT_EQ(present_texts(a_after), present_texts(b_after));
    EXPECT_EQ(present_texts(a_after),
              (QStringList{QStringLiteral("a=A2"), QStringLiteral("c=新增")}));

    // 重发快照：幂等不振荡，已删的 b 不复活
    merge_phrase_entries(a_after, b);
    merge_phrase_entries(b_after, a_after);
    EXPECT_EQ(present_texts(b_after),
              (QStringList{QStringLiteral("a=A2"), QStringLiteral("c=新增")}));
}

} // namespace falcon::desktop

#include "phrase_sync_test.moc"

int main(int argc, char** argv)
{
    // LocalStore（local_store.json）随 AppConfigLocation 落进临时目录
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("falcon"));
    QCoreApplication::setApplicationName(
        QStringLiteral("falcon-phrase-sync-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
