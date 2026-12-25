/**
 * @file nas_task_client.cpp
 * @brief NAS task client implementation (todo NAS-014).
 */

#include "nas_task_client.hpp"

#include "nas_claim_signer.hpp"

#include <rpc/json_rpc_client.hpp>

#include <QObject>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <memory>

namespace falcon::desktop {
namespace {

namespace rpc = falcon::daemon::rpc;
using nlohmann::json;

/// Every RPC call gets its own client instance: the claim carries a
/// single-use nonce, so it must be rebuilt per request.
std::unique_ptr<rpc::JsonRpcClient> make_client(const QString& endpoint,
                                                const QString& secret,
                                                const NasClaimSigner* signer,
                                                QString* error) {
    if (!signer || !signer->ready()) {
        if (error) {
            *error = QObject::tr("本机设备身份不可用；请先完成账号登录与设备绑定。");
        }
        return nullptr;
    }
    const std::string claim = signer->make_claim();
    if (claim.empty()) {
        if (error) *error = QObject::tr("设备签名失败，无法发起请求。");
        return nullptr;
    }

    rpc::JsonRpcClientConfig config;
    config.url = endpoint.toStdString();
    config.secret = secret.toStdString();
    config.device_id = claim;
    config.timeout_seconds = 30;
    return std::make_unique<rpc::JsonRpcClient>(std::move(config));
}

QString qstring(const json& value) {
    return value.is_string() ? QString::fromStdString(value.get<std::string>())
                             : QString{};
}

qint64 parse_count(const json& value) {
    if (value.is_string()) {
        try {
            return std::stoll(value.get<std::string>());
        } catch (...) {
            return 0;
        }
    }
    return value.is_number() ? value.get<qint64>() : 0;
}

/// Display name: first file path basename, else the first URI, else the gid.
QString display_name(const json& snapshot) {
    if (snapshot.contains("files") && snapshot["files"].is_array() &&
        !snapshot["files"].empty()) {
        const json& first = snapshot["files"].front();
        if (first.is_object() && first.contains("path") &&
            first["path"].is_string()) {
            QString path = qstring(first["path"]);
            const int slash =
                std::max(path.lastIndexOf(QLatin1Char('/')),
                         path.lastIndexOf(QLatin1Char('\\')));
            if (slash >= 0) path = path.mid(slash + 1);
            if (!path.isEmpty()) return path;
        }
    }
    if (snapshot.contains("uris") && snapshot["uris"].is_array() &&
        !snapshot["uris"].empty()) {
        const json& first = snapshot["uris"].front();
        if (first.is_object() && first.contains("uri")) {
            QString uri = qstring(first["uri"]);
            const int slash = uri.lastIndexOf('/');
            if (slash >= 0 && slash + 1 < uri.size()) return uri.mid(slash + 1);
            return uri;
        }
    }
    return qstring(snapshot.value("gid", json{}));
}

void append_entries(const json& array, std::vector<NasTaskEntry>& out) {
    if (!array.is_array()) return;
    for (const json& snapshot : array) {
        if (!snapshot.is_object()) continue;
        NasTaskEntry entry;
        entry.gid = qstring(snapshot.value("gid", json{}));
        entry.status = qstring(snapshot.value("status", json{}));
        entry.total_bytes = parse_count(snapshot.value("totalLength", json{}));
        entry.completed_bytes =
            parse_count(snapshot.value("completedLength", json{}));
        entry.name = display_name(snapshot);
        if (!entry.gid.isEmpty()) out.push_back(std::move(entry));
    }
}

template <typename T>
NasTaskResult<T> call_error(const rpc::JsonRpcError& err) {
    NasTaskResult<T> result;
    result.error = QStringLiteral("%1 (%2)")
                       .arg(QString::fromStdString(err.message))
                       .arg(err.code);
    return result;
}

template <typename T>
NasTaskResult<T> transport_error(const QString& message) {
    NasTaskResult<T> result;
    result.error = message;
    return result;
}

} // namespace

NasTaskClient::NasTaskClient(QString endpoint, QString secret,
                             const NasClaimSigner* signer)
    : endpoint_(std::move(endpoint)),
      secret_(std::move(secret)),
      signer_(signer) {}

QString NasTaskClient::device_fingerprint() const {
    return signer_ && signer_->ready()
               ? QString::fromStdString(signer_->fingerprint())
               : QString{};
}

NasTaskResult<std::vector<NasTaskEntry>> NasTaskClient::list_tasks() const {
    QString error;
    auto client = make_client(endpoint_, secret_, signer_, &error);
    if (!client) return transport_error<std::vector<NasTaskEntry>>(error);

    NasTaskResult<std::vector<NasTaskEntry>> result;
    for (const char* method :
         {"tellActive", "tellWaiting", "tellStopped"}) {
        rpc::JsonRpcError err;
        auto response = client->call(method, json::array(), &err);
        if (!response) return call_error<std::vector<NasTaskEntry>>(err);
        append_entries(*response, result.value);
    }
    return result;
}

NasTaskResult<bool> NasTaskClient::pause_task(const QString& gid) const {
    QString error;
    auto client = make_client(endpoint_, secret_, signer_, &error);
    if (!client) return transport_error<bool>(error);
    rpc::JsonRpcError err;
    if (!client->pause(gid.toStdString(), &err)) return call_error<bool>(err);
    return {true, {}};
}

NasTaskResult<bool> NasTaskClient::resume_task(const QString& gid) const {
    QString error;
    auto client = make_client(endpoint_, secret_, signer_, &error);
    if (!client) return transport_error<bool>(error);
    rpc::JsonRpcError err;
    if (!client->unpause(gid.toStdString(), &err)) return call_error<bool>(err);
    return {true, {}};
}

NasTaskResult<bool> NasTaskClient::remove_task(const QString& gid) const {
    QString error;
    auto client = make_client(endpoint_, secret_, signer_, &error);
    if (!client) return transport_error<bool>(error);
    rpc::JsonRpcError err;
    if (!client->remove(gid.toStdString(), &err)) return call_error<bool>(err);
    return {true, {}};
}

} // namespace falcon::desktop
