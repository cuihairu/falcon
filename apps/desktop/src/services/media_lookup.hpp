#pragma once

#include "services/media_index.hpp"

#include <QDateTime>
#include <QObject>
#include <QPointer>
#include <QQueue>
#include <QSet>

#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class QTimer;
class QUrl;

namespace falcon::desktop::media {
class Catalog;

struct Permissions {
    bool enabled = false;
    bool automatic = false;
    bool images = false;
    QSet<QString> libraries;
};

struct Candidate {
    Match match;
    QString poster;
};

enum class SecretAction { Read, Write, Erase };
using SecretResult = std::function<void(bool, QByteArray)>;
using SecretAccess = std::function<void(SecretAction, QByteArray, SecretResult)>;

// An injected transport allows tests to assert the exact requests leaving
// the host. Production uses only the two fixed TMDB HTTPS origins.
class Lookup final : public QObject {
    Q_OBJECT
public:
    explicit Lookup(Catalog* catalog, QNetworkAccessManager* transport = nullptr,
                    SecretAccess keychain = {});
    ~Lookup() override;

    const Permissions& permissions() const { return permissions_; }
    bool ready() const;
    bool saving() const { return saving_; }
    bool allowed(const Entry& item) const;
    QString denial(const Entry& item) const;
    QString status() const;
    QString library_key(const Entry& item) const;
    static QString suggestion(const Entry& item);
    static std::optional<int> release_year(const Entry& item);

    void configure(Permissions policy, QByteArray new_token = {});
    void forget();
    void stop();
    void stop_manual();
    bool search(const Entry& file, const QString& title, int year, bool series);
    bool choose(const Entry& file, int index);
    const QList<Candidate>& candidates() const { return candidates_; }

signals:
    void state_changed();
    void results_ready(const QString& path);
    void applied(const QString& path);
    void failed(const QString& path, const QString& reason);

private:
    struct Job {
        Entry file;
        QString title;
        int year = 0;
        bool series = false;
        bool automatic = false;
    };

    void retrieve(SecretAction action, QByteArray token);
    void save_policy();
    void roots_changed();
    void enqueue_new();
    void run_next();
    void query(Job job);
    void apply(Job job, Candidate item);
    void commit(const Job& job, Match match, QByteArray art = {});
    void send(const QUrl& url, bool image, std::function<void(QByteArray)> done);
    void fail(const QString& message);
    bool current(const Entry& file) const;
    void finish_job();

    Catalog* catalog_;
    QNetworkAccessManager* transport_;
    SecretAccess keychain_;
    Permissions permissions_;
    QByteArray token_;
    quint64 generation_ = 0;
    quint64 secret_generation_ = 0;
    bool saving_ = false;
    QString notice_;
    QPointer<QNetworkReply> reply_;
    QTimer* timer_;
    QDateTime retry_at_;
    QQueue<QString> waiting_;
    std::optional<Job> job_;
    QList<Candidate> candidates_;
};

} // namespace falcon::desktop::media
