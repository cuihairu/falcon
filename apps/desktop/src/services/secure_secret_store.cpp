#include "secure_secret_store.hpp"

#include <qt6keychain/keychain.h>

namespace falcon::desktop {
namespace {

const QString& keychain_service()
{
    static const QString service = QStringLiteral("Falcon.Desktop");
    return service;
}

void require_secure_backend(QKeychain::Job* job)
{
    // Key material must never fall back to QSettings/plaintext storage.
    job->setInsecureFallback(false);
}

}  // namespace

SecureSecretStore::SecureSecretStore(QObject* parent) : QObject(parent) {}

void SecureSecretStore::read_secret(const QString& key)
{
    auto* job = new QKeychain::ReadPasswordJob(keychain_service(), this);
    job->setKey(key);
    require_secure_backend(job);
    connect(job, &QKeychain::Job::finished, this,
            [this, key](QKeychain::Job* finished_job) {
                auto* read_job = static_cast<QKeychain::ReadPasswordJob*>(finished_job);
                if (read_job->error() == QKeychain::EntryNotFound) {
                    emit secret_not_found(key);
                    return;
                }
                if (read_job->error() != QKeychain::NoError) {
                    emit operation_failed(key, read_job->errorString());
                    return;
                }
                emit secret_read(key, read_job->binaryData());
            });
    job->start();
}

void SecureSecretStore::write_secret(const QString& key, const QByteArray& value)
{
    auto* job = new QKeychain::WritePasswordJob(keychain_service(), this);
    job->setKey(key);
    job->setBinaryData(value);
    require_secure_backend(job);
    connect(job, &QKeychain::Job::finished, this,
            [this, key](QKeychain::Job* finished_job) {
                if (finished_job->error() == QKeychain::NoError) {
                    emit secret_written(key);
                } else {
                    emit operation_failed(key, finished_job->errorString());
                }
            });
    job->start();
}

void SecureSecretStore::delete_secret(const QString& key)
{
    auto* job = new QKeychain::DeletePasswordJob(keychain_service(), this);
    job->setKey(key);
    require_secure_backend(job);
    connect(job, &QKeychain::Job::finished, this,
            [this, key](QKeychain::Job* finished_job) {
                if (finished_job->error() == QKeychain::NoError ||
                    finished_job->error() == QKeychain::EntryNotFound) {
                    emit secret_deleted(key);
                } else {
                    emit operation_failed(key, finished_job->errorString());
                }
            });
    job->start();
}

}  // namespace falcon::desktop
