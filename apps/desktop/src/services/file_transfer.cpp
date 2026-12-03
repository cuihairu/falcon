/**
 * @file file_transfer.cpp
 * @brief 设备间分块传输引擎实现（协议见 file_transfer.hpp 头注）
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "services/file_transfer.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTcpServer>
#include <QTcpSocket>

#include <memory>

namespace falcon::desktop {

namespace {

constexpr qint64 kMaxChunkSize = 1024 * 1024;  ///< 单块上限 1 MiB

/** 名字消毒：空名 / 路径分隔符 / .. / 前导点全拒（zip slip 同源思路） */
bool safe_transfer_name(const QString& name)
{
    if (name.isEmpty() || name.size() > 255) {
        return false;
    }
    if (name.startsWith(QLatin1Char('.'))) {
        return false;
    }
    if (name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) {
        return false;
    }
    if (name == QStringLiteral("..")) {
        return false;
    }
    return true;
}

QJsonObject json_of(TransferFrame type, const QJsonObject& body)
{
    QJsonObject frame = body;
    frame[QStringLiteral("t")] = static_cast<int>(type);
    return frame;
}

} // namespace

// ============================================================
// 线格式
// ============================================================

QJsonObject offer_to_json(const FileTransferOffer& offer)
{
    QJsonObject body;
    body[QStringLiteral("id")] = offer.id;
    body[QStringLiteral("name")] = offer.name;
    body[QStringLiteral("size")] = static_cast<double>(offer.size);
    body[QStringLiteral("sha256")] = offer.sha256_hex;
    body[QStringLiteral("chunk")] = offer.chunk_size;
    body[QStringLiteral("purpose")] = offer.purpose;
    return body;
}

bool offer_from_json(const QJsonObject& body, FileTransferOffer& offer)
{
    offer.id = body.value(QStringLiteral("id")).toString();
    offer.name = body.value(QStringLiteral("name")).toString();
    offer.size = static_cast<qint64>(body.value(QStringLiteral("size")).toDouble());
    offer.sha256_hex = body.value(QStringLiteral("sha256")).toString();
    offer.chunk_size = body.value(QStringLiteral("chunk")).toInt(64 * 1024);
    offer.purpose = body.value(QStringLiteral("purpose")).toString();
    return !offer.id.isEmpty() && offer.size >= 0 &&
           offer.sha256_hex.size() == 64 && offer.chunk_size > 0;
}

QByteArray make_transfer_frame(TransferFrame type, const QJsonObject& body,
                               const QByteArray& payload)
{
    const QJsonDocument doc(json_of(type, body));
    QByteArray frame;
    frame.append(static_cast<char>(type));
    frame.append(payload.isEmpty() ? doc.toJson(QJsonDocument::Compact)
                                   : doc.toJson(QJsonDocument::Compact) + payload);
    return frame;
}

bool parse_transfer_frame(const QByteArray& frame, TransferFrame& type,
                          QJsonObject& body, QByteArray& payload)
{
    if (frame.isEmpty()) {
        return false;
    }
    const quint8 raw = static_cast<quint8>(frame.front());
    switch (raw) {
    case static_cast<quint8>(TransferFrame::kOffer):
    case static_cast<quint8>(TransferFrame::kAccept):
    case static_cast<quint8>(TransferFrame::kRefuse):
    case static_cast<quint8>(TransferFrame::kChunk):
    case static_cast<quint8>(TransferFrame::kAck):
    case static_cast<quint8>(TransferFrame::kDone):
    case static_cast<quint8>(TransferFrame::kResult):
    case static_cast<quint8>(TransferFrame::kLink):
    case static_cast<quint8>(TransferFrame::kClipboard):
    case static_cast<quint8>(TransferFrame::kTaskSync):
    case static_cast<quint8>(TransferFrame::kDictSync):
    case static_cast<quint8>(TransferFrame::kPhraseSync):
        break;
    default:
        return false;
    }
    type = static_cast<TransferFrame>(raw);
    const QByteArray rest = frame.mid(1);
    // CHUNK/DONE 可能带裸载荷：取首个 '{' 到首个 '}' 的 JSON 头，其余为载荷
    int json_end = -1;
    int depth = 0;
    bool in_str = false;
    for (int i = 0; i < rest.size(); ++i) {
        const char c = rest.at(i);
        if (in_str) {
            if (c == '\\' && i + 1 < rest.size()) {
                ++i;
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == '"') {
            in_str = true;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0) {
                json_end = i;
                break;
            }
        }
    }
    if (json_end < 0) {
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(rest.left(json_end + 1));
    if (!doc.isObject()) {
        return false;
    }
    body = doc.object();
    payload = rest.mid(json_end + 1);
    return true;
}

// ============================================================
// 传输缝
// ============================================================

TransferTransport::TransferTransport(QObject* parent)
    : QObject(parent)
{
}

// ============================================================
// 发送方
// ============================================================

FileTransferSender::FileTransferSender(QObject* parent)
    : QObject(parent)
{
    watchdog_.setSingleShot(true);
    connect(&watchdog_, &QTimer::timeout, this, [this]() {
        finish(FileTransferState::failed, QStringLiteral("timeout"));
    });
}

FileTransferSender::~FileTransferSender()
{
    if (file_ && file_->isOpen()) {
        file_->close();
    }
}

void FileTransferSender::start(TransferTransport* transport,
                               const QString& file_path,
                               const QString& transfer_id,
                               const QString& purpose, int chunk_size,
                               int timeout_ms)
{
    if (state_ != FileTransferState::idle) {
        return;
    }
    transport_ = transport;
    transfer_id_ = transfer_id;
    purpose_ = purpose;
    chunk_size_ = qBound(1, chunk_size, static_cast<int>(kMaxChunkSize));
    watchdog_.setInterval(timeout_ms);

    file_ = std::make_unique<QFile>(file_path);
    if (!file_->open(QIODevice::ReadOnly)) {
        finish(FileTransferState::failed, QStringLiteral("open"));
        return;
    }
    total_size_ = file_->size();

    // 流式预哈希（不发整个文件进内存）
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(file_.get())) {
        finish(FileTransferState::failed, QStringLiteral("read"));
        return;
    }
    file_->seek(0);

    FileTransferOffer offer;
    offer.id = transfer_id_;
    offer.name = QFileInfo(file_path).fileName();
    offer.size = total_size_;
    offer.sha256_hex = QString::fromLatin1(hash.result().toHex());
    offer.chunk_size = chunk_size_;
    offer.purpose = purpose_;

    state_ = FileTransferState::offering;
    emit state_changed(state_);
    connect(transport_, &TransferTransport::frame_received,
            this, &FileTransferSender::on_frame);
    transport_->send_frame(make_transfer_frame(TransferFrame::kOffer,
                                               offer_to_json(offer)));
    arm_watchdog();
}

void FileTransferSender::on_frame(const QByteArray& frame)
{
    TransferFrame type = TransferFrame::kOffer;
    QJsonObject body;
    QByteArray payload;
    if (!parse_transfer_frame(frame, type, body, payload)) {
        return;
    }
    if (body.value(QStringLiteral("id")).toString() != transfer_id_) {
        return;  // 不是本传输的帧，忽略
    }
    switch (type) {
    case TransferFrame::kAccept:
        if (state_ == FileTransferState::offering) {
            // 续传（UI-SEND-004）：接收方 ACCEPT 携带确认偏移，从那里起块
            const qint64 resume_at = static_cast<qint64>(
                body.value(QStringLiteral("offset")).toDouble());
            if (resume_at < 0 || resume_at > total_size_) {
                finish(FileTransferState::failed, QStringLiteral("offset"));
                break;
            }
            confirmed_ = resume_at;
            next_seq_ = static_cast<int>(resume_at / chunk_size_);
            file_->seek(resume_at);
            state_ = FileTransferState::transferring;
            emit state_changed(state_);
            if (total_size_ == 0) {
                // 空文件：无块可发，直接请接收方比对空摘要
                transport_->send_frame(make_transfer_frame(
                    TransferFrame::kDone, json_of(TransferFrame::kDone,
                                                  QJsonObject{{
                                                      QStringLiteral("id"),
                                                      transfer_id_}})));
            } else {
                send_next_chunk();
            }
        }
        break;
    case TransferFrame::kRefuse:
        if (state_ == FileTransferState::offering ||
            state_ == FileTransferState::transferring) {
            finish(FileTransferState::refused,
                   body.value(QStringLiteral("reason")).toString());
        }
        break;
    case TransferFrame::kAck: {
        const int seq = body.value(QStringLiteral("seq")).toInt(-1);
        const qint64 offset = static_cast<qint64>(
            body.value(QStringLiteral("offset")).toDouble());
        if (payload_in_flight_ && seq == next_seq_ - 1 &&
            offset == confirmed_ + in_flight_size_) {
            // 确认偏移推进到「本块末尾」：停等一次推进一块
            confirmed_ = offset;
            payload_in_flight_ = false;
            emit progress(confirmed_, total_size_);
            if (confirmed_ >= total_size_) {
                transport_->send_frame(make_transfer_frame(
                    TransferFrame::kDone, json_of(TransferFrame::kDone,
                                                  QJsonObject{{
                                                      QStringLiteral("id"),
                                                      transfer_id_}})));
                arm_watchdog();  // 等 RESULT
            } else {
                send_next_chunk();
            }
        }
        break;
    }
    case TransferFrame::kResult:
        if (body.value(QStringLiteral("ok")).toBool(false)) {
            finish(FileTransferState::done, QString());
        } else {
            finish(FileTransferState::failed,
                   body.value(QStringLiteral("reason")).toString());
        }
        break;
    default:
        break;
    }
}

void FileTransferSender::send_next_chunk()
{
    const qint64 offset = confirmed_;
    const QByteArray chunk = file_->read(qMin<qint64>(chunk_size_,
                                                      total_size_ - offset));
    if (chunk.isEmpty()) {
        finish(FileTransferState::failed, QStringLiteral("read"));
        return;
    }
    QJsonObject body;
    body[QStringLiteral("id")] = transfer_id_;
    body[QStringLiteral("seq")] = next_seq_;
    body[QStringLiteral("offset")] = static_cast<double>(offset);
    body[QStringLiteral("size")] = static_cast<double>(chunk.size());
    payload_in_flight_ = true;
    in_flight_size_ = chunk.size();
    ++next_seq_;
    transport_->send_frame(make_transfer_frame(TransferFrame::kChunk, body,
                                               chunk));
    arm_watchdog();
}

void FileTransferSender::finish(FileTransferState state, const QString& reason)
{
    watchdog_.stop();
    if (file_ && file_->isOpen()) {
        file_->close();
    }
    if (transport_) {
        disconnect(transport_, &TransferTransport::frame_received,
                   this, &FileTransferSender::on_frame);
        transport_ = nullptr;
    }
    state_ = state;
    reason_ = reason;
    emit state_changed(state_);
}

void FileTransferSender::arm_watchdog()
{
    if (watchdog_.interval() > 0) {
        watchdog_.start();
    }
}

// ============================================================
// 链接传送发送端（UI-SEND-005）
// ============================================================

LinkTransferSender::LinkTransferSender(QObject* parent)
    : QObject(parent)
{
    watchdog_.setSingleShot(true);
    connect(&watchdog_, &QTimer::timeout, this, [this]() {
        finish(FileTransferState::failed, QStringLiteral("timeout"));
    });
}

void LinkTransferSender::start(TransferTransport* transport,
                               const QString& url,
                               const QString& transfer_id, int timeout_ms)
{
    if (state_ != FileTransferState::idle) {
        return;  // 状态机幂等门：同实例只发一次
    }
    transport_ = transport;
    transfer_id_ = transfer_id;
    watchdog_.setInterval(timeout_ms);
    state_ = FileTransferState::offering;
    emit state_changed(state_);
    connect(transport_, &TransferTransport::frame_received,
            this, &LinkTransferSender::on_frame);
    QJsonObject body;
    body[QStringLiteral("id")] = transfer_id_;
    body[QStringLiteral("url")] = url;
    transport_->send_frame(make_transfer_frame(TransferFrame::kLink, body));
    arm_watchdog();
}

void LinkTransferSender::on_frame(const QByteArray& frame)
{
    TransferFrame type = TransferFrame::kOffer;
    QJsonObject body;
    QByteArray payload;
    if (!parse_transfer_frame(frame, type, body, payload)) {
        return;
    }
    if (body.value(QStringLiteral("id")).toString() != transfer_id_) {
        return;  // 不是本传输的帧，忽略
    }
    if (type == TransferFrame::kResult) {
        if (body.value(QStringLiteral("ok")).toBool(false)) {
            finish(FileTransferState::done, QString());
        } else {
            // 链接没有 REFUSE 帧：接收方拒（format/busy）以 RESULT 否决回
            finish(FileTransferState::refused,
                   body.value(QStringLiteral("reason")).toString());
        }
    }
}

void LinkTransferSender::finish(FileTransferState state, const QString& reason)
{
    watchdog_.stop();
    if (transport_) {
        disconnect(transport_, &TransferTransport::frame_received,
                   this, &LinkTransferSender::on_frame);
        transport_ = nullptr;
    }
    state_ = state;
    reason_ = reason;
    emit state_changed(state_);
}

void LinkTransferSender::arm_watchdog()
{
    if (watchdog_.interval() > 0) {
        watchdog_.start();
    }
}

// ============================================================
// 接收方
// ============================================================

FileTransferReceiver::FileTransferReceiver(QObject* parent)
    : QObject(parent)
{
    watchdog_.setSingleShot(true);
    connect(&watchdog_, &QTimer::timeout, this, [this]() {
        if (active_) {
            finish(QStringLiteral("timeout"), /*keep_part=*/true);
        }
    });
}

FileTransferReceiver::~FileTransferReceiver()
{
    // 销毁=链路中断：保留 .part/meta 作续传基准（不回话——对端可能已不在）
    if (!active_) {
        return;
    }
    active_ = false;
    active_id_.clear();
    watchdog_.stop();
    part_file_.reset();  // 只关柄，盘上保留
}

void FileTransferReceiver::listen(TransferTransport* transport,
                                  const QString& save_dir,
                                  qint64 max_file_size, int timeout_ms)
{
    transport_ = transport;
    save_dir_ = save_dir;
    max_file_size_ = max_file_size;
    watchdog_.setInterval(timeout_ms);
    QDir().mkpath(save_dir_);
    connect(transport_, &TransferTransport::frame_received,
            this, &FileTransferReceiver::on_frame);
}

void FileTransferReceiver::on_frame(const QByteArray& frame)
{
    TransferFrame type = TransferFrame::kOffer;
    QJsonObject body;
    QByteArray payload;
    if (!parse_transfer_frame(frame, type, body, payload)) {
        return;
    }
    switch (type) {
    case TransferFrame::kOffer: {
        FileTransferOffer offer;
        if (!offer_from_json(body, offer)) {
            return;  // 形状坏帧不回话（等发送方超时）
        }
        on_offer(offer);
        break;
    }
    case TransferFrame::kChunk:
        on_chunk(body, payload);
        break;
    case TransferFrame::kDone:
        on_done(body);
        break;
    case TransferFrame::kLink:
        on_link(body);
        break;
    default:
        break;
    }
}

void FileTransferReceiver::on_link(const QJsonObject& body)
{
    const QString id = body.value(QStringLiteral("id")).toString();
    if (id.isEmpty()) {
        return;  // 形状坏帧不回话（等发送方超时）
    }
    const auto decline = [this, &id](const char* reason) {
        QJsonObject reply;
        reply[QStringLiteral("id")] = id;
        reply[QStringLiteral("ok")] = false;
        reply[QStringLiteral("reason")] = QString::fromLatin1(reason);
        transport_->send_frame(make_transfer_frame(TransferFrame::kResult,
                                                   reply));
    };
    if (active_) {
        decline("busy");  // 文件单槽位传输中：链接拒收、槽位不动
        return;
    }
    const QString url = body.value(QStringLiteral("url")).toString().trimmed();
    if (url.isEmpty() || url.size() > 4096) {
        decline("format");
        return;
    }
    for (const QChar c : url) {
        if (c.category() == QChar::Other_Control) {
            decline("format");
            return;
        }
    }
    emit link_received(id, url);  // 完整原链接交应用决断（可新建下载）
    QJsonObject reply;
    reply[QStringLiteral("id")] = id;
    reply[QStringLiteral("ok")] = true;
    transport_->send_frame(make_transfer_frame(TransferFrame::kResult, reply));
}

void FileTransferReceiver::on_offer(const FileTransferOffer& offer)
{
    const auto refuse = [this, &offer](const char* reason) {
        QJsonObject body;
        body[QStringLiteral("id")] = offer.id;
        body[QStringLiteral("reason")] = QString::fromLatin1(reason);
        transport_->send_frame(make_transfer_frame(TransferFrame::kRefuse,
                                                   body));
    };
    if (active_) {
        refuse("busy");
        return;
    }
    if (!safe_transfer_name(offer.name)) {
        refuse("name");
        return;
    }
    if (offer.size > max_file_size_ || offer.chunk_size <= 0 ||
        offer.chunk_size > kMaxChunkSize) {
        refuse("size");
        return;
    }
    const QString final_path = QDir(save_dir_).filePath(offer.name);
    if (QFileInfo::exists(final_path)) {
        refuse("exists");
        return;
    }
    // 断点续传（UI-SEND-004）：同 id+同摘要的 re-OFFER 从 .part 实际字节续
    const QString part_path =
        QDir(save_dir_).filePath(offer.name + QStringLiteral(".part"));
    qint64 resume_at = 0;
    const bool resumable = resume_offset_for(offer, resume_at);
    part_file_ = std::make_unique<QFile>(part_path);
    if (resumable) {
        // 必须 ReadWrite：纯 WriteOnly 隐式 O_TRUNC（|ExistingOnly 也截断），
        // 会把已收的续传基准清掉；ReadWrite 保内容，指针由 seek 定位。
        if (!part_file_->open(QIODevice::ReadWrite)) {
            part_file_.reset();
            refuse("io");
            return;
        }
        resume_at = part_file_->size();  // 以盘上实际字节为准
        part_file_->seek(resume_at);
        digest_.reset();
        QFile part_reader(part_path);
        if (!part_reader.open(QIODevice::ReadOnly)) {
            part_file_.reset();
            refuse("io");
            return;
        }
        digest_.addData(&part_reader);  // 已收内容重算哈希基线
    } else {
        if (!part_file_->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            part_file_.reset();
            refuse("io");
            return;
        }
        discard_resume_state(part_path);  // 清残留 meta（如有）
        digest_.reset();
    }
    offer_ = offer;
    active_id_ = offer.id;
    received_ = resume_at;
    expected_seq_ = static_cast<int>(resume_at / offer.chunk_size);
    active_ = true;
    write_resume_meta();
    QJsonObject accept_body;
    accept_body[QStringLiteral("id")] = offer.id;
    accept_body[QStringLiteral("offset")] = static_cast<double>(received_);
    transport_->send_frame(make_transfer_frame(TransferFrame::kAccept,
                                               accept_body));
    arm_watchdog();
}

void FileTransferReceiver::on_chunk(const QJsonObject& body,
                                    const QByteArray& payload)
{
    if (!active_) {
        return;
    }
    if (body.value(QStringLiteral("id")).toString() != active_id_) {
        return;
    }
    const int seq = body.value(QStringLiteral("seq")).toInt(-1);
    const qint64 offset = static_cast<qint64>(
        body.value(QStringLiteral("offset")).toDouble());
    if (seq != expected_seq_ || offset != received_ ||
        payload.size() != body.value(QStringLiteral("size")).toInt()) {
        fail_active(QStringLiteral("sequence"));
        return;
    }
    if (received_ + static_cast<qint64>(payload.size()) > offer_.size) {
        fail_active(QStringLiteral("size"));
        return;
    }
    if (part_file_->write(payload) != payload.size()) {
        fail_active(QStringLiteral("io"));
        return;
    }
    digest_.addData(payload);
    received_ += payload.size();
    ++expected_seq_;

    QJsonObject ack;
    ack[QStringLiteral("id")] = active_id_;
    ack[QStringLiteral("seq")] = seq;
    ack[QStringLiteral("offset")] = static_cast<double>(received_);
    transport_->send_frame(make_transfer_frame(TransferFrame::kAck, ack));
    emit progress(received_, offer_.size);
    arm_watchdog();
}

void FileTransferReceiver::on_done(const QJsonObject& body)
{
    if (!active_ || body.value(QStringLiteral("id")).toString() != active_id_) {
        return;
    }
    if (received_ != offer_.size ||
        QString::fromLatin1(digest_.result().toHex()) != offer_.sha256_hex) {
        fail_active(QStringLiteral("digest"));
        return;
    }
    const QString part_path = part_file_->fileName();
    const QString final_path = QDir(save_dir_).filePath(offer_.name);
    part_file_->close();
    part_file_.reset();
    if (!QFile::rename(part_path, final_path)) {
        QFile::remove(part_path);
        finish(QStringLiteral("io"), /*keep_part=*/false);
        return;
    }
    QFile::remove(resume_meta_path());  // 改名后无续传基准
    finish(QString(), /*keep_part=*/false);  // 成功
}

void FileTransferReceiver::fail_active(const QString& reason)
{
    if (!active_) {
        return;
    }
    finish(reason, /*keep_part=*/false);  // 坏数据：清 .part
}

QString FileTransferReceiver::resume_meta_path() const
{
    return QDir(save_dir_).filePath(offer_.name + QStringLiteral(".part.meta"));
}

void FileTransferReceiver::write_resume_meta() const
{
    QJsonObject meta;
    meta[QStringLiteral("id")] = offer_.id;
    meta[QStringLiteral("name")] = offer_.name;
    meta[QStringLiteral("size")] = static_cast<double>(offer_.size);
    meta[QStringLiteral("sha256")] = offer_.sha256_hex;
    meta[QStringLiteral("chunk")] = offer_.chunk_size;
    QFile file(resume_meta_path());
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(QJsonDocument(meta).toJson(QJsonDocument::Compact));
    }
}

bool FileTransferReceiver::resume_offset_for(const FileTransferOffer& offer,
                                             qint64& offset)
{
    QFile meta_file(QDir(save_dir_).filePath(
        offer.name + QStringLiteral(".part.meta")));
    if (!meta_file.open(QIODevice::ReadOnly)) {
        return false;
    }
    const QByteArray meta_raw = meta_file.readAll();
    const QJsonObject meta = QJsonDocument::fromJson(meta_raw).object();
    if (meta.value(QStringLiteral("id")).toString() != offer.id ||
        meta.value(QStringLiteral("sha256")).toString() != offer.sha256_hex) {
        return false;  // 换文件/换内容：旧基准作废
    }
    QFileInfo part_info(QDir(save_dir_).filePath(
        offer.name + QStringLiteral(".part")));
    if (!part_info.isFile()) {
        return false;
    }
    const qint64 have = part_info.size();
    if (have < 0 || have > offer.size) {
        return false;  // 越界基准不可信
    }
    offset = have;
    return true;
}

void FileTransferReceiver::discard_resume_state(const QString& part_path)
{
    QFile::remove(part_path + QStringLiteral(".meta"));
}

void FileTransferReceiver::finish(const QString& reason, bool keep_part)
{
    const bool ok = reason.isEmpty();
    const QString id = active_id_;
    active_ = false;
    active_id_.clear();
    watchdog_.stop();
    if (part_file_) {
        const QString part_path = part_file_->fileName();
        part_file_->close();
        part_file_.reset();
        if (!ok && !keep_part) {
            // 坏数据失败清半成品；链路中断保留作续传基准
            QFile::remove(part_path);
            QFile::remove(part_path + QStringLiteral(".meta"));
        }
    }
    if (transport_) {
        QJsonObject body;
        body[QStringLiteral("id")] = id;
        body[QStringLiteral("ok")] = ok;
        if (!ok) {
            body[QStringLiteral("reason")] = reason;
        }
        transport_->send_frame(make_transfer_frame(TransferFrame::kResult,
                                                   body));
    }
    emit finished(id, ok, reason);
}

void FileTransferReceiver::arm_watchdog()
{
    if (watchdog_.interval() > 0) {
        watchdog_.start();
    }
}

// ============================================================
// TCP 回环适配
// ============================================================

TcpTransferTransport::TcpTransferTransport(QTcpSocket* socket,
                                           QObject* parent)
    : TransferTransport(parent)
    , socket_(socket)
{
    socket_->setParent(this);
    connect(socket_, &QTcpSocket::readyRead, this,
            &TcpTransferTransport::on_ready_read);
}

TcpTransferTransport::~TcpTransferTransport() = default;

void TcpTransferTransport::send_frame(const QByteArray& frame)
{
    QByteArray wire;
    const quint32 total = static_cast<quint32>(frame.size());
    wire.append(static_cast<char>((total >> 24) & 0xFF));
    wire.append(static_cast<char>((total >> 16) & 0xFF));
    wire.append(static_cast<char>((total >> 8) & 0xFF));
    wire.append(static_cast<char>(total & 0xFF));
    wire.append(frame);
    socket_->write(wire);
}

void TcpTransferTransport::on_ready_read()
{
    buffer_.append(socket_->readAll());
    while (buffer_.size() >= 4) {
        const quint32 total = (static_cast<quint32>(
                                   static_cast<quint8>(buffer_.at(0))) << 24) |
                              (static_cast<quint32>(
                                   static_cast<quint8>(buffer_.at(1))) << 16) |
                              (static_cast<quint32>(
                                   static_cast<quint8>(buffer_.at(2))) << 8) |
                              static_cast<quint32>(
                                  static_cast<quint8>(buffer_.at(3)));
        if (total > (64u << 20) || buffer_.size() - 4 < total) {
            if (total > (64u << 20)) {
                buffer_.clear();  // 越界长度：丢弃防内存放大
                return;
            }
            break;  // 未凑齐一帧
        }
        const QByteArray frame = buffer_.mid(4, static_cast<int>(total));
        buffer_.remove(0, 4 + static_cast<int>(total));
        emit frame_received(frame);
    }
}

TcpTransferListener::TcpTransferListener(QObject* parent)
    : QObject(parent)
    , server_(new QTcpServer(this))
{
    connect(server_, &QTcpServer::newConnection, this,
            &TcpTransferListener::on_new_connection);
}

TcpTransferListener::~TcpTransferListener() = default;

bool TcpTransferListener::start(quint16 port)
{
    return server_->listen(QHostAddress::LocalHost, port);
}

quint16 TcpTransferListener::port() const
{
    return server_->serverPort();
}

void TcpTransferListener::on_new_connection()
{
    while (QTcpSocket* socket = server_->nextPendingConnection()) {
        emit connection_ready(new TcpTransferTransport(socket, this));
    }
}

} // namespace falcon::desktop
