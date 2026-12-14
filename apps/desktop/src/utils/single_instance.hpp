/**
 * @file single_instance.hpp
 * @brief Per-user single-instance lock and local message forwarding.
 */

#pragma once

#include <QObject>
#include <QString>

#include <chrono>
#include <memory>

class QLocalServer;
class QLockFile;

namespace falcon::desktop {

/**
 * Owns the per-user application lock. Secondary launches can forward a URL
 * (or an empty message to raise the existing window) to the primary process.
 */
class SingleInstance final : public QObject
{
    Q_OBJECT

public:
    explicit SingleInstance(const QString& application_key,
                            const QString& data_directory,
                            QObject* parent = nullptr);
    ~SingleInstance() override;

    bool is_primary() const noexcept { return primary_; }
    QString error_string() const { return error_string_; }
    bool forward_to_primary(
        const QString& message,
        std::chrono::milliseconds timeout = std::chrono::milliseconds(2500)) const;

signals:
    void message_received(const QString& message);

private slots:
    void accept_connections();

private:
    QString server_name_;
    std::unique_ptr<QLockFile> lock_file_;
    std::unique_ptr<QLocalServer> server_;
    QString error_string_;
    bool primary_ = false;
};

} // namespace falcon::desktop
