/**
 * @file file_transfer_test.cpp
 * @brief 设备间分块传输引擎测试（UI-SEND-003，设计见
 *        docs/design/device-transfer.md）
 *
 * 验收主轴：两台「设备」（两套引擎实例）经内存双工 / TCP 回环传送后，
 * 接收端校验值与源文件一致；坏块 / 重名 / 超限拒收不落半成品。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "services/file_transfer.hpp"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>

#include <memory>

namespace falcon::desktop {

namespace {

using TransferFrame = falcon::desktop::TransferFrame;
using FileTransferState = falcon::desktop::FileTransferState;

constexpr char kChunkType = static_cast<char>(0x04);

/// 内存双工：frame_received 只表示 incoming（引擎的入向通道）；
/// 出向发 frame_sent 由接线投到对端 deliver 翻成 incoming——
/// send_frame 绝不能直接发 frame_received（引擎会听到自己的帧，
/// 且双向互投会成互递归栈溢出）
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

/// 中间人：首发 CHUNK 载荷翻坏一位（校验失败路径用）
class CorruptingPipe : public PipeTransport
{
public:
    void send_frame(const QByteArray& frame) override
    {
        if (armed && frame.size() > 1 && frame.at(0) == kChunkType) {
            armed = false;
            QByteArray mutated = frame;
            mutated[mutated.size() - 1] =
                static_cast<char>(mutated.at(mutated.size() - 1) ^ 0x7F);
            emit frame_sent(mutated);
            return;
        }
        emit frame_sent(frame);
    }

    bool armed = true;
};

/// 直连互相接线：A 发的帧到 B，B 发的帧到 A
void wire(PipeTransport& a, PipeTransport& b)
{
    QObject::connect(&a, &PipeTransport::frame_sent, &b,
                     &PipeTransport::deliver);
    QObject::connect(&b, &PipeTransport::frame_sent, &a,
                     &PipeTransport::deliver);
}

/// 事件泵等条件（引擎全事件驱动，直连信号同步递达）
template <typename F>
bool wait_for(F&& done, int ms = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return done();
}

QString sha256_hex(const QByteArray& data)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

/// 确定性伪随机内容（逐字节循环模式 + 块内位移，非均匀可检错）
QByteArray make_payload(int size)
{
    QByteArray data;
    data.resize(size);
    for (int i = 0; i < size; ++i) {
        data[i] = static_cast<char>((i * 31 + (i / 251)) & 0xFF);
    }
    return data;
}

} // namespace

// ============================================================
// 内存双工：验收主轴
// ============================================================

TEST(FileTransferEngineTest, EndToEndChecksumMatches)
{
    QTemporaryDir dir;
    const QByteArray payload = make_payload(100 * 1024);
    const QString source =
        QDir(dir.path()).filePath(QStringLiteral("source.bin"));
    QFile writer(source);
    ASSERT_TRUE(writer.open(QIODevice::WriteOnly));
    ASSERT_EQ(writer.write(payload), payload.size());
    writer.close();

    PipeTransport tx;
    PipeTransport rx;
    wire(tx, rx);

    FileTransferSender sender;
    FileTransferReceiver receiver;
    receiver.listen(&rx, dir.filePath(QStringLiteral("incoming")));

    QString finished_reason = QStringLiteral("pending");
    bool finished_ok = false;
    QObject::connect(&receiver, &FileTransferReceiver::finished,
                     [&](const QString&, bool ok, const QString& reason) {
                         finished_ok = ok;
                         finished_reason = reason;
                     });

    sender.start(&tx, source, QStringLiteral("t1"), QStringLiteral("airdrop"),
                 32 * 1024);
    ASSERT_TRUE(wait_for(
        [&] { return sender.state() == FileTransferState::done; }));

    EXPECT_TRUE(finished_ok);
    EXPECT_TRUE(finished_reason.isEmpty());
    const QString received =
        QDir(dir.filePath(QStringLiteral("incoming"))).filePath(
            QStringLiteral("source.bin"));
    QFile reader(received);
    ASSERT_TRUE(reader.open(QIODevice::ReadOnly));
    const QByteArray got = reader.readAll();
    EXPECT_EQ(got, payload);                              // 逐字节一致
    EXPECT_EQ(sha256_hex(got), sha256_hex(payload));      // 校验值一致
    EXPECT_FALSE(QFileInfo::exists(received + QStringLiteral(".part")));
}

TEST(FileTransferEngineTest, MultiChunkAcksEveryChunk)
{
    QTemporaryDir dir;
    const QByteArray payload = make_payload(300 * 1024);  // 5 块 @64KiB
    const QString source =
        QDir(dir.path()).filePath(QStringLiteral("big.bin"));
    QFile writer(source);
    ASSERT_TRUE(writer.open(QIODevice::WriteOnly));
    ASSERT_EQ(writer.write(payload), payload.size());
    writer.close();

    PipeTransport tx;
    PipeTransport rx;
    wire(tx, rx);

    FileTransferSender sender;
    FileTransferReceiver receiver;
    receiver.listen(&rx, dir.filePath(QStringLiteral("incoming")));

    int ack_count = 0;
    QObject::connect(&sender, &FileTransferSender::progress,
                     [&ack_count](qint64, qint64) { ++ack_count; });

    sender.start(&tx, source, QStringLiteral("t2"), QStringLiteral("airdrop"));
    ASSERT_TRUE(wait_for(
        [&] { return sender.state() == FileTransferState::done; }));

    // 停等协议：每块恰好一个 ACK（进度点数 = 块数），确认偏移到顶
    EXPECT_EQ(ack_count, 5);
    EXPECT_EQ(sender.confirmed_bytes(), static_cast<qint64>(payload.size()));

    QFile reader(QDir(dir.filePath(QStringLiteral("incoming"))).filePath(
        QStringLiteral("big.bin")));
    ASSERT_TRUE(reader.open(QIODevice::ReadOnly));
    EXPECT_EQ(reader.readAll(), payload);
}

TEST(FileTransferEngineTest, CorruptedChunkFailsAndCleansPart)
{
    QTemporaryDir dir;
    const QByteArray payload = make_payload(64 * 1024);
    const QString source = QDir(dir.path()).filePath(QStringLiteral("c.bin"));
    QFile writer(source);
    ASSERT_TRUE(writer.open(QIODevice::WriteOnly));
    ASSERT_EQ(writer.write(payload), payload.size());
    writer.close();

    CorruptingPipe tx;  // 发送方向经中间人翻坏块内末字节
    PipeTransport rx;
    wire(tx, rx);

    FileTransferSender sender;
    FileTransferReceiver receiver;
    const QString incoming = dir.filePath(QStringLiteral("incoming"));
    receiver.listen(&rx, incoming);

    QString failure_reason;
    QObject::connect(&receiver, &FileTransferReceiver::finished,
                     [&](const QString&, bool ok, const QString& reason) {
                         if (!ok) {
                             failure_reason = reason;
                         }
                     });

    sender.start(&tx, source, QStringLiteral("t3"), QStringLiteral("airdrop"));
    ASSERT_TRUE(wait_for(
        [&] { return sender.state() == FileTransferState::failed; }));

    EXPECT_EQ(failure_reason, QStringLiteral("digest"));
    EXPECT_EQ(sender.refuse_reason(), QStringLiteral("digest"));
    // 半成品零残留：终名不存在，.part 已清
    EXPECT_FALSE(QFileInfo::exists(QDir(incoming).filePath(
        QStringLiteral("c.bin"))));
    EXPECT_FALSE(QFileInfo::exists(QDir(incoming).filePath(
        QStringLiteral("c.bin.part"))));
}

TEST(FileTransferEngineTest, ReceiverRefusesExistingFinalFile)
{
    QTemporaryDir dir;
    const QString source = QDir(dir.path()).filePath(QStringLiteral("dup.bin"));
    QFile writer(source);
    ASSERT_TRUE(writer.open(QIODevice::WriteOnly));
    writer.write("dup");
    writer.close();

    PipeTransport tx;
    PipeTransport rx;
    wire(tx, rx);

    FileTransferSender sender;
    FileTransferReceiver receiver;
    const QString incoming = dir.filePath(QStringLiteral("incoming"));
    receiver.listen(&rx, incoming);
    QDir().mkpath(incoming);
    QFile existing(QDir(incoming).filePath(QStringLiteral("dup.bin")));
    ASSERT_TRUE(existing.open(QIODevice::WriteOnly));
    existing.write("occupier");
    existing.close();

    sender.start(&tx, source, QStringLiteral("t4"), QStringLiteral("airdrop"));
    ASSERT_TRUE(wait_for(
        [&] { return sender.state() == FileTransferState::refused; }));

    EXPECT_EQ(sender.refuse_reason(), QStringLiteral("exists"));
    // 占位文件未被覆盖
    QFile check(QDir(incoming).filePath(QStringLiteral("dup.bin")));
    ASSERT_TRUE(check.open(QIODevice::ReadOnly));
    EXPECT_EQ(check.readAll(), QByteArray("occupier"));
}

TEST(FileTransferEngineTest, OversizeOfferRefused)
{
    QTemporaryDir dir;
    const QString source = QDir(dir.path()).filePath(QStringLiteral("x.bin"));
    QFile writer(source);
    ASSERT_TRUE(writer.open(QIODevice::WriteOnly));
    writer.write(QByteArray(200, 'x'));
    writer.close();

    PipeTransport tx;
    PipeTransport rx;
    wire(tx, rx);

    FileTransferSender sender;
    FileTransferReceiver receiver;
    receiver.listen(&rx, dir.filePath(QStringLiteral("incoming")),
                    /*max_file_size=*/100);
    sender.start(&tx, source, QStringLiteral("t5"), QStringLiteral("airdrop"));
    ASSERT_TRUE(wait_for(
        [&] { return sender.state() == FileTransferState::refused; }));
    EXPECT_EQ(sender.refuse_reason(), QStringLiteral("size"));
}

TEST(FileTransferEngineTest, BadNameOfferRefused)
{
    QTemporaryDir dir;
    PipeTransport tx;
    PipeTransport rx;
    wire(tx, rx);

    FileTransferReceiver receiver;
    receiver.listen(&rx, dir.filePath(QStringLiteral("incoming")));

    // 直接线面注入越权名字 OFFER（路径逃逸样本，对齐 zip slip 防护）
    FileTransferOffer offer;
    offer.id = QStringLiteral("evil1");
    offer.name = QStringLiteral("..%2Fescape.bin");
    offer.size = 3;
    offer.sha256_hex = sha256_hex(QByteArray("abc"));
    offer.chunk_size = 64 * 1024;
    QVector<QByteArray> replies;
    // 应答是接收方的出向帧：在对端采集
    QObject::connect(&tx, &PipeTransport::frame_received, &tx,
                     [&replies](const QByteArray& frame) {
                         // 只收应答（incoming 里也含我方注入的 OFFER）
                         if (!frame.isEmpty() &&
                             frame.at(0) == static_cast<char>(
                                                TransferFrame::kRefuse)) {
                             replies.append(frame);
                         }
                     });
    tx.send_frame(make_transfer_frame(TransferFrame::kOffer,
                                      offer_to_json(offer)));
    wait_for([&] { return !replies.isEmpty(); });

    ASSERT_EQ(replies.size(), 1);
    TransferFrame type = TransferFrame::kOffer;
    QJsonObject body;
    QByteArray payload;
    ASSERT_TRUE(parse_transfer_frame(replies.first(), type, body, payload));
    EXPECT_EQ(type, TransferFrame::kRefuse);
    EXPECT_EQ(body.value(QStringLiteral("reason")).toString(),
              QStringLiteral("name"));
}

TEST(FileTransferEngineTest, EmptyFileRoundTrips)
{
    QTemporaryDir dir;
    const QString source = QDir(dir.path()).filePath(QStringLiteral("empty"));
    QFile writer(source);
    ASSERT_TRUE(writer.open(QIODevice::WriteOnly));
    writer.close();

    PipeTransport tx;
    PipeTransport rx;
    wire(tx, rx);

    FileTransferSender sender;
    FileTransferReceiver receiver;
    receiver.listen(&rx, dir.filePath(QStringLiteral("incoming")));
    sender.start(&tx, source, QStringLiteral("t6"), QStringLiteral("airdrop"));
    ASSERT_TRUE(wait_for(
        [&] { return sender.state() == FileTransferState::done; }));

    QFile reader(QDir(dir.filePath(QStringLiteral("incoming"))).filePath(
        QStringLiteral("empty")));
    ASSERT_TRUE(reader.open(QIODevice::ReadOnly));
    const QByteArray got = reader.readAll();
    EXPECT_TRUE(got.isEmpty());
    EXPECT_EQ(sha256_hex(got), sha256_hex(QByteArray()));  // 空摘要一致
}

TEST(FileTransferEngineTest, Utf8NameWithSpacesRoundTrips)
{
    QTemporaryDir dir;
    const QByteArray payload = make_payload(4096);
    const QString name = QStringLiteral("温度 报表 2026.csv");
    const QString source = QDir(dir.path()).filePath(name);
    QFile writer(source);
    ASSERT_TRUE(writer.open(QIODevice::WriteOnly));
    ASSERT_EQ(writer.write(payload), payload.size());
    writer.close();

    PipeTransport tx;
    PipeTransport rx;
    wire(tx, rx);

    FileTransferSender sender;
    FileTransferReceiver receiver;
    receiver.listen(&rx, dir.filePath(QStringLiteral("incoming")));
    sender.start(&tx, source, QStringLiteral("t7"), QStringLiteral("airdrop"));
    ASSERT_TRUE(wait_for(
        [&] { return sender.state() == FileTransferState::done; }));

    QFile reader(QDir(dir.filePath(QStringLiteral("incoming"))).filePath(name));
    ASSERT_TRUE(reader.open(QIODevice::ReadOnly));
    EXPECT_EQ(reader.readAll(), payload);
}

// ============================================================
// TCP 回环：真字节过网的两设备形态
// ============================================================

TEST(FileTransferEngineTest, TwoEnginesOverTcpLoopbackChecksumMatches)
{
    QTemporaryDir dir;
    const QByteArray payload = make_payload(150 * 1024);
    const QString source =
        QDir(dir.path()).filePath(QStringLiteral("tcp.bin"));
    QFile writer(source);
    ASSERT_TRUE(writer.open(QIODevice::WriteOnly));
    ASSERT_EQ(writer.write(payload), payload.size());
    writer.close();

    TcpTransferListener listener;
    ASSERT_TRUE(listener.start(0));  // 系统分配端口
    ASSERT_GT(listener.port(), 0);

    // 接收侧先注册（连接建立与信号投递共用同一事件泵，晚注册会漏）
    std::unique_ptr<TcpTransferTransport> server_transport;
    QObject::connect(
        &listener, &TcpTransferListener::connection_ready,
        [&](TcpTransferTransport* transport) {
            server_transport.reset(transport);
        });

    auto* client_socket = new QTcpSocket();
    client_socket->connectToHost(QHostAddress(QHostAddress::LocalHost),
                                 listener.port());
    ASSERT_TRUE(wait_for([&] {
        return client_socket->state() == QAbstractSocket::ConnectedState;
    }));

    TcpTransferTransport client_transport(client_socket);
    ASSERT_TRUE(wait_for([&] { return server_transport != nullptr; }));

    FileTransferSender sender;
    FileTransferReceiver receiver;
    receiver.listen(server_transport.get(),
                    dir.filePath(QStringLiteral("incoming")));
    QString finished_reason = QStringLiteral("pending");
    bool finished_ok = false;
    QObject::connect(&receiver, &FileTransferReceiver::finished,
                     [&](const QString&, bool ok, const QString& reason) {
                         finished_ok = ok;
                         finished_reason = reason;
                     });
    sender.start(&client_transport, source, QStringLiteral("tcp1"),
                 QStringLiteral("airdrop"), 32 * 1024);

    ASSERT_TRUE(wait_for(
        [&] { return sender.state() == FileTransferState::done; }));
    EXPECT_TRUE(finished_ok);
    EXPECT_TRUE(finished_reason.isEmpty());

    QFile reader(QDir(dir.filePath(QStringLiteral("incoming"))).filePath(
        QStringLiteral("tcp.bin")));
    ASSERT_TRUE(reader.open(QIODevice::ReadOnly));
    const QByteArray got = reader.readAll();
    EXPECT_EQ(got, payload);
    EXPECT_EQ(sha256_hex(got), sha256_hex(payload));
}

} // namespace falcon::desktop

#include "file_transfer_test.moc"

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
