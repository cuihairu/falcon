/**
 * @file file_transfer.hpp
 * @brief 设备间分块传输引擎（UI-SEND-003）：OFFER/CHUNK/ACK/DONE 协议 +
 *        接收落盘 + SHA-256 校验；断点续传（UI-SEND-004）与链接传送
 *        （UI-SEND-005）在本协议上扩展。
 *
 * 边界：引擎只管协议与落盘，不冒充联网能力——真跨机传输走 DDC 链
 * （docs/design/device-direct-connection.md，libdatachannel data channel），
 * 本引擎经 TransferTransport 缝接出；测试用内存双工 / TCP 回环。
 * 设计文档：docs/design/device-transfer.md。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#pragma once

#include <QByteArray>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QList>
#include <QString>
#include <QTimer>
#include <memory>

class QFile;
class QTcpServer;
class QTcpSocket;

namespace falcon::desktop {

// ============================================================
// 协议常量与线格式
// ============================================================

/** 帧类型：u32be 总长（传输层加）| u8 type | body（JSON[+裸载荷]） */
enum class TransferFrame : quint8 {
    kOffer = 0x01,   ///< 发起：{id,name,size,sha256,chunk,purpose}
    kAccept = 0x02,  ///< 接收方同意：{id, offset}（offset=续传基准，0=全新）
    kRefuse = 0x03,  ///< 接收方拒收：{id,reason} name/size/exists/io/busy
    kChunk = 0x04,   ///< 数据块：{id,seq,offset,size} + 裸载荷
    kAck = 0x05,     ///< 已确认偏移（续传基准）：{id,seq,offset}
    kDone = 0x06,    ///< 发送方发完：{id}
    kResult = 0x07,  ///< 接收方终局：{id,ok,reason?}
    kLink = 0x08,    ///< 链接传送（UI-SEND-005）：{id,url} 完整原链接
    kClipboard = 0x09, ///< 剪贴板同步（UI-SYNC-001）：body 空，裸载荷=UTF-8 文本
    kTaskSync = 0x0A,  ///< 下载记录同步（UI-SYNC-002）：{device, records:[…]}
    kDictSync = 0x0B,  ///< 词库同步（UI-SYNC-003）：{device, entries:[{w,on,t}]}
    kPhraseSync = 0x0C, ///< 常用语同步（UI-SYNC-004）：{device, entries:[…]}
};

/** 传输要约（线面 JSON 与本结构互转） */
struct FileTransferOffer {
    QString id;
    QString name;
    qint64 size = 0;
    QString sha256_hex;                  ///< 64 位小写 hex
    int chunk_size = 64 * 1024;          ///< 上限 1 MiB（接收方门）
    QString purpose;                     ///< airdrop / session（信息性）
};

QJsonObject offer_to_json(const FileTransferOffer& offer);
bool offer_from_json(const QJsonObject& body, FileTransferOffer& offer);

/** 组帧：type + JSON body [+ 裸载荷] */
QByteArray make_transfer_frame(TransferFrame type, const QJsonObject& body,
                               const QByteArray& payload = {});
/** 拆帧：type / JSON body / 裸载荷；形状非法返回 false */
bool parse_transfer_frame(const QByteArray& frame, TransferFrame& type,
                          QJsonObject& body, QByteArray& payload);

// ============================================================
// 传输缝：真形态 = DDC data channel；测试 = 内存双工 / TCP 回环
// ============================================================

class TransferTransport : public QObject
{
    Q_OBJECT
public:
    explicit TransferTransport(QObject* parent = nullptr);

    /** 发一帧（type+body 已由引擎组好；长度前缀等传输封装由实现自加） */
    virtual void send_frame(const QByteArray& frame) = 0;

signals:
    void frame_received(const QByteArray& frame);
};

// ============================================================
// 发送方
// ============================================================

enum class FileTransferState {
    idle,         ///< 未开始
    offering,     ///< 已发 OFFER 等接收方应答
    transferring, ///< CHUNK/ACK 进行中
    done,         ///< 接收方校验通过并落盘
    refused,      ///< 接收方拒收（refuse_reason() 有因）
    failed,       ///< 校验失败 / IO 错 / 超时（refuse_reason() 有因）
};

/** 分块发送端：流式预哈希 → OFFER → 逐块等 ACK（停等，确认偏移即
 *  UI-SEND-004 续传基准）→ DONE → RESULT。全程事件驱动，可在无界面
 *  进程驱动（测试缝）。 */
class FileTransferSender : public QObject
{
    Q_OBJECT
public:
    explicit FileTransferSender(QObject* parent = nullptr);
    ~FileTransferSender() override;

    /** 开始传送。transport 生命周期归调用方；file_path 必须是可读
     *  常规文件。注意：预哈希同步进行，大文件接入 UI 时再挪 worker。 */
    void start(TransferTransport* transport, const QString& file_path,
               const QString& transfer_id, const QString& purpose,
               int chunk_size = 64 * 1024, int timeout_ms = 30000);

    FileTransferState state() const { return state_; }
    QString refuse_reason() const { return reason_; }
    qint64 confirmed_bytes() const { return confirmed_; }

signals:
    void state_changed(falcon::desktop::FileTransferState state);
    /** 每收一个 ACK 发一次：已确认字节数 / 总字节数 */
    void progress(qint64 confirmed_bytes, qint64 total_bytes);

private:
    void on_frame(const QByteArray& frame);
    void send_next_chunk();
    void finish(FileTransferState state, const QString& reason);
    void arm_watchdog();

    TransferTransport* transport_ = nullptr;
    std::unique_ptr<QFile> file_;
    QTimer watchdog_;
    QString transfer_id_;
    QString purpose_;
    QString reason_;
    qint64 total_size_ = 0;
    qint64 confirmed_ = 0;      ///< 对端已确认偏移（续传基准）
    int chunk_size_ = 64 * 1024;
    int next_seq_ = 0;          ///< 下一待确认块序号
    qint64 in_flight_size_ = 0; ///< 在途块大小（ACK 推进量核对）
    bool payload_in_flight_ = false;  ///< 已发块未收 ACK（幂等门）
    FileTransferState state_ = FileTransferState::idle;
};

// ============================================================
// 链接传送发送端（UI-SEND-005）
// ============================================================

/** LINK → 等 RESULT（同一看门狗），终态 done/refused/failed：refused=
 *  接收方拒（reason 带回 format/busy）；failed=超时。链接以 {id,url}
 *  完整原文过线，引擎不做协议白名单——可不可下载由接收端应用判。 */
class LinkTransferSender : public QObject
{
    Q_OBJECT
public:
    explicit LinkTransferSender(QObject* parent = nullptr);

    /** 开始发送。同实例只发一次（状态机幂等门）。 */
    void start(TransferTransport* transport, const QString& url,
               const QString& transfer_id, int timeout_ms = 30000);

    FileTransferState state() const { return state_; }
    QString refuse_reason() const { return reason_; }

signals:
    void state_changed(falcon::desktop::FileTransferState state);

private:
    void on_frame(const QByteArray& frame);
    void finish(FileTransferState state, const QString& reason);
    void arm_watchdog();

    TransferTransport* transport_ = nullptr;
    QTimer watchdog_;
    QString transfer_id_;
    QString reason_;
    FileTransferState state_ = FileTransferState::idle;
};

// ============================================================
// 接收方
// ============================================================

/** 分块接收端：OFFER 门（名字消毒 / 大小 / 重名 / 忙）→ ACCEPT（携带
 *  确认偏移）→ 逐块写 .part 并增量 SHA-256 → DONE 比对 → 一致才改名落盘。
 *  断点续传（UI-SEND-004）：ACCEPT 落 <名>.part.meta（id/name/size/sha256/
 *  chunk）；重连后同 id+同摘要的 re-OFFER 从 .part 实际字节数续传（对已有
 *  内容重算哈希，块序号=偏移/chunk 推导）。坏数据失败（digest/sequence/
 *  size/io）清 .part；链路中断（超时/接收方销毁）**保留** .part 作续传基
 *  准——绝不在终名下留半成品。 */
class FileTransferReceiver : public QObject
{
    Q_OBJECT
public:
    explicit FileTransferReceiver(QObject* parent = nullptr);
    ~FileTransferReceiver() override;

    /** 开始监听。save_dir 不存在则递归创建；单槽位：传输中再收
     *  OFFER 以 busy 拒。 */
    void listen(TransferTransport* transport, const QString& save_dir,
                qint64 max_file_size = 2LL * 1024 * 1024 * 1024,
                int timeout_ms = 30000);

    bool active() const { return active_; }

signals:
    /** 终局（成功或失败都发；reason 为空即成功） */
    void finished(const QString& transfer_id, bool ok, const QString& reason);
    void progress(qint64 received_bytes, qint64 total_bytes);
    /** UI-SEND-005：收到完整原链接（文件传输忙时以 busy 拒、不发本信号）。
     *  引擎不自动建下载——接收端应用决定（可选择新建下载）。 */
    void link_received(const QString& transfer_id, const QString& url);

private:
    void on_frame(const QByteArray& frame);
    void on_offer(const FileTransferOffer& offer);
    void on_link(const QJsonObject& body);
    void on_chunk(const QJsonObject& body, const QByteArray& payload);
    void on_done(const QJsonObject& body);
    void fail_active(const QString& reason);  ///< 坏数据失败：清 .part
    /** 终局收口：发 RESULT、按 keep_part 决定 .part 去留、finished 信号 */
    void finish(const QString& reason, bool keep_part);
    void arm_watchdog();
    /** 续传基准：<名>.part.meta（id/name/size/sha256/chunk） */
    QString resume_meta_path() const;
    void write_resume_meta() const;
    /** 重连 re-OFFER 的续传偏移；不可续返回 false（调用方按全新处理） */
    bool resume_offset_for(const FileTransferOffer& offer, qint64& offset);
    void discard_resume_state(const QString& part_path);

    TransferTransport* transport_ = nullptr;
    std::unique_ptr<QFile> part_file_;
    QTimer watchdog_;
    QString save_dir_;
    qint64 max_file_size_ = 0;
    QString active_id_;
    FileTransferOffer offer_;
    QCryptographicHash digest_{QCryptographicHash::Sha256};
    qint64 received_ = 0;
    int expected_seq_ = 0;
    bool active_ = false;
};

// ============================================================
// TCP 回环适配（同机双实例演示 / 测试；跨机形态在 DDC 链）
// ============================================================

/** 单连接传输口：包 u32be 长度前缀重组。持有 socket 所有权。 */
class TcpTransferTransport : public TransferTransport
{
    Q_OBJECT
public:
    explicit TcpTransferTransport(QTcpSocket* socket,
                                  QObject* parent = nullptr);
    ~TcpTransferTransport() override;
    void send_frame(const QByteArray& frame) override;

private:
    void on_ready_read();

    QTcpSocket* socket_ = nullptr;
    QByteArray buffer_;
};

/** 监听端：每条入连接发一条 connection_ready（调用方包引擎） */
class TcpTransferListener : public QObject
{
    Q_OBJECT
public:
    explicit TcpTransferListener(QObject* parent = nullptr);
    ~TcpTransferListener() override;
    /** port=0 由系统分配，port() 取实际值 */
    bool start(quint16 port = 0);
    quint16 port() const;

signals:
    void connection_ready(falcon::desktop::TcpTransferTransport* transport);

private:
    void on_new_connection();

    QTcpServer* server_ = nullptr;
};

} // namespace falcon::desktop
