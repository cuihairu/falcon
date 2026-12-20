#include "localsend_transfer_service.hpp"

#include "nearby_browser.hpp"

#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>

namespace falcon::desktop {
namespace {

constexpr int kRequestTimeoutMs = 30000;
constexpr QLatin1String kApiPrefix("/api/localsend/v2/");

bool status_ok(QNetworkReply* reply) {
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    return reply->error() == QNetworkReply::NoError && status >= 200 && status < 300;
}

QString error_text(QNetworkReply* reply) {
    if (reply->error() != QNetworkReply::NoError) return reply->errorString();
    return QStringLiteral("LocalSend 接收端返回 HTTP %1")
        .arg(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt());
}

}  // namespace

LocalSendTransferService::LocalSendTransferService(QNetworkAccessManager* nam,
                                                   QObject* parent)
    : QObject(parent), nam_(nam) {
    if (!nam_) {
        owned_nam_ = new QNetworkAccessManager(this);
        nam_ = owned_nam_;
    }
}

LocalSendTransferService::~LocalSendTransferService() = default;

bool LocalSendTransferService::supported(const NearbyDevice& device) {
    if (device.channel != QStringLiteral("LocalSend") || !device.compatible ||
        device.addresses.isEmpty()) {
        return false;
    }
    const QString protocol = device.localsend_protocol.trimmed();
    // Empty protocol means an older announcement; LocalSend v2 defaults to
    // HTTPS, which we cannot verify without a certificate fingerprint.
    return protocol.compare(QStringLiteral("http"), Qt::CaseInsensitive) == 0;
}

void LocalSendTransferService::send_file(
    const NearbyDevice& device, const QString& file_path,
    std::function<void(const LocalSendSendResult&)> done) {
    const auto finish = [done](bool ok, const QString& error, const QString& session) {
        if (done) done(LocalSendSendResult{ok, error, session});
    };

    if (!supported(device)) {
        finish(false, QStringLiteral("该 LocalSend 设备未公告可验证的 HTTP 传输端点"), {});
        return;
    }

    QFile file(file_path);
    if (!file.open(QIODevice::ReadOnly)) {
        finish(false, file.errorString(), {});
        return;
    }
    const auto file_size = static_cast<qint64>(file.size());
    if (file_size <= 0) {
        finish(false, QStringLiteral("不能发送空文件"), {});
        return;
    }

    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) hash.addData(file.read(64 * 1024));
    const QString sha256 = QString::fromLatin1(hash.result().toHex());
    file.close();

    const QString file_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString fingerprint = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QFileInfo info(file_path);

    QJsonObject file_meta;
    file_meta.insert(QStringLiteral("id"), file_id);
    file_meta.insert(QStringLiteral("fileName"), info.fileName());
    file_meta.insert(QStringLiteral("size"), file_size);
    file_meta.insert(QStringLiteral("fileType"), QStringLiteral("application/octet-stream"));
    file_meta.insert(QStringLiteral("sha256"), sha256);

    QJsonObject device_info;
    device_info.insert(QStringLiteral("alias"), QStringLiteral("Falcon"));
    device_info.insert(QStringLiteral("version"), QStringLiteral("2.0"));
    device_info.insert(QStringLiteral("deviceModel"), QStringLiteral("Falcon Desktop"));
    device_info.insert(QStringLiteral("deviceType"), QStringLiteral("desktop"));
    device_info.insert(QStringLiteral("fingerprint"), fingerprint);
    device_info.insert(QStringLiteral("port"), 53317);
    device_info.insert(QStringLiteral("protocol"), QStringLiteral("http"));

    QJsonObject prepare;
    prepare.insert(QStringLiteral("info"), device_info);
    QJsonObject files;
    files.insert(file_id, file_meta);
    prepare.insert(QStringLiteral("files"), files);

    const QUrl base(QStringLiteral("http://") + device.addresses.first());
    QUrl prepare_url = base;
    prepare_url.setPath(kApiPrefix + QStringLiteral("prepare-upload"));

    QNetworkRequest request(prepare_url);
    request.setHeader(QNetworkRequest::ContentTypeHeader,
                      QStringLiteral("application/json; charset=utf-8"));
    request.setTransferTimeout(kRequestTimeoutMs);
    QNetworkReply* reply = nam_->post(
        request, QJsonDocument(prepare).toJson(QJsonDocument::Compact));

    connect(reply, &QNetworkReply::finished, this, [this, reply, base, file_path,
                                                     file_id, file_size, finish]() {
        const bool ok = status_ok(reply);
        const QString error = ok ? QString() : error_text(reply);
        const QByteArray body = reply->readAll();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();

        if (!ok) {
            finish(false, error, {});
            return;
        }
        if (status == 204) {
            finish(true, {}, {});
            return;
        }

        QJsonParseError parse_error{};
        const QJsonDocument document = QJsonDocument::fromJson(body, &parse_error);
        if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
            finish(false, QStringLiteral("LocalSend 准备响应无效"), {});
            return;
        }
        const QJsonObject object = document.object();
        const QString session = object.value(QStringLiteral("sessionId")).toString();
        const QString token = object.value(QStringLiteral("files")).toObject()
                                  .value(file_id).toString();
        if (session.isEmpty() || token.isEmpty()) {
            finish(false, QStringLiteral("LocalSend 准备响应缺少 sessionId/token"), {});
            return;
        }

        QFile upload(file_path);
        if (!upload.open(QIODevice::ReadOnly)) {
            finish(false, upload.errorString(), session);
            return;
        }
        const QByteArray payload = upload.readAll();
        if (payload.size() != file_size) {
            finish(false, QStringLiteral("读取待发送文件失败"), session);
            return;
        }

        QUrl upload_url = base;
        upload_url.setPath(kApiPrefix + QStringLiteral("upload"));
        QUrlQuery query;
        query.addQueryItem(QStringLiteral("sessionId"), session);
        query.addQueryItem(QStringLiteral("fileId"), file_id);
        query.addQueryItem(QStringLiteral("token"), token);
        upload_url.setQuery(query);

        QNetworkRequest upload_request(upload_url);
        upload_request.setHeader(QNetworkRequest::ContentTypeHeader,
                                 QStringLiteral("application/octet-stream"));
        upload_request.setHeader(QNetworkRequest::ContentLengthHeader, payload.size());
        upload_request.setTransferTimeout(kRequestTimeoutMs);
        QNetworkReply* upload_reply = nam_->post(upload_request, payload);
        connect(upload_reply, &QNetworkReply::finished, this,
                [upload_reply, finish, session]() {
                    const bool upload_ok = status_ok(upload_reply);
                    const QString upload_error =
                        upload_ok ? QString() : error_text(upload_reply);
                    upload_reply->deleteLater();
                    finish(upload_ok, upload_error, session);
                });
    });
}

}  // namespace falcon::desktop
