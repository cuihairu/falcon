#pragma once

#include <QDeadlineTimer>
#include <QEventLoop>
#include <QFuture>
#include <QtConcurrent>

#include <exception>
#include <chrono>
#include <functional>
#include <utility>

namespace falcon::desktop::detail {

struct ConnectionAttemptResult {
    bool completed = false;
    bool success = false;
    QString error_message;
};

// The worker owns its callable and returns all state by value. On timeout the
// caller discards the result; the worker may finish later without touching
// caller stack state. The callable must keep any resources it needs alive.
inline ConnectionAttemptResult run_connection_attempt(
    std::function<bool()> attempt, std::chrono::milliseconds timeout)
{
    QFuture<ConnectionAttemptResult> future = QtConcurrent::run(
        [attempt = std::move(attempt)]() mutable {
            ConnectionAttemptResult result;
            try {
                result.success = attempt();
            } catch (const std::exception& e) {
                result.error_message = QString::fromUtf8(e.what());
            } catch (...) {
                result.error_message = QStringLiteral("Unknown connection error");
            }
            result.completed = true;
            return result;
        });

    QEventLoop loop;
    const QDeadlineTimer deadline(timeout);
    while (!future.isFinished() && !deadline.hasExpired()) {
        loop.processEvents(QEventLoop::AllEvents, 50);
    }
    if (!future.isFinished()) {
        return {};
    }
    return future.result();
}

} // namespace falcon::desktop::detail
