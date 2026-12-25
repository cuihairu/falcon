#pragma once

#include "account_client.hpp"
#include "secure_secret_store.hpp"

#include <QObject>
#include <QString>
#include <QByteArray>

#include <cstdint>
#include <utility>
#include <vector>

namespace falcon::desktop {

/** Joins account device identity, OS secret storage and share-group key APIs. */
class GroupKeyService final : public QObject
{
    Q_OBJECT

public:
    GroupKeyService(AccountClient* account_client,
                    SecureSecretStore* secret_store,
                    QObject* parent = nullptr);
    ~GroupKeyService() override;

    void ensure_device_binding();
    void rotate_group_key(const QString& group_id);
    void fetch_current_group_key(const QString& group_id);
    void read_group_key(const QString& group_id, qint64 key_version);

    QString device_id() const { return device_id_; }
    QString x25519_public_key() const { return x25519_public_b64_; }

    /// 32-byte Ed25519 device signing seed (NAS-014 claim signer). Empty
    /// until the device identity has been loaded from the secure store, and
    /// cleared again on sign-out. The bytes are a process-local secret:
    /// callers must treat the copy as sensitive and zero it after use.
    std::vector<std::uint8_t> device_signing_seed() const {
        return signing_private_key_;
    }

signals:
    void device_binding_pending(const QString& request_id,
                                const QString& display_code);
    void device_bound(const QString& device_id);
    void device_unbound();
    void group_key_rotation_completed(const QString& group_id,
                                      qint64 key_version,
                                      qint64 distributed);
    void group_key_available(const QString& group_id, qint64 key_version);
    void group_key_read(const QString& group_id, qint64 key_version,
                        const QByteArray& key);
    void operation_failed(const QString& operation, const QString& reason);

private:
    void on_devices_loaded(const QList<BoundDevice>& bound,
                           const QList<PendingDevice>& pending);
    void on_secret_read(const QString& key, const QByteArray& value);
    void on_secret_not_found(const QString& key);
    void on_secret_written(const QString& key);
    void on_secret_failed(const QString& key, const QString& reason);
    void start_device_identity_write();
    void complete_device_identity(const QByteArray& stored);
    void prepare_rotation_wraps(const QByteArray& stored_key,
                                bool already_persisted);
    void persist_current_key(const QString& group_id, qint64 version,
                             const std::vector<std::uint8_t>& key);
    static QString group_secret_name(const QString& group_id, qint64 version);

    AccountClient* account_client_ = nullptr;
    SecureSecretStore* secret_store_ = nullptr;
    std::vector<std::uint8_t> x25519_private_key_;
    std::vector<std::uint8_t> signing_private_key_;
    QString x25519_public_b64_;
    QString signing_public_b64_;
    QString device_id_;
    bool identity_read_started_ = false;
    bool identity_ready_ = false;
    bool identity_reset_in_progress_ = false;
    bool binding_requested_ = false;
    bool bind_request_sent_ = false;
    QByteArray pending_identity_blob_;
    QString pending_rotation_group_id_;
    QString pending_rotation_secret_key_;
    qint64 pending_rotation_version_ = 0;
    QList<KeyWrapRecipient> pending_rotation_recipients_;
    QList<std::pair<QString, QString>> pending_rotation_wraps_;
    bool pending_rotation_ready_ = false;
    QString pending_fetch_group_id_;
    QString pending_fetch_device_id_;
    QString pending_group_key_write_;
    QString pending_group_key_read_;
    QString pending_group_key_group_id_;
    qint64 pending_group_key_version_ = 0;
};

}  // namespace falcon::desktop
