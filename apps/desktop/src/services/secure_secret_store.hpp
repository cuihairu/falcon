#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

namespace falcon::desktop {

/** Asynchronous OS keychain access with no plaintext fallback. */
class SecureSecretStore final : public QObject
{
    Q_OBJECT

public:
    explicit SecureSecretStore(QObject* parent = nullptr);

    void read_secret(const QString& key);
    void write_secret(const QString& key, const QByteArray& value);
    void delete_secret(const QString& key);

signals:
    void secret_read(const QString& key, const QByteArray& value);
    void secret_not_found(const QString& key);
    void secret_written(const QString& key);
    void secret_deleted(const QString& key);
    void operation_failed(const QString& key, const QString& reason);
};

}  // namespace falcon::desktop
