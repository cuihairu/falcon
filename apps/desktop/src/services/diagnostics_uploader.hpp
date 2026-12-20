#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QStringList>

#include <filesystem>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;

namespace falcon::desktop {

/// Runtime configuration for the optional diagnostics intake client.
/// Uploading is off unless `enabled` is set from an explicit user opt-in.
struct DiagnosticsUploadConfig {
    bool enabled = false;
    QString endpoint;
    QString install_id;
    int max_attempts = 3;
    int retry_interval_ms = 15000;
    int sweep_interval_ms = 30000;
};

/// Sends only sanitized local summaries to a compatible diagnostics service.
///
/// Safety invariants:
/// - raw dumps are never read or transmitted;
/// - report ids are deduplicated through a persistent state file;
/// - transport failures are retried a bounded number of times and then parked;
/// - withdrawal is remembered across restarts until the service confirms it.
class DiagnosticsUploader final : public QObject {
    Q_OBJECT

public:
    explicit DiagnosticsUploader(QNetworkAccessManager* nam,
                                 const std::filesystem::path& state_dir,
                                 QObject* parent = nullptr);
    ~DiagnosticsUploader() override;

    void configure(const DiagnosticsUploadConfig& config);
    void enqueue_report(const QString& report_id);
    void enqueue_pending();
    void withdraw_all();

    int pending_count() const { return queue_.size(); }
    int sent_count() const { return sent_.size(); }
    bool withdraw_pending() const { return withdraw_pending_; }

    /// Build a payload containing only allow-listed summary fields. Exposed
    /// for regression tests that must prove raw fields cannot leak out.
    static QJsonObject sanitize_summary(const QByteArray& json,
                                        const QString& install_id,
                                        QString* error = nullptr);
    static bool valid_report_id(const QString& id);

private:
    void load_state();
    void save_state() const;
    void queue_report(const QString& report_id);
    void process_next();
    void send_withdraw();
    void post_json(const QString& path,
                   const QJsonObject& payload,
                   const QString& operation,
                   const QString& report_id);
    void on_finished(QNetworkReply* reply);

    QNetworkAccessManager* nam_ = nullptr;
    QNetworkAccessManager* owned_nam_ = nullptr;
    QTimer* retry_timer_ = nullptr;
    QTimer* sweep_timer_ = nullptr;
    std::filesystem::path state_dir_;
    std::filesystem::path state_path_;
    DiagnosticsUploadConfig config_;
    QStringList queue_;
    QStringList sent_;
    QJsonObject attempts_;
    bool withdraw_pending_ = false;
    int withdraw_attempts_ = 0;
    bool in_flight_ = false;
};

}  // namespace falcon::desktop
