#include "group_key_service.hpp"

#include "group_key_crypto.hpp"

#include <openssl/crypto.h>

#include <QByteArray>

#include <algorithm>

namespace falcon::desktop {
namespace {

const QString kIdentityKey = QStringLiteral("device/identity-v1");
constexpr char kIdentityMagic[] = "FDI1";
constexpr std::size_t kPrivateKeyBytes = 32;
constexpr std::size_t kIdentityBytes = 4 + kPrivateKeyBytes * 2;

QByteArray to_bytes(const std::vector<std::uint8_t>& bytes)
{
    return QByteArray(reinterpret_cast<const char*>(bytes.data()),
                      static_cast<qsizetype>(bytes.size()));
}

std::vector<std::uint8_t> to_vector(const QByteArray& bytes,
                                    qsizetype offset,
                                    qsizetype length)
{
    const auto* begin = reinterpret_cast<const std::uint8_t*>(bytes.constData() + offset);
    return {begin, begin + length};
}

}  // namespace

GroupKeyService::GroupKeyService(AccountClient* account_client,
                                 SecureSecretStore* secret_store,
                                 QObject* parent)
    : QObject(parent), account_client_(account_client), secret_store_(secret_store)
{
    Q_ASSERT(account_client_);
    Q_ASSERT(secret_store_);

    connect(account_client_, &AccountClient::devices_loaded, this,
            &GroupKeyService::on_devices_loaded);
    connect(account_client_, &AccountClient::device_bind_request_created, this,
            [this](const QString& request_id) {
                emit device_binding_pending(request_id, x25519_public_b64_.right(8));
            });
    connect(account_client_, &AccountClient::group_key_rotation_started, this,
            [this](qint64 version, const QList<KeyWrapRecipient>& recipients) {
                if (pending_rotation_group_id_.isEmpty()) return;
                if (recipients.isEmpty() || version <= 0) {
                    emit operation_failed(QStringLiteral("rotate"),
                        QStringLiteral("服务端没有可接收密钥的已绑定设备"));
                    pending_rotation_group_id_.clear();
                    pending_rotation_version_ = 0;
                    return;
                }
                pending_rotation_version_ = version;
                pending_rotation_secret_key_ =
                    group_secret_name(pending_rotation_group_id_, version);
                pending_rotation_recipients_ = recipients;
                pending_rotation_ready_ = false;
                // A retry after a partial network write must reuse the exact
                // same group key; otherwise one epoch could contain wraps for
                // different keys. New keys are generated only on a true miss.
                secret_store_->read_secret(pending_rotation_secret_key_);
            });
    connect(account_client_, &AccountClient::group_key_wraps_distributed, this,
            [this](qint64 distributed, bool effective) {
                if (pending_rotation_group_id_.isEmpty()) return;
                if (!effective) {
                    emit operation_failed(QStringLiteral("distribute"),
                        QStringLiteral("设备清单在轮换期间发生变化；可再次点击“轮换密钥”刷新接收设备并重试"));
                    return;
                }
                emit group_key_rotation_completed(pending_rotation_group_id_,
                    pending_rotation_version_, distributed);
                pending_rotation_group_id_.clear();
                pending_rotation_secret_key_.clear();
                pending_rotation_version_ = 0;
                pending_rotation_wraps_.clear();
                pending_rotation_recipients_.clear();
                pending_rotation_ready_ = false;
            });
    connect(account_client_, &AccountClient::current_group_key_loaded, this,
            [this](qint64 version, const QString& device_id,
                   const QString& wrapped_key) {
                if (pending_fetch_group_id_.isEmpty() || !identity_ready_) return;
                if (device_id != pending_fetch_device_id_) {
                    emit operation_failed(QStringLiteral("fetch"),
                        QStringLiteral("服务端返回的设备密钥与本机绑定设备不一致"));
                    pending_fetch_group_id_.clear();
                    return;
                }
                std::vector<std::uint8_t> key = unwrap_group_content_key(
                    x25519_private_key_, wrapped_key.toStdString(),
                    pending_fetch_group_id_.toStdString(), version,
                    device_id.toStdString());
                if (key.size() != kPrivateKeyBytes) {
                    emit operation_failed(QStringLiteral("fetch"),
                        QStringLiteral("密钥包装认证失败，未保存解包结果"));
                    pending_fetch_group_id_.clear();
                    return;
                }
                persist_current_key(pending_fetch_group_id_, version, key);
                OPENSSL_cleanse(key.data(), key.size());
                pending_fetch_group_id_.clear();
                pending_fetch_device_id_.clear();
            });
    connect(account_client_, &AccountClient::group_key_operation_failed, this,
            [this](const QString& operation, const QString& code,
                   const QString& message) {
                const QString reason = message.isEmpty() ? code : message;
                if (operation == QStringLiteral("rotate")) {
                    if (!pending_rotation_ready_) {
                        pending_rotation_group_id_.clear();
                        pending_rotation_secret_key_.clear();
                        pending_rotation_wraps_.clear();
                        pending_rotation_recipients_.clear();
                        pending_rotation_version_ = 0;
                    }
                } else if (operation == QStringLiteral("distribute") &&
                           pending_rotation_ready_) {
                    emit operation_failed(QStringLiteral("distribute"), reason);
                    return;  // Keep the same wraps for an explicit retry.
                } else if (operation == QStringLiteral("fetch")) {
                    pending_fetch_group_id_.clear();
                    pending_fetch_device_id_.clear();
                } else {
                    return;
                }
                emit operation_failed(operation, reason);
            });
    connect(account_client_, &AccountClient::device_bind_request_failed, this,
            [this](const QString& code, const QString& message) {
                if (code == QLatin1String("conflict") && identity_ready_ &&
                    account_client_->is_signed_in()) {
                    if (!pending_rotation_group_id_.isEmpty() ||
                        !pending_fetch_group_id_.isEmpty()) {
                        binding_requested_ = false;
                        bind_request_sent_ = false;
                        emit operation_failed(QStringLiteral("device"),
                            QStringLiteral("有密钥操作正在进行，稍后再重试设备绑定"));
                        return;
                    }
                    identity_reset_in_progress_ = true;
                    bind_request_sent_ = false;
                    emit operation_failed(QStringLiteral("device"),
                        QStringLiteral("旧设备身份已撤销，正在生成新绑定身份；完成后请在账号页确认新请求"));
                    secret_store_->delete_secret(kIdentityKey);
                    return;
                }
                binding_requested_ = false;
                bind_request_sent_ = false;
                emit operation_failed(QStringLiteral("device"),
                    message.isEmpty() ? code : message);
            });
    connect(account_client_, &AccountClient::signed_out, this, [this]() {
        if (!device_id_.isEmpty()) emit device_unbound();
        device_id_.clear();
        if (!x25519_private_key_.empty())
            OPENSSL_cleanse(x25519_private_key_.data(), x25519_private_key_.size());
        if (!signing_private_key_.empty())
            OPENSSL_cleanse(signing_private_key_.data(), signing_private_key_.size());
        x25519_private_key_.clear();
        signing_private_key_.clear();
        x25519_public_b64_.clear();
        signing_public_b64_.clear();
        identity_read_started_ = false;
        identity_ready_ = false;
        identity_reset_in_progress_ = false;
        binding_requested_ = false;
        bind_request_sent_ = false;
        pending_identity_blob_.fill('\0');
        pending_identity_blob_.clear();
        pending_rotation_group_id_.clear();
        pending_rotation_secret_key_.clear();
        pending_rotation_version_ = 0;
        pending_rotation_recipients_.clear();
        pending_rotation_wraps_.clear();
        pending_rotation_ready_ = false;
        pending_fetch_group_id_.clear();
        pending_fetch_device_id_.clear();
        pending_group_key_write_.clear();
        pending_group_key_read_.clear();
        pending_group_key_group_id_.clear();
        pending_group_key_version_ = 0;
    });

    connect(secret_store_, &SecureSecretStore::secret_read, this,
            &GroupKeyService::on_secret_read);
    connect(secret_store_, &SecureSecretStore::secret_not_found, this,
            &GroupKeyService::on_secret_not_found);
    connect(secret_store_, &SecureSecretStore::secret_written, this,
            &GroupKeyService::on_secret_written);
    connect(secret_store_, &SecureSecretStore::secret_deleted, this,
            [this](const QString& key) {
                if (key != kIdentityKey || !identity_reset_in_progress_) return;
                if (!x25519_private_key_.empty())
                    OPENSSL_cleanse(x25519_private_key_.data(),
                                    x25519_private_key_.size());
                if (!signing_private_key_.empty())
                    OPENSSL_cleanse(signing_private_key_.data(),
                                    signing_private_key_.size());
                x25519_private_key_.clear();
                signing_private_key_.clear();
                x25519_public_b64_.clear();
                signing_public_b64_.clear();
                device_id_.clear();
                identity_ready_ = false;
                start_device_identity_write();
            });
    connect(secret_store_, &SecureSecretStore::operation_failed, this,
            &GroupKeyService::on_secret_failed);
}

GroupKeyService::~GroupKeyService()
{
    if (!x25519_private_key_.empty())
        OPENSSL_cleanse(x25519_private_key_.data(), x25519_private_key_.size());
    if (!signing_private_key_.empty())
        OPENSSL_cleanse(signing_private_key_.data(), signing_private_key_.size());
    pending_identity_blob_.fill('\0');
}

void GroupKeyService::ensure_device_binding()
{
    if (!account_client_->is_signed_in()) return;
    binding_requested_ = true;
    if (identity_read_started_) {
        if (identity_ready_) account_client_->fetch_devices();
        return;
    }
    identity_read_started_ = true;
    secret_store_->read_secret(kIdentityKey);
}

void GroupKeyService::start_device_identity_write()
{
    GroupKeyDeviceIdentity x25519 = generate_group_key_device_identity();
    DeviceSigningIdentity signing = generate_device_signing_identity();
    if (x25519.private_key.size() != kPrivateKeyBytes ||
        signing.private_key.size() != kPrivateKeyBytes) {
        if (!x25519.private_key.empty())
            OPENSSL_cleanse(x25519.private_key.data(), x25519.private_key.size());
        if (!signing.private_key.empty())
            OPENSSL_cleanse(signing.private_key.data(), signing.private_key.size());
        identity_read_started_ = false;
        identity_reset_in_progress_ = false;
        emit operation_failed(QStringLiteral("device"),
                              QStringLiteral("生成设备密钥失败"));
        return;
    }
    pending_identity_blob_ = QByteArray(kIdentityMagic, 4);
    pending_identity_blob_.append(to_bytes(x25519.private_key));
    pending_identity_blob_.append(to_bytes(signing.private_key));
    OPENSSL_cleanse(x25519.private_key.data(), x25519.private_key.size());
    OPENSSL_cleanse(signing.private_key.data(), signing.private_key.size());
    secret_store_->write_secret(kIdentityKey, pending_identity_blob_);
}

void GroupKeyService::complete_device_identity(const QByteArray& stored)
{
    if (stored.size() != static_cast<qsizetype>(kIdentityBytes) ||
        stored.left(4) != QByteArray(kIdentityMagic, 4)) {
        emit operation_failed(QStringLiteral("device"),
            QStringLiteral("本机安全密钥格式无效；拒绝静默生成新设备身份"));
        return;
    }
    x25519_private_key_ = to_vector(stored, 4, 32);
    signing_private_key_ = to_vector(stored, 36, 32);
    const auto x25519_public = group_key_device_public_key(x25519_private_key_);
    const auto signing_public = device_signing_public_key(signing_private_key_);
    if (x25519_public.size() != 32 || signing_public.size() != 32) {
        OPENSSL_cleanse(x25519_private_key_.data(), x25519_private_key_.size());
        OPENSSL_cleanse(signing_private_key_.data(), signing_private_key_.size());
        x25519_private_key_.clear();
        signing_private_key_.clear();
        emit operation_failed(QStringLiteral("device"),
                              QStringLiteral("设备私钥无法派生公钥"));
        return;
    }
    x25519_public_b64_ = QString::fromStdString(group_key_base64url(x25519_public));
    signing_public_b64_ = QString::fromStdString(group_key_base64url(signing_public));
    identity_ready_ = true;
    identity_reset_in_progress_ = false;
    pending_identity_blob_.fill('\0');
    pending_identity_blob_.clear();
    account_client_->fetch_devices();
}

void GroupKeyService::prepare_rotation_wraps(const QByteArray& stored_key,
                                              bool already_persisted)
{
    if (pending_rotation_group_id_.isEmpty() ||
        pending_rotation_version_ <= 0 || stored_key.size() != 32 ||
        pending_rotation_recipients_.isEmpty()) {
        emit operation_failed(QStringLiteral("rotate"),
                              QStringLiteral("待轮换密钥状态无效"));
        return;
    }

    std::vector<std::uint8_t> group_key(
        reinterpret_cast<const std::uint8_t*>(stored_key.constData()),
        reinterpret_cast<const std::uint8_t*>(stored_key.constData()) +
            stored_key.size());
    QList<std::pair<QString, QString>> wraps;
    wraps.reserve(pending_rotation_recipients_.size());
    for (const KeyWrapRecipient& recipient : pending_rotation_recipients_) {
        const std::string wrapped = wrap_group_content_key(
            group_key, recipient.x25519_pub.toStdString(),
            pending_rotation_group_id_.toStdString(), pending_rotation_version_,
            recipient.device_id.toStdString());
        if (wrapped.empty()) {
            OPENSSL_cleanse(group_key.data(), group_key.size());
            emit operation_failed(QStringLiteral("rotate"),
                QStringLiteral("设备 %1 的公钥无效，未提交任何包装")
                    .arg(recipient.device_id));
            pending_rotation_group_id_.clear();
            pending_rotation_secret_key_.clear();
            pending_rotation_version_ = 0;
            pending_rotation_recipients_.clear();
            pending_rotation_ready_ = false;
            return;
        }
        wraps.append({recipient.device_id, QString::fromStdString(wrapped)});
    }
    OPENSSL_cleanse(group_key.data(), group_key.size());
    pending_rotation_wraps_ = std::move(wraps);
    if (already_persisted) {
        pending_rotation_ready_ = true;
        account_client_->distribute_group_key_wraps(
            pending_rotation_group_id_, pending_rotation_version_,
            device_id_, pending_rotation_wraps_);
        return;
    }

    QByteArray secret = stored_key;
    secret_store_->write_secret(pending_rotation_secret_key_, secret);
    secret.fill('\0');
}

void GroupKeyService::on_secret_read(const QString& key,
                                    const QByteArray& value)
{
    if (key == kIdentityKey) {
        if (!account_client_->is_signed_in()) return;
        complete_device_identity(value);
        return;
    }
    if (key == pending_rotation_secret_key_ &&
        !pending_rotation_group_id_.isEmpty()) {
        if (value.size() != kPrivateKeyBytes) {
            // This is a server-pending epoch, so no member can read it yet.
            // Replace corrupt local material and overwrite every current wrap.
            std::vector<std::uint8_t> replacement =
                generate_group_content_key();
            if (replacement.size() != kPrivateKeyBytes) {
                emit operation_failed(QStringLiteral("rotate"),
                    QStringLiteral("本机待轮换组密钥损坏，且无法生成替代密钥"));
                return;
            }
            QByteArray secret = to_bytes(replacement);
            OPENSSL_cleanse(replacement.data(), replacement.size());
            prepare_rotation_wraps(secret, /*already_persisted=*/false);
            secret.fill('\0');
            return;
        }
        prepare_rotation_wraps(value, /*already_persisted=*/true);
        return;
    }
    if (key == pending_group_key_read_) {
        if (value.size() != 32) {
            emit operation_failed(QStringLiteral("read"),
                                  QStringLiteral("本地组密钥长度无效"));
            return;
        }
        emit group_key_read(pending_group_key_group_id_,
                            pending_group_key_version_, value);
        pending_group_key_read_.clear();
    }
}

void GroupKeyService::on_secret_not_found(const QString& key)
{
    if (key == kIdentityKey) {
        if (!account_client_->is_signed_in()) return;
        start_device_identity_write();
    } else if (key == pending_rotation_secret_key_ &&
               !pending_rotation_group_id_.isEmpty()) {
        std::vector<std::uint8_t> group_key = generate_group_content_key();
        if (group_key.size() != kPrivateKeyBytes) {
            emit operation_failed(QStringLiteral("rotate"),
                                  QStringLiteral("生成组密钥失败"));
            pending_rotation_group_id_.clear();
            pending_rotation_secret_key_.clear();
            pending_rotation_version_ = 0;
            pending_rotation_recipients_.clear();
            return;
        }
        QByteArray secret = to_bytes(group_key);
        OPENSSL_cleanse(group_key.data(), group_key.size());
        prepare_rotation_wraps(secret, /*already_persisted=*/false);
        secret.fill('\0');
    } else if (key == pending_group_key_read_) {
        emit operation_failed(QStringLiteral("read"),
                              QStringLiteral("本机安全存储中没有此版本的组密钥"));
        pending_group_key_read_.clear();
    }
}

void GroupKeyService::on_secret_written(const QString& key)
{
    if (key == kIdentityKey) {
        if (!account_client_->is_signed_in()) {
            pending_identity_blob_.fill('\0');
            pending_identity_blob_.clear();
            identity_read_started_ = false;
            return;
        }
        complete_device_identity(pending_identity_blob_);
        return;
    }
    if (key == pending_rotation_secret_key_) {
        pending_rotation_ready_ = true;
        account_client_->distribute_group_key_wraps(
            pending_rotation_group_id_, pending_rotation_version_,
            device_id_, pending_rotation_wraps_);
        return;
    }
    if (key == pending_group_key_write_) {
        emit group_key_available(pending_group_key_group_id_,
                                 pending_group_key_version_);
        pending_group_key_write_.clear();
    }
}

void GroupKeyService::on_secret_failed(const QString& key,
                                      const QString& reason)
{
    const QString operation = key == kIdentityKey
                                  ? QStringLiteral("device")
                                  : (key == pending_rotation_secret_key_
                                         ? QStringLiteral("rotate")
                                         : QStringLiteral("keychain"));
    emit operation_failed(operation, reason);
    if (key == kIdentityKey) {
        identity_read_started_ = false;
        identity_reset_in_progress_ = false;
        pending_identity_blob_.fill('\0');
        pending_identity_blob_.clear();
    } else if (key == pending_rotation_secret_key_) {
        pending_rotation_group_id_.clear();
        pending_rotation_secret_key_.clear();
        pending_rotation_wraps_.clear();
        pending_rotation_recipients_.clear();
        pending_rotation_version_ = 0;
        pending_rotation_ready_ = false;
    } else if (key == pending_group_key_write_) {
        pending_group_key_write_.clear();
    }
}

void GroupKeyService::on_devices_loaded(const QList<BoundDevice>& bound,
                                        const QList<PendingDevice>& pending)
{
    if (!identity_ready_ || !account_client_->is_signed_in()) return;
    const bool was_bound = !device_id_.isEmpty();
    device_id_.clear();
    for (const BoundDevice& device : bound) {
        if (device.state == QStringLiteral("bound") &&
            device.x25519_pub == x25519_public_b64_) {
            device_id_ = device.id;
            binding_requested_ = false;
            bind_request_sent_ = false;
            emit device_bound(device_id_);
            return;
        }
    }
    for (const PendingDevice& device : pending) {
        if (device.x25519_pub == x25519_public_b64_) {
            binding_requested_ = false;
            bind_request_sent_ = true;
            if (was_bound) emit device_unbound();
            emit device_binding_pending(device.id, device.display_code);
            return;
        }
    }
    if (was_bound) emit device_unbound();
    if (!binding_requested_ || bind_request_sent_) return;
    bind_request_sent_ = true;
    const QString display_code = x25519_public_b64_.right(8).toUpper();
    account_client_->request_device_bind(
        QStringLiteral("Falcon Desktop"), display_code, signing_public_b64_,
        x25519_public_b64_);
}

void GroupKeyService::rotate_group_key(const QString& group_id)
{
    if (!pending_rotation_group_id_.isEmpty()) {
        if (pending_rotation_group_id_ == group_id &&
            pending_rotation_ready_) {
            // Re-fetch the idempotent pending epoch so devices added between
            // phases are included. The service reuses the stored group key.
            account_client_->rotate_group_key(group_id, device_id_);
            return;
        }
        emit operation_failed(QStringLiteral("rotate"),
                              QStringLiteral("已有密钥轮换正在处理"));
        return;
    }
    if (group_id.isEmpty()) {
        emit operation_failed(QStringLiteral("rotate"),
                              QStringLiteral("分享组 ID 不能为空"));
        return;
    }
    pending_rotation_group_id_ = group_id;
    if (device_id_.isEmpty()) {
        pending_rotation_group_id_.clear();
        emit operation_failed(QStringLiteral("rotate"),
                              QStringLiteral("请先绑定本机设备再轮换分享组密钥"));
        return;
    }
    account_client_->rotate_group_key(group_id, device_id_);
}

void GroupKeyService::fetch_current_group_key(const QString& group_id)
{
    if (group_id.isEmpty() || !pending_fetch_group_id_.isEmpty()) {
        emit operation_failed(QStringLiteral("fetch"),
                              QStringLiteral("已有密钥读取正在处理"));
        return;
    }
    if (!identity_ready_ || device_id_.isEmpty()) {
        emit operation_failed(QStringLiteral("fetch"),
            QStringLiteral("请先在账号设备列表确认本机设备绑定"));
        return;
    }
    pending_fetch_group_id_ = group_id;
    pending_fetch_device_id_ = device_id_;
    account_client_->fetch_current_group_key(group_id, device_id_);
}

void GroupKeyService::persist_current_key(
    const QString& group_id, qint64 version,
    const std::vector<std::uint8_t>& key)
{
    if (!pending_group_key_write_.isEmpty()) {
        emit operation_failed(QStringLiteral("fetch"),
                              QStringLiteral("组密钥安全存储正在写入"));
        return;
    }
    pending_group_key_group_id_ = group_id;
    pending_group_key_version_ = version;
    pending_group_key_write_ = group_secret_name(group_id, version);
    secret_store_->write_secret(pending_group_key_write_, to_bytes(key));
}

void GroupKeyService::read_group_key(const QString& group_id,
                                     qint64 key_version)
{
    if (pending_group_key_read_ == group_secret_name(group_id, key_version)) {
        return;
    }
    pending_group_key_group_id_ = group_id;
    pending_group_key_version_ = key_version;
    pending_group_key_read_ = group_secret_name(group_id, key_version);
    secret_store_->read_secret(pending_group_key_read_);
}

QString GroupKeyService::group_secret_name(const QString& group_id,
                                           qint64 version)
{
    return QStringLiteral("group/%1/key/%2").arg(group_id).arg(version);
}

}  // namespace falcon::desktop
