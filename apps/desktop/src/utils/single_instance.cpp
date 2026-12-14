/**
 * @file single_instance.cpp
 * @brief Per-user single-instance lock and local message forwarding.
 */

#include "single_instance.hpp"

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QThread>

#include <algorithm>

namespace falcon::desktop {

SingleInstance::SingleInstance(const QString& application_key,
                               const QString& data_directory,
                               QObject* parent)
    : QObject(parent)
{
    const QByteArray key_hash = QCryptographicHash::hash(
        application_key.toUtf8(), QCryptographicHash::Sha256).toHex().left(24);
    server_name_ = QStringLiteral("falcon-%1").arg(QString::fromLatin1(key_hash));

    if (!QDir().mkpath(data_directory)) {
        error_string_ = tr("无法创建单实例锁目录：%1").arg(data_directory);
        return;
    }

    lock_file_ = std::make_unique<QLockFile>(
        QDir(data_directory).filePath(
            QStringLiteral("single-instance-%1.lock").arg(QString::fromLatin1(key_hash))));
    lock_file_->setStaleLockTime(0);
    if (!lock_file_->tryLock(0)) {
        return;
    }

    server_ = std::make_unique<QLocalServer>();
    server_->setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(server_name_);
    if (!server_->listen(server_name_)) {
        error_string_ = server_->errorString();
        server_.reset();
        lock_file_->unlock();
        lock_file_.reset();
        return;
    }

    connect(server_.get(), &QLocalServer::newConnection,
            this, &SingleInstance::accept_connections);
    primary_ = true;
}

SingleInstance::~SingleInstance()
{
    if (server_) {
        server_->close();
    }
    if (lock_file_ && lock_file_->isLocked()) {
        lock_file_->unlock();
    }
}

bool SingleInstance::forward_to_primary(
    const QString& message, std::chrono::milliseconds timeout) const
{
    QLocalSocket socket;
    QDeadlineTimer deadline(timeout);
    do {
        socket.abort();
        socket.connectToServer(server_name_, QIODevice::ReadWrite);
        const int wait_ms = std::clamp(
            static_cast<int>(deadline.remainingTime()), 1, 250);
        if (socket.waitForConnected(wait_ms)) {
            const QByteArray payload = message.toUtf8() + '\n';
            if (socket.write(payload) != payload.size()) {
                return false;
            }
            socket.flush();
            const bool written = socket.waitForBytesWritten(wait_ms);
            if (!written && socket.bytesToWrite() > 0) {
                return false;
            }
            if (!socket.waitForReadyRead((std::max)(
                    1, static_cast<int>(deadline.remainingTime())))) {
                return false;
            }
            return socket.readLine() == QByteArray("ok\n");
        }
        if (!deadline.hasExpired()) {
            QThread::msleep(25);
        }
    } while (!deadline.hasExpired());
    return false;
}

void SingleInstance::accept_connections()
{
    while (server_ && server_->hasPendingConnections()) {
        QLocalSocket* socket = server_->nextPendingConnection();
        const auto consume_message = [this, socket] {
            QByteArray data = socket->property("messageBuffer").toByteArray();
            data += socket->readAll();
            const qsizetype newline = data.indexOf('\n');
            if (newline < 0) {
                socket->setProperty("messageBuffer", data);
                return;
            }

            const QString message = QString::fromUtf8(data.left(newline));
            socket->write("ok\n");
            socket->flush();
            QMetaObject::invokeMethod(this, [this, message] {
                emit message_received(message);
            }, Qt::QueuedConnection);
            socket->disconnectFromServer();
        };
        connect(socket, &QLocalSocket::readyRead, this, consume_message);
        connect(socket, &QLocalSocket::disconnected,
                socket, &QLocalSocket::deleteLater);
        if (socket->bytesAvailable() > 0) {
            consume_message();
        }
    }
}

} // namespace falcon::desktop
