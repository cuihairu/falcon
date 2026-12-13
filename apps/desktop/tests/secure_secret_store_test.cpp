#include "services/secure_secret_store.hpp"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QSignalSpy>
#include <QUuid>

namespace {

bool wait_for_signal(QSignalSpy& spy)
{
    return !spy.isEmpty() || spy.wait(5000);
}

}  // namespace

TEST(SecureSecretStoreWindows, CredentialRoundTripAndDelete)
{
    falcon::desktop::SecureSecretStore store;
    const QString key = QStringLiteral("test/credential-round-trip/%1")
                            .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QByteArray secret("falcon-keychain-test\0payload", 29);
    QSignalSpy written(&store, &falcon::desktop::SecureSecretStore::secret_written);
    QSignalSpy read(&store, &falcon::desktop::SecureSecretStore::secret_read);
    QSignalSpy deleted(&store, &falcon::desktop::SecureSecretStore::secret_deleted);
    QSignalSpy not_found(&store, &falcon::desktop::SecureSecretStore::secret_not_found);
    QSignalSpy failed(&store, &falcon::desktop::SecureSecretStore::operation_failed);

    store.write_secret(key, secret);
    const bool write_finished = wait_for_signal(written);
    EXPECT_TRUE(write_finished) << "credential write timed out";
    if (!write_finished) return;
    EXPECT_TRUE(failed.isEmpty())
        << failed.constFirst().at(1).toString().toStdString();

    store.read_secret(key);
    const bool read_finished = wait_for_signal(read);
    EXPECT_TRUE(read_finished) << "credential read timed out";
    if (read_finished) EXPECT_EQ(read.constFirst().at(1).toByteArray(), secret);
    EXPECT_TRUE(failed.isEmpty())
        << failed.constFirst().at(1).toString().toStdString();

    store.delete_secret(key);
    const bool delete_finished = wait_for_signal(deleted);
    EXPECT_TRUE(delete_finished) << "credential delete timed out";
    EXPECT_TRUE(failed.isEmpty())
        << failed.constFirst().at(1).toString().toStdString();
    if (!delete_finished) return;

    store.read_secret(key);
    ASSERT_TRUE(wait_for_signal(not_found)) << "deleted credential still exists";
    EXPECT_TRUE(failed.isEmpty())
        << (failed.isEmpty() ? std::string() : failed.constFirst().at(1).toString().toStdString());
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
