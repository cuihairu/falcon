/**
 * @file clipboard_sync_test.cpp
 * @brief UI-SYNC-001：跨设备剪贴板同步——文本过线、开关即停（出向/入向
 *        双门）、回环抑制、上限门。内存双工管道（incoming-only 纪律见
 *        file_transfer_test）+ 各端独立内存剪贴板（同进程两「设备」互不
 *        串扰，也不吃 offscreen QClipboard 的平台怪癖），开关走真实
 *        LocalStore（XDG_CONFIG_HOME 隔离）。全直接连接，断言同步、无旋。 *
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include <QCoreApplication>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include <memory>

#include "services/clipboard_sync.hpp"
#include "services/file_transfer.hpp"
#include "services/local_store.hpp"

namespace falcon::desktop {
namespace {

/// 独立内存剪贴板：setText 幂等（同文本不重发 changed，贴近平台行为）
class MemoryClipboard : public ClipboardBridge
{
    Q_OBJECT
public:
    using ClipboardBridge::ClipboardBridge;
    QString text() const override { return text_; }
    void set_text(const QString& text) override
    {
        if (text == text_) {
            return;
        }
        text_ = text;
        emit changed();
    }

private:
    QString text_;
};

/// 内存双工：frame_received 只表示 incoming；出向 frame_sent 由接线
/// 投到对端 deliver 翻成 incoming（绝不能 send_frame 直发 frame_received）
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

/** 两端管道组网：A 的出向进 B，B 的出向进 A */
void link_peers(PipeTransport* a, PipeTransport* b)
{
    QObject::connect(a, &PipeTransport::frame_sent, b, &PipeTransport::deliver);
    QObject::connect(b, &PipeTransport::frame_sent, a, &PipeTransport::deliver);
}

void set_clipboard_switch(bool on)
{
    LocalStore::instance().set_sync_enabled(QStringLiteral("clipboard"), on);
}

/// 一台「设备」：独立剪贴板 + 服务 + 管道（全部直接连接，同步到断言点）
struct SyncEndpoint
{
    MemoryClipboard clipboard;
    PipeTransport pipe;
    std::unique_ptr<ClipboardSyncService> service;
    QStringList received;

    SyncEndpoint()
    {
        service = std::make_unique<ClipboardSyncService>(&clipboard);
        service->bind(&pipe);
        QObject::connect(
            service.get(), &ClipboardSyncService::text_received,
            [this](const QString& text) { received << text; });
    }

    void copy(const QString& text) { clipboard.set_text(text); }
    QString pasted() const { return clipboard.text(); }
};

} // namespace

TEST(ClipboardSyncTest, TextFollowsSwitchAcrossPair)
{
    SyncEndpoint a;
    SyncEndpoint b;
    link_peers(&a.pipe, &b.pipe);
    set_clipboard_switch(true);

    a.copy(QStringLiteral("hello falcon"));
    EXPECT_EQ(b.pasted(), QStringLiteral("hello falcon"));
    ASSERT_EQ(b.received.size(), 1);
    EXPECT_EQ(b.received.front(), QStringLiteral("hello falcon"));

    // 反向也走
    b.copy(QStringLiteral("reply"));
    EXPECT_EQ(a.pasted(), QStringLiteral("reply"));
}

TEST(ClipboardSyncTest, ToggleOffStopsPropagationAndReopenRestores)
{
    SyncEndpoint a;
    SyncEndpoint b;
    link_peers(&a.pipe, &b.pipe);
    set_clipboard_switch(true);
    a.copy(QStringLiteral("one"));
    ASSERT_EQ(b.pasted(), QStringLiteral("one"));

    // 开关一落盘：出向不再外发
    set_clipboard_switch(false);
    a.copy(QStringLiteral("two"));
    EXPECT_EQ(b.pasted(), QStringLiteral("one"));

    // 重开恢复传播
    set_clipboard_switch(true);
    a.copy(QStringLiteral("three"));
    EXPECT_EQ(b.pasted(), QStringLiteral("three"));
}

TEST(ClipboardSyncTest, InboundFrameRespectsSwitchGate)
{
    SyncEndpoint b;
    set_clipboard_switch(false);

    // 手工注入 kClipboard 帧（模拟对端）：开关关时不应用
    b.pipe.deliver(make_transfer_frame(
        TransferFrame::kClipboard, QJsonObject{},
        QStringLiteral("injected").toUtf8()));
    EXPECT_TRUE(b.pasted().isEmpty());
    EXPECT_TRUE(b.received.isEmpty());

    set_clipboard_switch(true);
    b.pipe.deliver(make_transfer_frame(
        TransferFrame::kClipboard, QJsonObject{},
        QStringLiteral("injected").toUtf8()));
    EXPECT_EQ(b.pasted(), QStringLiteral("injected"));
    ASSERT_EQ(b.received.size(), 1);
}

TEST(ClipboardSyncTest, NoEchoLoopBetweenPeers)
{
    SyncEndpoint a;
    SyncEndpoint b;
    link_peers(&a.pipe, &b.pipe);
    set_clipboard_switch(true);

    int a_incoming = 0;
    QObject::connect(&a.pipe, &PipeTransport::frame_received,
                     [&a_incoming] { ++a_incoming; });

    a.copy(QStringLiteral("ping"));
    ASSERT_EQ(b.pasted(), QStringLiteral("ping"));
    // b 应用了 a 的文本但不得回声：a 只发过、没收过
    EXPECT_EQ(a_incoming, 0);
    EXPECT_TRUE(a.received.isEmpty());
}

TEST(ClipboardSyncTest, OversizeTextSkippedWhole)
{
    SyncEndpoint a;
    SyncEndpoint b;
    link_peers(&a.pipe, &b.pipe);
    set_clipboard_switch(true);
    b.copy(QStringLiteral("baseline"));  // 给 b 一个非空基线

    const QString big(kMaxClipboardBytes + 1, QLatin1Char('x'));
    a.copy(big);
    EXPECT_EQ(b.pasted(), QStringLiteral("baseline"));

    // 恰好在门内的照常过线
    const QString ok(kMaxClipboardBytes / 2, QLatin1Char('y'));
    a.copy(ok);
    EXPECT_EQ(b.pasted(), ok);
}

TEST(ClipboardSyncTest, UnboundServiceSwallowsLocalCopies)
{
    SyncEndpoint a;
    set_clipboard_switch(true);
    a.copy(QStringLiteral("nowhere"));  // 无通道：不崩、不应用、无信号
    EXPECT_TRUE(a.received.isEmpty());
}

} // namespace falcon::desktop

#include "clipboard_sync_test.moc"

int main(int argc, char** argv)
{
    // LocalStore（local_store.json）随 AppConfigLocation 落进临时目录：
    // 开关增改不落生产面
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("falcon"));
    QCoreApplication::setApplicationName(
        QStringLiteral("falcon-clipboard-sync-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
