#include "diagnostics_uploader.hpp"

#include "diagnostics_store.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>

#include <algorithm>

namespace falcon::desktop {
namespace {

constexpr int kMaxAttemptsCap = 10;
constexpr int kMinRetryIntervalMs = 100;
constexpr int kMaxRetryIntervalMs = 24 * 60 * 60 * 1000;
constexpr int kRequestTimeoutMs = 10000;
constexpr int kMaxFrames = 64;
constexpr int kMaxFrameChars = 256;
constexpr int kMaxSummaryChars = 4096;
constexpr int kMaxFieldChars = 256;

const char* const kForbiddenKeys[] = {
    "raw", "raw_dump", "dump", "minidump", "attachment", "attachments",
    "file", "files", "path", "file_path", "binary", "payload",
};

bool contains_forbidden(const QJsonValue& value) {
    if (value.isObject()) {
        const QJsonObject object = value.toObject();
        for (const QString& key : object.keys()) {
            for (const char* forbidden : kForbiddenKeys) {
                if (key.compare(QString::fromLatin1(forbidden),
                                Qt::CaseInsensitive) == 0) {
                    return true;
                }
            }
            if (contains_forbidden(object.value(key))) return true;
        }
        return false;
    }
    if (value.isArray()) {
        const QJsonArray array = value.toArray();
        for (const QJsonValue& item : array) {
            if (contains_forbidden(item)) return true;
        }
    }
    return false;
}

void set_error(QString* error, const QString& message) {
    if (error) *error = message;
}

}  // namespace

DiagnosticsUploader::DiagnosticsUploader(QNetworkAccessManager* nam,
                                         const std::filesystem::path& state_dir,
                                         QObject* parent)
    : QObject(parent),
      nam_(nam),
      state_dir_(state_dir),
      state_path_(state_dir / "upload-state.json") {
    if (!nam_) {
        owned_nam_ = new QNetworkAccessManager(this);
        nam_ = owned_nam_;
    }

    retry_timer_ = new QTimer(this);
    retry_timer_->setSingleShot(true);
    connect(retry_timer_, &QTimer::timeout, this, [this] {
        if (withdraw_pending_ &&
            withdraw_attempts_ < std::max(1, config_.max_attempts)) {
            send_withdraw();
            return;
        }
        enqueue_pending();
        process_next();
    });

    sweep_timer_ = new QTimer(this);
    connect(sweep_timer_, &QTimer::timeout, this, [this] {
        enqueue_pending();
        process_next();
    });

    std::error_code ec;
    std::filesystem::create_directories(state_dir_, ec);
    load_state();
}

DiagnosticsUploader::~DiagnosticsUploader() = default;

bool DiagnosticsUploader::valid_report_id(const QString& id) {
    static const QRegularExpression pattern(
        QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,159}$"));
    return id.size() <= 160 && pattern.match(id).hasMatch();
}

QJsonObject DiagnosticsUploader::sanitize_summary(const QByteArray& json,
                                                  const QString& install_id,
                                                  QString* error) {
    set_error(error, {});
    QJsonParseError parse_error{};
    const QJsonDocument document = QJsonDocument::fromJson(json, &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isObject()) {
        set_error(error, QStringLiteral("diagnostic report is not a JSON object"));
        return {};
    }

    const QJsonObject source = document.object();
    if (contains_forbidden(source)) {
        set_error(error, QStringLiteral("diagnostic report contains a forbidden field"));
        return {};
    }

    auto string_field = [&](const char* key, int limit) -> QString {
        const QString name = QString::fromLatin1(key);
        if (!source.contains(name) || !source.value(name).isString()) return {};
        const QString value = source.value(name).toString();
        if (value.isEmpty() || value.size() > limit) return {};
        return value;
    };

    QJsonObject clean;
    const QString id = string_field("id", kMaxFieldChars);
    const QString kind = string_field("kind", kMaxFieldChars);
    const QString created_at = string_field("created_at", kMaxFieldChars);
    const QString summary = string_field("summary", kMaxSummaryChars);
    if (!valid_report_id(id) || kind.isEmpty() || created_at.isEmpty() ||
        summary.isEmpty()) {
        set_error(error, QStringLiteral("diagnostic report is missing required fields"));
        return {};
    }
    if (install_id.isEmpty() || install_id.size() > kMaxFieldChars) {
        set_error(error, QStringLiteral("install id is missing"));
        return {};
    }

    clean.insert(QStringLiteral("id"), id);
    clean.insert(QStringLiteral("kind"), kind);
    clean.insert(QStringLiteral("created_at"), created_at);
    clean.insert(QStringLiteral("summary"), summary);
    clean.insert(QStringLiteral("install_id"), install_id);

    QJsonArray frames;
    if (source.contains(QStringLiteral("frames")) &&
        source.value(QStringLiteral("frames")).isArray()) {
        const QJsonArray source_frames = source.value(QStringLiteral("frames")).toArray();
        for (const QJsonValue& frame : source_frames) {
            if (frames.size() >= kMaxFrames) break;
            if (!frame.isString()) continue;
            const QString value = frame.toString();
            if (value.isEmpty() || value.size() > kMaxFrameChars) continue;
            frames.append(value);
        }
    }
    if (!frames.isEmpty()) clean.insert(QStringLiteral("frames"), frames);

    const QString application = source.value(QStringLiteral("application")).isString()
                                    ? source.value(QStringLiteral("application")).toString()
                                    : QCoreApplication::applicationName();
    if (!application.isEmpty() && application.size() <= kMaxFieldChars) {
        clean.insert(QStringLiteral("application"), application);
    }
    const QString version = source.value(QStringLiteral("version")).isString()
                                ? source.value(QStringLiteral("version")).toString()
                                : QCoreApplication::applicationVersion();
    if (!version.isEmpty() && version.size() <= kMaxFieldChars) {
        clean.insert(QStringLiteral("version"), version);
    }
    return clean;
}

void DiagnosticsUploader::configure(const DiagnosticsUploadConfig& config) {
    config_ = config;
    config_.max_attempts = std::clamp(config_.max_attempts, 1, kMaxAttemptsCap);
    config_.retry_interval_ms = std::clamp(config_.retry_interval_ms,
                                           kMinRetryIntervalMs,
                                           kMaxRetryIntervalMs);
    config_.sweep_interval_ms = std::clamp(config_.sweep_interval_ms,
                                           kMinRetryIntervalMs,
                                           kMaxRetryIntervalMs);

    retry_timer_->stop();
    sweep_timer_->stop();
    queue_.clear();
    load_state();

    const bool endpoint_ready = !config_.endpoint.trimmed().isEmpty() &&
                                QUrl(config_.endpoint.trimmed()).isValid();
    if (!endpoint_ready || config_.install_id.isEmpty()) return;

    if (withdraw_pending_ && withdraw_attempts_ < config_.max_attempts) {
        QTimer::singleShot(0, this, [this] { send_withdraw(); });
    }

    if (!config_.enabled) return;
    sweep_timer_->start(config_.sweep_interval_ms);
    enqueue_pending();
    process_next();
}

void DiagnosticsUploader::enqueue_report(const QString& report_id) {
    if (!config_.enabled || !valid_report_id(report_id)) return;
    queue_report(report_id);
    process_next();
}

void DiagnosticsUploader::enqueue_pending() {
    if (!config_.enabled) return;
    for (const auto& report : DiagnosticsStore::list(state_dir_)) {
        queue_report(QString::fromStdString(report.id));
    }
}

void DiagnosticsUploader::queue_report(const QString& report_id) {
    if (sent_.contains(report_id) || queue_.contains(report_id)) return;
    if (attempts_.value(report_id).toInt() >= config_.max_attempts) return;
    queue_.append(report_id);
}

void DiagnosticsUploader::withdraw_all() {
    withdraw_pending_ = true;
    withdraw_attempts_ = 0;
    save_state();
    send_withdraw();
}

void DiagnosticsUploader::load_state() {
    sent_.clear();
    attempts_ = QJsonObject{};
    withdraw_pending_ = false;
    withdraw_attempts_ = 0;

    QFile file(QString::fromStdString(state_path_.string()));
    if (!file.open(QIODevice::ReadOnly)) return;
    QJsonParseError parse_error{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parse_error);
    if (parse_error.error != QJsonParseError::NoError || !document.isObject()) return;
    const QJsonObject state = document.object();

    const QJsonArray sent = state.value(QStringLiteral("sent")).toArray();
    for (const QJsonValue& item : sent) {
        if (!item.isString()) continue;
        const QString id = item.toString();
        if (valid_report_id(id) && !sent_.contains(id)) sent_.append(id);
    }

    const QJsonObject stored_attempts = state.value(QStringLiteral("attempts")).toObject();
    for (const QString& key : stored_attempts.keys()) {
        if (!valid_report_id(key)) continue;
        const int count = stored_attempts.value(key).toInt();
        if (count > 0) attempts_.insert(key, count);
    }

    withdraw_pending_ = state.value(QStringLiteral("withdraw_pending")).toBool(false);
    withdraw_attempts_ = std::max(0, state.value(QStringLiteral("withdraw_attempts")).toInt());
}

void DiagnosticsUploader::save_state() const {
    QJsonArray sent;
    for (const QString& id : sent_) sent.append(id);

    QJsonObject state;
    state.insert(QStringLiteral("sent"), sent);
    state.insert(QStringLiteral("attempts"), attempts_);
    state.insert(QStringLiteral("withdraw_pending"), withdraw_pending_);
    state.insert(QStringLiteral("withdraw_attempts"), withdraw_attempts_);

    QSaveFile file(QString::fromStdString(state_path_.string()));
    if (!file.open(QIODevice::WriteOnly)) return;
    file.write(QJsonDocument(state).toJson(QJsonDocument::Compact));
    file.commit();
}

QUrl endpoint_url(const QString& endpoint, const QString& path) {
    QUrl url(endpoint.trimmed());
    if (!url.isValid()) return {};
    const QString suffix = path.startsWith(QLatin1Char('/')) ? path.mid(1) : path;
    QString current = url.path();
    if (current.endsWith(suffix)) return url;
    if (!current.endsWith(QLatin1Char('/'))) current += QLatin1Char('/');
    current += suffix;
    url.setPath(current);
    return url;
}

void DiagnosticsUploader::post_json(const QString& path,
                                    const QJsonObject& payload,
                                    const QString& operation,
                                    const QString& report_id) {
    const QUrl url = endpoint_url(config_.endpoint, path);
    if (!url.isValid() || url.isEmpty()) return;

    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader,
                      QStringLiteral("application/json; charset=utf-8"));
    request.setTransferTimeout(kRequestTimeoutMs);
    QNetworkReply* reply = nam_->post(
        request, QJsonDocument(payload).toJson(QJsonDocument::Compact));
    reply->setProperty("falcon_diag_op", operation);
    reply->setProperty("falcon_diag_id", report_id);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        on_finished(reply);
    });
    in_flight_ = true;
}

void DiagnosticsUploader::process_next() {
    if (in_flight_ || !config_.enabled || queue_.isEmpty()) return;
    if (config_.endpoint.trimmed().isEmpty() || config_.install_id.isEmpty()) return;

    const QString id = queue_.takeFirst();
    if (sent_.contains(id) ||
        attempts_.value(id).toInt() >= config_.max_attempts) {
        QTimer::singleShot(0, this, [this] { process_next(); });
        return;
    }

    const std::filesystem::path report_path =
        state_dir_ / (id.toStdString() + ".json");
    QFile file(QString::fromStdString(report_path.string()));
    if (!file.open(QIODevice::ReadOnly)) {
        attempts_.insert(id, config_.max_attempts);
        save_state();
        QTimer::singleShot(0, this, [this] { process_next(); });
        return;
    }

    QString error;
    const QJsonObject payload = sanitize_summary(file.readAll(), config_.install_id, &error);
    if (payload.isEmpty()) {
        attempts_.insert(id, config_.max_attempts);
        save_state();
        QTimer::singleShot(0, this, [this] { process_next(); });
        return;
    }

    post_json(QStringLiteral("/v1/reports"), payload,
              QStringLiteral("report"), id);
}

void DiagnosticsUploader::send_withdraw() {
    if (in_flight_ || !withdraw_pending_) return;
    if (config_.endpoint.trimmed().isEmpty() || config_.install_id.isEmpty()) return;
    if (withdraw_attempts_ >= config_.max_attempts) return;

    QJsonObject payload;
    payload.insert(QStringLiteral("install_id"), config_.install_id);
    post_json(QStringLiteral("/v1/withdraw"), payload,
              QStringLiteral("withdraw"), {});
}

void DiagnosticsUploader::on_finished(QNetworkReply* reply) {
    const QString operation = reply->property("falcon_diag_op").toString();
    const QString id = reply->property("falcon_diag_id").toString();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool success = status >= 200 && status < 300 && reply->error() == QNetworkReply::NoError;
    reply->deleteLater();
    in_flight_ = false;

    if (operation == QStringLiteral("report")) {
        if (success) {
            if (!sent_.contains(id)) sent_.append(id);
            attempts_.remove(id);
            save_state();
        } else {
            const int count = attempts_.value(id).toInt() + 1;
            attempts_.insert(id, count);
            save_state();
            if (count < config_.max_attempts) retry_timer_->start(config_.retry_interval_ms);
        }
    } else if (operation == QStringLiteral("withdraw")) {
        if (success) {
            withdraw_pending_ = false;
            withdraw_attempts_ = 0;
            sent_.clear();
            attempts_ = QJsonObject{};
            queue_.clear();
            save_state();
        } else {
            withdraw_attempts_ += 1;
            save_state();
            if (withdraw_attempts_ < config_.max_attempts) {
                retry_timer_->start(config_.retry_interval_ms);
            }
        }
    }

    if (withdraw_pending_ && withdraw_attempts_ < config_.max_attempts) {
        QTimer::singleShot(0, this, [this] { send_withdraw(); });
        return;
    }
    QTimer::singleShot(0, this, [this] { process_next(); });
}

}  // namespace falcon::desktop
