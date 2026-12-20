#pragma once

#include <QObject>
#include <QString>

#include <functional>

class QNetworkAccessManager;

namespace falcon::desktop {

struct NearbyDevice;

struct LocalSendSendResult {
    bool ok = false;
    QString error;
    QString session_id;
};

/// Minimal LocalSend v2 sender for candidates discovered by NearbyBrowser.
///
/// HTTP and HTTPS announcements are accepted. QNetworkAccessManager keeps its
/// normal TLS certificate and hostname verification for HTTPS endpoints.
class LocalSendTransferService final : public QObject {
    Q_OBJECT

public:
    explicit LocalSendTransferService(QNetworkAccessManager* nam = nullptr,
                                      QObject* parent = nullptr);
    ~LocalSendTransferService() override;

    static bool supported(const NearbyDevice& device);
    void send_file(const NearbyDevice& device, const QString& file_path,
                   std::function<void(const LocalSendSendResult&)> done);

private:
    QNetworkAccessManager* nam_ = nullptr;
    QNetworkAccessManager* owned_nam_ = nullptr;
};

}  // namespace falcon::desktop
