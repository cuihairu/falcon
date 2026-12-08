/**
 * @file fake_accountd.hpp
 * @brief 回环假 accountd（供桌面账号客户端 / 账号页测试共用）
 *
 * QTcpServer + 极简 HTTP/1.1 解析（请求行 + Content-Length 体），
 * Connection: close 应答。脚本化应答：set_next_result 静态应答，
 * set_handler 按请求路由（同一端点在不同测试里返回不同形态）。
 *
 * 无 Q_OBJECT：不声明自有信号/槽，QObject::connect(lambda) 只需 QObject
 * 基类（QTcpServer），省掉 AUTOMOC 对测试 .cpp 的 .moc 依赖。
 *
 * 事件循环纪律：waitForReadyRead 不处理事件，同线程服务器端永不触发会
 * 死锁——所有等待一律 processEvents 驱动（与 ipc_server_test 同纪律）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QHostAddress>
#include <QLatin1String>
#include <QMap>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QQueue>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>

#include <functional>

namespace falcon::desktop::test {

/** 假 accountd 收到的请求（Authorization / Content-Type 原文保留） */
struct RecordedRequest {
    QString method;
    QString path;
    QString authorization;
    QString content_type;
    QByteArray body;
};

/** 脚本化应答 */
struct ScriptResult {
    int status = 200;
    QByteArray content_type = "application/json";
    QByteArray body;
};

/** 事件循环自旋（替代 waitForReadyRead，理由见文件头） */
inline bool spin_until(const std::function<bool()>& pred, int timeout_ms = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!pred()) {
        if (timer.elapsed() >= timeout_ms) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(5);
    }
    return true;
}

/** 假用户体（falcon_id / email / nickname / avatar_url / email_verified） */
inline QJsonObject user_object(const QString& id = "usr_1",
                                const QString& email = "a@b.com",
                                const QString& nickname = "Falcon",
                                bool verified = true)
{
    QJsonObject o;
    o["falcon_id"] = id;
    o["email"] = email;
    o["nickname"] = nickname;
    o["avatar_url"] = "https://cdn.example/avatar/usr_1.png";
    o["email_verified"] = verified;
    return o;
}

inline ScriptResult json_result(int status, const QJsonObject& obj)
{
    ScriptResult r;
    r.status = status;
    r.body = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    return r;
}

inline ScriptResult error_result(int status, const QString& code,
                                  const QString& message)
{
    QJsonObject err;
    err["code"] = code;
    err["message"] = message;
    QJsonObject obj;
    obj["error"] = err;
    return json_result(status, obj);
}

/** 一次成功的 verify-code 应答（access + refresh + user） */
inline ScriptResult verify_ok(const QString& access = "at_1",
                              const QString& refresh = "rt_1")
{
    QJsonObject obj;
    obj["access_token"] = access;
    obj["refresh_token"] = refresh;
    obj["expires_in"] = 3600;
    obj["user"] = user_object();
    return json_result(200, obj);
}

/** 回环假 accountd：监听本机随机端口，按脚本应答 */
class FakeAccountd : public QTcpServer
{
public:
    bool start()
    {
        if (!listen(QHostAddress::LocalHost)) {
            return false;
        }
        return serverPort() != 0;
    }

    QString url() const
    {
        return QStringLiteral("http://127.0.0.1:%1").arg(serverPort());
    }

    /** 脚本化应答：入队 FIFO；队列耗尽后回落到最后一份（sticky 兜底） */
    void set_next_result(const ScriptResult& r)
    {
        next_ = r;              // 兜底默认：队列取空后仍沿用最后一份
        queue_.enqueue(r);      // 多步脚本按序消费（201 之后紧跟重拉）
    }

    void set_handler(const std::function<ScriptResult(const RecordedRequest&)>& h)
    {
        handler_ = h;
    }

    QList<RecordedRequest> requests() const
    {
        return requests_;
    }

protected:
    void incomingConnection(qintptr handle) override
    {
        auto* socket = new QTcpSocket(this);
        if (!socket->setSocketDescriptor(handle)) {
            socket->deleteLater();
            return;
        }
        buffers_.insert(socket, QByteArray());
        QObject::connect(socket, &QTcpSocket::readyRead, this, [this, socket]() {
            on_ready_read(socket);
        });
        QObject::connect(socket, &QAbstractSocket::disconnected, socket,
                         &QObject::deleteLater);
    }

private:
    // 取下一份脚本化应答：有队列先出队，队列空则沿用最后一份
    ScriptResult take_next()
    {
        if (!queue_.isEmpty()) {
            const ScriptResult r = queue_.dequeue();
            next_ = r;   // 出队同步更新兜底，保证队列耗尽后行为一致
            return r;
        }
        return next_;
    }

    void on_ready_read(QTcpSocket* socket)
    {
        buffers_[socket] += socket->readAll();
        while (try_handle_one(socket)) {
            // 逐条处理 keep-alive 管道中的请求
        }
    }

    // 解析一条完整请求；返回 false 表示还差字节
    bool try_handle_one(QTcpSocket* socket)
    {
        QByteArray& buf = buffers_[socket];
        const int header_end = buf.indexOf("\r\n\r\n");
        if (header_end < 0) {
            return false;
        }
        const QByteArray head = buf.left(header_end);
        const QList<QByteArray> lines = head.split('\n');
        if (lines.isEmpty()) {
            return false;
        }
        const QByteArray request_line = lines.first().trimmed();
        const QList<QByteArray> parts = request_line.split(' ');
        if (parts.size() < 2) {
            return false;
        }
        int content_length = 0;
        for (int i = 1; i < lines.size(); ++i) {
            const QByteArray line = lines[i];
            const int colon = line.indexOf(':');
            if (colon < 0) {
                continue;
            }
            const QByteArray key = line.left(colon).trimmed().toLower();
            const QByteArray value = line.mid(colon + 1).trimmed();
            if (key == "content-length") {
                content_length = value.toInt();
            }
        }
        const int body_offset = header_end + 4;
        if (buf.size() - body_offset < content_length) {
            return false;    // 体未收齐
        }
        RecordedRequest req;
        req.method = QString::fromLatin1(parts[0]);
        req.path = QString::fromLatin1(parts[1]);
        req.body = buf.mid(body_offset, content_length);
        for (int i = 1; i < lines.size(); ++i) {
            const QByteArray line = lines[i];
            const int colon = line.indexOf(':');
            if (colon < 0) {
                continue;
            }
            const QByteArray key = line.left(colon).trimmed().toLower();
            const QByteArray value = line.mid(colon + 1).trimmed();
            if (key == "authorization") {
                req.authorization = QString::fromUtf8(value);
            } else if (key == "content-type") {
                req.content_type = QString::fromUtf8(value);
            }
        }
        requests_.append(req);
        buf.remove(0, body_offset + content_length);

        ScriptResult result = handler_ ? handler_(req) : take_next();
        write_response(socket, result);
        return true;
    }

    static void write_response(QTcpSocket* socket, const ScriptResult& r)
    {
        QByteArray raw = "HTTP/1.1 " + QByteArray::number(r.status) + " ";
        raw += reason_phrase(r.status);
        raw += "\r\n";
        raw += "Content-Type: " + r.content_type + "\r\n";
        raw += "Content-Length: " + QByteArray::number(r.body.size()) + "\r\n";
        raw += "Connection: close\r\n\r\n";
        raw += r.body;
        socket->write(raw);
    }

    static const char* reason_phrase(int status)
    {
        switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 409: return "Conflict";
        case 429: return "Too Many Requests";
        default: return "OK";
        }
    }

    QMap<QTcpSocket*, QByteArray> buffers_;
    QQueue<ScriptResult> queue_;
    ScriptResult next_;
    std::function<ScriptResult(const RecordedRequest&)> handler_;
    QList<RecordedRequest> requests_;
};

} // namespace falcon::desktop::test
