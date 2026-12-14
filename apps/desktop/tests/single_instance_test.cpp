#include "utils/single_instance.hpp"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QTemporaryDir>
#include <QUuid>
#include <QThread>

#include <atomic>
#include <thread>

using falcon::desktop::SingleInstance;

TEST(SingleInstanceTest, SecondaryLaunchForwardsMessageToPrimary)
{
    QTemporaryDir data_directory;
    ASSERT_TRUE(data_directory.isValid());
    const QString key = QUuid::createUuid().toString(QUuid::WithoutBraces);

    SingleInstance primary(key, data_directory.path());
    ASSERT_TRUE(primary.is_primary()) << qPrintable(primary.error_string());
    SingleInstance secondary(key, data_directory.path());
    ASSERT_FALSE(secondary.is_primary());

    QString received;
    QObject::connect(&primary, &SingleInstance::message_received,
                     [&](const QString& message) { received = message; });

    std::atomic_bool forwarded = false;
    std::thread sender([&] {
        forwarded = secondary.forward_to_primary(
            QStringLiteral("falcon://add?url=https%3A%2F%2Fexample.com"));
    });
    for (int attempt = 0; attempt < 500 && received.isEmpty(); ++attempt) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    sender.join();
    EXPECT_TRUE(forwarded.load());
    EXPECT_EQ(received, QStringLiteral("falcon://add?url=https%3A%2F%2Fexample.com"));
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
