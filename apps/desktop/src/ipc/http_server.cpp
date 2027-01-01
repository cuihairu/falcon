/**
 * @file http_server.cpp
 * @brief Localhost HTTP server for browser-extension IPC
 * @author Falcon Team
 * @date 2025-12-29
 */

#include "http_server.hpp"

#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include <QTimer>
#include <QSettings>
#include <QDateTime>

namespace falcon::desktop {

namespace {
constexpr int kMaxRequestBytes = 256 * 1024;

QByteArray status_text(int code)
{
    switch (code) {
    case 200: return "OK";
    case 202: return "Accepted";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 503: return "Service Unavailable";
    case 413: return "Payload Too Large";
    case 500: return "Internal Server Error";
    default: return "OK";
    }
}

QByteArray to_lower_ascii(QByteArray s)
{
    for (auto& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return s;
}
} // namespace

HttpIpcServer::HttpIpcServer(QObject* parent)
    : QObject(parent)
{
    connect(&server_, &QTcpServer::newConnection, this, &HttpIpcServer::on_new_connection);
}

bool HttpIpcServer::start(quint16 port)
{
    stop();

    if (!server_.listen(QHostAddress::LocalHost, port)) {
        port_ = 0;
        return false;
    }

    port_ = server_.serverPort();
    return true;
}

void HttpIpcServer::stop()
{
    if (server_.isListening()) {
        server_.close();
    }
    port_ = 0;
}

void HttpIpcServer::on_new_connection()
{
    while (server_.hasPendingConnections()) {
        QTcpSocket* socket = server_.nextPendingConnection();
        if (!socket) {
            continue;
        }

        connect(socket, &QTcpSocket::readyRead, this, [this, socket]() { handle_socket(socket); });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }
}

void HttpIpcServer::handle_socket(QTcpSocket* socket)
{
    if (socket->property("falcon_rejected").toBool()) {
        socket->readAll();
        return;
    }
    QByteArray buffer = socket->property("falcon_http_buffer").toByteArray();
    buffer += socket->read(kMaxRequestBytes + 1 - buffer.size());
    socket->setProperty("falcon_http_buffer", buffer);

    HttpRequest req;
    QByteArray error;
    const ParseResult parse_result = buffer.size() > kMaxRequestBytes
        ? ParseResult::TooLarge : parse_http_request(buffer, req, error);
    if (parse_result == ParseResult::TooLarge) {
        // Closing with unread input on Windows can reset the connection before
        // the peer consumes the 413. Drain pending bytes for one bounded grace period.
        socket->setProperty("falcon_rejected", true);
        socket->setProperty("falcon_http_buffer", QVariant{});
        write_text(socket, 413, "Request too large", "Access-Control-Allow-Origin: *\r\n");
        socket->readAll();
        QTimer::singleShot(250, socket, [socket] { socket->disconnectFromHost(); });
        return;
    }
    if (parse_result == ParseResult::Incomplete) {
        return;
    }
    if (parse_result == ParseResult::Error) {
        write_text(socket, 400, error.isEmpty() ? QByteArray("Bad request") : error);
        socket->disconnectFromHost();
        return;
    }

    const QByteArray method = to_lower_ascii(req.method);
    const QByteArray path = req.path;

    if (method == "options") {
        write_text(
            socket,
            200,
            "OK",
            "Access-Control-Allow-Origin: *\r\n"
            "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
            "Access-Control-Allow-Headers: content-type\r\n"
        );
        socket->disconnectFromHost();
        return;
    }

    const QByteArray cors_headers =
        "Access-Control-Allow-Origin: *\r\n"
        "Content-Type: application/json; charset=utf-8\r\n";

    if (method == "get") {
        // 只读查询端点（浏览器扩展任务面板/连通性探测）：
        // /v1/health 无副作用，/v1/tasks 与 /v1/stats 走注入的快照提供者
        if (path == "/v1/health") {
            write_json(socket, 200, R"({"ok":true,"name":"falcon-desktop","api":"v1","batchPreview":true})", cors_headers);
            socket->disconnectFromHost();
            return;
        }
        if (path == "/v1/tasks") {
            if (!tasks_provider_) {
                write_json(socket, 503, R"({"ok":false,"error":"tasks provider not ready"})", cors_headers);
            } else {
                write_json(socket, 200, tasks_provider_(), cors_headers);
            }
            socket->disconnectFromHost();
            return;
        }
        if (path == "/v1/stats") {
            if (!stats_provider_) {
                write_json(socket, 503, R"({"ok":false,"error":"stats provider not ready"})", cors_headers);
            } else {
                write_json(socket, 200, stats_provider_(), cors_headers);
            }
            socket->disconnectFromHost();
            return;
        }
        write_text(socket, 404, "Not found");
        socket->disconnectFromHost();
        return;
    }

    if (method != "post") {
        write_text(socket, 405, "Method not allowed");
        socket->disconnectFromHost();
        return;
    }

    if (path != "/v1/add" && path != "/v1/add-batch") {
        write_text(socket, 404, "Not found");
        socket->disconnectFromHost();
        return;
    }

    const QJsonDocument doc = QJsonDocument::fromJson(req.body);
    if (!doc.isObject()) {
        write_text(socket, 400, "Invalid JSON");
        socket->disconnectFromHost();
        return;
    }

    const QJsonObject obj = doc.object();
    if (path == "/v1/add-batch") {
        const auto links = obj.value("urls").toArray();
        const auto content_type = header_value(req.headers, "content-type").split(';').first().trimmed();
        const auto origin = header_value(req.headers, "origin");
        bool valid = !links.isEmpty() && links.size() <= 500
                     && content_type.toLower() == "application/json"
                     && (origin.isEmpty() || origin.startsWith("chrome-extension://")
                         || origin.startsWith("moz-extension://"));
        QStringList urls;
        for (const auto& value : links) {
            if (!valid) break;
            const auto text = value.toString().trimmed();
            const QUrl parsed(text, QUrl::StrictMode);
            valid = parsed.isValid() && !parsed.host().isEmpty() && parsed.userInfo().isEmpty()
                    && (parsed.scheme() == "http" || parsed.scheme() == "https")
                    && !text.contains('\n') && !text.contains('\r');
            urls.append(text);
        }
        // Only pass the addresses to a confirmation window. No external options,
        // credentials, output paths or unattended creation are accepted here.
        if (!valid) write_json(socket, 400, R"({"ok":false,"error":"invalid batch"})", cors_headers);
        else if (!batch_handler_) write_json(socket, 503, R"({"ok":false,"error":"not ready"})", cors_headers);
        else if (!batch_handler_(urls)) write_json(socket, 409, R"({"ok":false,"error":"busy"})", cors_headers);
        else write_json(socket, 202, R"({"ok":true,"pending":true})", cors_headers);
        socket->disconnectFromHost();
        return;
    }
    const QString url = obj.value("url").toString().trimmed();
    if (url.isEmpty()) {
        write_text(socket, 400, "Missing url");
        socket->disconnectFromHost();
        return;
    }

    IncomingDownloadRequest request;
    request.url = url;
    request.filename = obj.value("filename").toString().trimmed();
    request.referrer = obj.value("referrer").toString();
    request.user_agent = obj.value("user_agent").toString();
    request.cookies = obj.value("cookies").toString();
    request.size = obj.value("size").toVariant().toLongLong();
    if (request.size < 0) request.size = -1;

    // Keep a local, cookie-free history for the desktop resource sniffer page.
    // It is an observation inbox, not a download record or a remote share.
    QSettings settings;
    QVariantList history = settings.value(QStringLiteral("desktop/sniff_resources")).toList();
    QVariantMap entry;
    entry.insert(QStringLiteral("url"), request.url);
    entry.insert(QStringLiteral("filename"), request.filename);
    entry.insert(QStringLiteral("source"), request.referrer);
    entry.insert(QStringLiteral("size"), request.size);
    entry.insert(QStringLiteral("time"), QDateTime::currentDateTime().toString(Qt::ISODate));
    history.prepend(entry);
    while (history.size() > 200) history.removeLast();
    settings.setValue(QStringLiteral("desktop/sniff_resources"), history);

    // 先应答再派发：download_requested 是同线程直连，on_download_requested
    // 会弹模态添加对话框并阻塞到用户操作——若先 emit 再应答，202 会被
    // 对话框生命周期绑架（发送方 1.5s 超时必然先到，扩展误判不可达）。
    // 202 = "请求已被桌面端受理"，后续由对话框决定是否创建任务。
    write_json(
        socket,
        202,
        R"({"ok":true})",
        "Access-Control-Allow-Origin: *\r\n"
        "Content-Type: application/json; charset=utf-8\r\n"
    );
    socket->disconnectFromHost();

    emit download_requested(request);
}

HttpIpcServer::ParseResult HttpIpcServer::parse_http_request(
    const QByteArray& data,
    HttpRequest& out_request,
    QByteArray& out_error
)
{
    const qsizetype header_end = data.indexOf("\r\n\r\n");
    if (header_end < 0) {
        return ParseResult::Incomplete;
    }

    const QByteArray header = data.left(header_end);
    const QList<QByteArray> lines = header.split('\n');
    if (lines.isEmpty()) {
        out_error = "Empty request";
        return ParseResult::Error;
    }

    const QByteArray request_line = lines[0].trimmed();
    const QList<QByteArray> parts = request_line.split(' ');
    if (parts.size() < 3) {
        out_error = "Invalid request line";
        return ParseResult::Error;
    }

    out_request.method = parts[0].trimmed();
    out_request.path = parts[1].trimmed();
    out_request.version = parts[2].trimmed();

    out_request.headers.clear();
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines[i].trimmed();
        if (line.isEmpty()) {
            continue;
        }
        const qsizetype colon = line.indexOf(':');
        if (colon <= 0) {
            continue;
        }
        const QByteArray key = to_lower_ascii(line.left(colon).trimmed());
        const QByteArray val = line.mid(colon + 1).trimmed();
        out_request.headers.insert(key, val);
    }

    const QByteArray cl = header_value(out_request.headers, "content-length");
    int content_len = 0;
    if (!cl.isEmpty()) {
        bool ok = false;
        content_len = cl.toInt(&ok);
        if (!ok || content_len < 0) {
            out_error = "Invalid Content-Length";
            return ParseResult::Error;
        }
    }

    if (content_len > kMaxRequestBytes - header_end - 4) return ParseResult::TooLarge;
    const QByteArray body = data.mid(header_end + 4);
    if (content_len > 0) {
        if (body.size() < content_len) {
            return ParseResult::Incomplete;
        }
        out_request.body = body.left(content_len);
        return ParseResult::Ok;
    }

    out_request.body = body;
    return ParseResult::Ok;
}

QByteArray HttpIpcServer::header_value(const QHash<QByteArray, QByteArray>& headers, const QByteArray& key_lower)
{
    auto it = headers.find(key_lower);
    if (it == headers.end()) {
        return {};
    }
    return it.value();
}

void HttpIpcServer::write_json(QTcpSocket* socket, int status, const QByteArray& json, const QByteArray& extra_headers)
{
    write_text(socket, status, json, extra_headers);
}

void HttpIpcServer::write_text(QTcpSocket* socket, int status, const QByteArray& text, const QByteArray& extra_headers)
{
    QByteArray response;
    response += "HTTP/1.1 ";
    response += QByteArray::number(status);
    response += ' ';
    response += status_text(status);
    response += "\r\n";
    response += "Connection: close\r\n";
    response += "Content-Length: ";
    response += QByteArray::number(text.size());
    response += "\r\n";
    if (!extra_headers.isEmpty()) {
        response += extra_headers;
        if (!extra_headers.endsWith("\r\n")) {
            response += "\r\n";
        }
    }
    response += "\r\n";
    response += text;
    socket->write(response);
    socket->flush();
}

} // namespace falcon::desktop
