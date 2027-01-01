#include "services/media_lookup.hpp"

#include "services/media_catalog.hpp"
#include "services/secure_secret_store.hpp"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <QUrlQuery>

#include <algorithm>
#include <utility>

namespace falcon::desktop::media {
namespace {
constexpr int max_results = 20;
constexpr int max_pending = 100;
constexpr qint64 max_json = 1024 * 1024;
constexpr qint64 max_image = 8 * 1024 * 1024;
constexpr auto downloads = ":downloads";

bool safe_text(const QString& title)
{
    static const QRegularExpression suspect(QStringLiteral(R"([\\/?#&=]|[\x00-\x1f])"));
    return !title.trimmed().isEmpty() && title.size() <= 128 && !suspect.match(title).hasMatch();
}

bool safe_token(const QByteArray& token)
{
    if (token.isEmpty() || token.size() > 4096) return false;
    return std::all_of(token.cbegin(), token.cend(), [](char c) { return c > 32 && c < 127; });
}

SecretAccess secure_storage(QObject* owner)
{
    return [owner](SecretAction action, QByteArray token, SecretResult done) {
        auto* store = new SecureSecretStore(owner);
        const QString key = QStringLiteral("media.tmdb.read-access-token");
        auto complete = [store, done](bool success, QByteArray data = {}) {
            store->deleteLater();
            done(success, std::move(data));
        };
        QObject::connect(store, &SecureSecretStore::secret_read, store,
                         [complete](const QString&, const QByteArray& bytes) { complete(true, bytes); });
        QObject::connect(store, &SecureSecretStore::secret_written, store,
                         [complete, token](const QString&) { complete(true, token); });
        QObject::connect(store, &SecureSecretStore::secret_deleted, store,
                         [complete](const QString&) { complete(true); });
        QObject::connect(store, &SecureSecretStore::secret_not_found, store,
                         [complete, action](const QString&) { complete(action == SecretAction::Erase); });
        QObject::connect(store, &SecureSecretStore::operation_failed, store,
                         [complete](const QString&, const QString&) { complete(false); });
        switch (action) {
        case SecretAction::Read: store->read_secret(key); break;
        case SecretAction::Write: store->write_secret(key, token); break;
        case SecretAction::Erase: store->delete_secret(key); break;
        }
    };
}

QList<Candidate> parse_candidates(const QJsonArray& rows, bool series)
{
    QList<Candidate> items;
    static const QRegularExpression poster(QStringLiteral(R"(^/[A-Za-z0-9_-]{1,120}\.(jpg|png|webp)$)"));
    QSet<QString> ids;
    for (const auto& value : rows) {
        const auto obj = value.toObject();
        const auto id = obj.value("id").toInteger();
        const auto title = obj.value(series ? "name" : "title").toString().simplified();
        if (id <= 0 || title.isEmpty() || title.size() > 512 || obj.value("adult").toBool()) continue;
        Candidate item;
        auto& match = item.match;
        match.provider = "tmdb";
        match.id = QString::number(id);
        if (ids.contains(match.id)) continue;
        ids.insert(match.id);
        match.title = title;
        match.plot = obj.value("overview").toString().left(16384);
        match.series = series;
        const int year = obj.value(series ? "first_air_date" : "release_date").toString().left(4).toInt();
        if (year > 0 && year <= 9999) match.year = year;
        const auto path = obj.value("poster_path").toString();
        if (poster.match(path).hasMatch()) item.poster = path;
        items.append(std::move(item));
        if (items.size() == max_results) break;
    }
    return items;
}
} // namespace

Lookup::Lookup(Catalog* catalog, QNetworkAccessManager* transport, SecretAccess keychain)
    : QObject(catalog), catalog_(catalog),
      transport_(transport ? transport : new QNetworkAccessManager(this)),
      keychain_(keychain ? std::move(keychain) : secure_storage(this)), timer_(new QTimer(this))
{
    timer_->setSingleShot(true);
    timer_->setInterval(1200);
    connect(timer_, &QTimer::timeout, this, &Lookup::run_next);
    connect(catalog_, &Catalog::settings_changed, this, &Lookup::roots_changed);
    connect(catalog_, &Catalog::changed, this, &Lookup::enqueue_new);
    QSettings settings;
    permissions_.enabled = settings.value("library/online", false).toBool();
    if (permissions_.enabled) {
        permissions_.automatic = settings.value("library/automatic", false).toBool();
        permissions_.images = settings.value("library/images", false).toBool();
        const auto allowed = settings.value("library/approvedRoots").toStringList();
        permissions_.libraries = QSet<QString>(allowed.cbegin(), allowed.cend());
        roots_changed();
        retrieve(SecretAction::Read, {});
    }
}

Lookup::~Lookup()
{
    ++generation_;
    ++secret_generation_;
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
    }
    token_.fill(0);
}

bool Lookup::ready() const
{
    return permissions_.enabled && !saving_ && !token_.isEmpty();
}

QString Lookup::status() const
{
    if (saving_) return tr("正在访问系统凭据库…");
    if (!notice_.isEmpty()) return notice_;
    if (!permissions_.enabled) return tr("在线刮削已关闭");
    if (!ready()) return tr("请配置 TMDB 访问令牌");
    if (permissions_.libraries.isEmpty()) return tr("尚未授权任何片库");
    if (retry_at_ > QDateTime::currentDateTimeUtc()) return tr("TMDB 请求受限，请稍后重试");
    if (reply_) return tr("正在查询 TMDB…");
    return tr("TMDB · 已授权 %1 个片库").arg(permissions_.libraries.size());
}

QString Lookup::library_key(const Entry& item) const
{
    const auto file = path_key(item.path);
    QString best;
    for (const auto& root : catalog_->roots()) {
        const auto key = path_key(root);
        auto prefix = key;
        if (!prefix.endsWith('/')) prefix += '/';
        if (key.size() > best.size() && file.startsWith(prefix)) best = key;
    }
    // A known private sub-library always wins over its parent and over
    // the "completed downloads" bucket, even for overlapping roots.
    if (best.isEmpty() && item.downloaded) best = downloads;
    return best;
}

QString Lookup::denial(const Entry& file) const
{
    if (!permissions_.enabled) return tr("在线刮削已关闭");
    if (!ready()) return tr("请先在刮削设置中配置 TMDB 访问令牌");
    if (!permissions_.libraries.contains(library_key(file))) return tr("此片库未获联网授权");
    if (!file.available) return tr("影片文件离线");
    if (file.edits.locked) return tr("资料已锁定，请先在编辑资料中解锁");
    if (retry_at_ > QDateTime::currentDateTimeUtc()) return tr("TMDB 请求受限，请稍后重试");
    return {};
}

bool Lookup::allowed(const Entry& file) const
{
    return denial(file).isEmpty();
}

bool Lookup::current(const Entry& file) const
{
    const auto* item = catalog_->find(file.path);
    return item && file.fingerprint == item->fingerprint && allowed(*item);
}

QString Lookup::suggestion(const Entry& file)
{
    if (file.identified || !file.info.show_title.isEmpty()) return file.title().left(128);
    auto title = QFileInfo(file.path).completeBaseName();
    static const QRegularExpression suffix(
        QStringLiteral(R"([ ._(-]+(?:19\d{2}|20\d{2}|[Ss]\d{1,3}[Ee]\d{1,4}|720[pP]|1080[pP]|2160[pP])\b.*$)"));
    title.remove(suffix);
    return title.replace('.', ' ').replace('_', ' ').simplified().left(128);
}

std::optional<int> Lookup::release_year(const Entry& file)
{
    if (file.info.year) return file.info.year;
    static const QRegularExpression year(QStringLiteral(R"((?:[ ._(-])(19\d{2}|20\d{2})(?:[ ._)-]|$))"));
    const auto match = year.match(QFileInfo(file.path).completeBaseName());
    if (match.hasMatch()) return match.captured(1).toInt();
    return std::nullopt;
}

void Lookup::retrieve(SecretAction action, QByteArray token)
{
    const auto generation = ++secret_generation_;
    saving_ = true;
    token_.fill(0);
    token_.clear();
    emit state_changed();
    const QPointer<Lookup> guard(this);
    keychain_(action, std::move(token),
              [this, generation, guard, action](bool ok, QByteArray secret) {
        if (!guard || generation != secret_generation_) return;
        saving_ = false;
        if (action == SecretAction::Erase) {
            notice_ = ok ? tr("已删除系统凭据") : tr("未能删除系统凭据");
        } else if (permissions_.enabled && ok && safe_token(secret)) {
            token_ = std::move(secret);
            notice_.clear();
            if (!waiting_.isEmpty()) timer_->start();
        } else if (permissions_.enabled) {
            notice_ = tr("无法读取或保存令牌，请检查系统凭据库");
        }
        emit state_changed();
    });
}

void Lookup::save_policy()
{
    QSettings settings;
    settings.setValue("library/online", permissions_.enabled);
    settings.setValue("library/automatic", permissions_.automatic);
    settings.setValue("library/images", permissions_.images);
    settings.setValue("library/approvedRoots", QStringList(permissions_.libraries.values()));
}

void Lookup::roots_changed()
{
    QSet<QString> known{downloads};
    for (const auto& root : catalog_->roots()) known.insert(path_key(root));
    permissions_.libraries.intersect(known);
    save_policy();
    stop();
}

void Lookup::configure(Permissions policy, QByteArray new_token)
{
    if (!policy.enabled) policy = {};
    notice_.clear();
    permissions_ = std::move(policy);
    roots_changed();
    if (!permissions_.enabled) {
        token_.fill(0);
        token_.clear();
    } else if (!new_token.isEmpty()) {
        if (safe_token(new_token)) {
            retrieve(SecretAction::Write, std::move(new_token));
        } else {
            token_.fill(0);
            token_.clear();
            notice_ = tr("访问令牌格式无效");
        }
    } else if (token_.isEmpty() && !saving_) {
        retrieve(SecretAction::Read, {});
    }
    emit state_changed();
}

void Lookup::forget()
{
    configure({});
    retrieve(SecretAction::Erase, {});
}

void Lookup::stop()
{
    ++generation_;
    timer_->stop();
    waiting_.clear();
    candidates_.clear();
    job_.reset();
    if (reply_) {
        auto* old = reply_.data();
        reply_.clear();
        old->disconnect(this);
        old->abort();
        old->deleteLater();
    }
    catalog_->drop_pending_matches();
    emit state_changed();
}

void Lookup::stop_manual()
{
    if (!job_ || job_->automatic) return;
    ++generation_;
    if (reply_) {
        auto* old = reply_.data();
        reply_.clear();
        old->disconnect(this);
        old->abort();
        old->deleteLater();
    }
    finish_job();
}

void Lookup::enqueue_new()
{
    if (!permissions_.enabled || !permissions_.automatic) return;
    for (const auto& file : catalog_->snapshot().files) {
        if (waiting_.size() >= max_pending) break;
        if (!file.discovered || file.edits.locked || file.identified || !file.available) continue;
        if (!permissions_.libraries.contains(library_key(file))) continue;
        if (!safe_text(suggestion(file)) || !release_year(file)) continue;
        waiting_.enqueue(file.path);
    }
    if (!job_ && !waiting_.isEmpty() && ready() && !timer_->isActive()) timer_->start();
}

void Lookup::run_next()
{
    if (job_ || !ready() || !permissions_.automatic) return;
    if (retry_at_ > QDateTime::currentDateTimeUtc()) {
        timer_->start(1200);
        return;
    }
    while (!waiting_.isEmpty()) {
        const auto* file = catalog_->find(waiting_.dequeue());
        if (!file || !allowed(*file) || file->identified) continue;
        const auto title = suggestion(*file);
        const auto year = release_year(*file);
        if (!safe_text(title) || !year) continue;
        query({*file, title, *year, !file->info.show_title.isEmpty(), true});
        return;
    }
}

bool Lookup::search(const Entry& file, const QString& title, int year, bool series)
{
    if (!current(file) || !safe_text(title) || year < 0 || year > 9999 || reply_) return false;
    stop_manual();
    query({file, title.trimmed(), year, series, false});
    return true;
}

void Lookup::query(Job job)
{
    job_ = job;
    candidates_.clear();
    notice_.clear();
    QUrl url(job.series ? QStringLiteral("https://api.themoviedb.org/3/search/tv")
                        : QStringLiteral("https://api.themoviedb.org/3/search/movie"));
    QUrlQuery args;
    args.addQueryItem("query", QString::fromLatin1(QUrl::toPercentEncoding(job.title)));
    args.addQueryItem("language", "zh-CN");
    args.addQueryItem("include_adult", "false");
    if (job.year > 0)
        args.addQueryItem(job.series ? "first_air_date_year" : "year", QString::number(job.year));
    url.setQuery(args);
    send(url, false, [this, job](const QByteArray& bytes) {
        const auto json = QJsonDocument::fromJson(bytes).object();
        if (!json.value("results").isArray()) {
            fail(tr("TMDB 返回的资料格式无效"));
            return;
        }
        candidates_ = parse_candidates(json.value("results").toArray(), job.series);
        if (!job.automatic) {
            emit results_ready(job.file.path);
            emit state_changed();
            return;
        }
        // Automatic recognition is conservative. Ambiguous and paged
        // results remain unmatched until the user chooses a candidate.
        if (candidates_.size() == 1 && json.value("total_results").toInt() == 1) {
            const auto& item = candidates_.first();
            if (item.match.year == job.year && item.match.title.compare(job.title, Qt::CaseInsensitive) == 0) {
                apply(job, item);
                return;
            }
        }
        finish_job();
    });
}

bool Lookup::choose(const Entry& file, int index)
{
    if (!job_ || job_->automatic || job_->file.path != file.path || reply_
        || !current(job_->file) || index < 0 || index >= candidates_.size()) return false;
    apply(*job_, candidates_.at(index));
    return true;
}

void Lookup::apply(Job job, Candidate item)
{
    item.match.manual = !job.automatic;
    if (permissions_.images && !item.poster.isEmpty()) {
        const QUrl url("https://image.tmdb.org/t/p/w342" + item.poster);
        send(url, true, [this, job, item](QByteArray bytes) {
            if (permissions_.images) commit(job, item.match, std::move(bytes));
            else finish_job();
        });
        return;
    }
    commit(job, item.match);
}

void Lookup::commit(const Job& job, Match match, QByteArray art)
{
    if (current(job.file) && catalog_->confirm(job.file, std::move(match), std::move(art))) {
        const auto path = job.file.path;
        finish_job();
        emit applied(path);
    } else {
        fail(tr("文件或授权已变化，请重新匹配"));
    }
}

void Lookup::send(const QUrl& url, bool image, std::function<void(QByteArray)> done)
{
    if (!job_ || !current(job_->file) || (image && !permissions_.images)) {
        fail(tr("片库授权已变化"));
        return;
    }
    QNetworkRequest req(url);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    req.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);
    req.setTransferTimeout(12000);
    req.setRawHeader("Accept", image ? "image/jpeg, image/png, image/webp" : "application/json");
    if (!image) req.setRawHeader("Authorization", "Bearer " + token_);
    const auto generation = ++generation_;
    auto* reply = transport_->get(req);
    reply_ = reply;
    const qint64 limit = image ? max_image : max_json;
    reply->setReadBufferSize(limit + 1);
    connect(reply, &QNetworkReply::readyRead, this, [reply, limit] {
        if (reply->bytesAvailable() > limit || reply->header(QNetworkRequest::ContentLengthHeader).toLongLong() > limit)
            reply->abort();
    });
    QTimer::singleShot(20000, reply, [reply] {
        if (!reply->isFinished()) reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this,
            [this, generation, reply, limit, image, done = std::move(done)] {
        reply->deleteLater();
        if (generation != generation_ || reply_ != reply) return;
        reply_.clear();
        if (!job_ || !current(job_->file) || (image && !permissions_.images)) {
            fail(tr("片库授权或文件已变化"));
            return;
        }
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 429) {
            const auto delay = reply->rawHeader("Retry-After").toInt();
            retry_at_ = QDateTime::currentDateTimeUtc().addSecs(delay > 0 ? std::clamp(delay, 1, 86400) : 60);
            fail(tr("TMDB 请求受限，请稍后重试"));
            return;
        }
        if (status == 401 || status == 403) {
            token_.fill(0);
            token_.clear();
            fail(tr("TMDB 未授权，请检查访问令牌"));
            return;
        }
        if (reply->error() != QNetworkReply::NoError || status != 200 || reply->bytesAvailable() > limit) {
            fail(tr("无法获取 TMDB 资料，请稍后重试"));
            return;
        }
        auto body = reply->read(limit + 1);
        if (body.isEmpty() || body.size() > limit) {
            fail(tr("TMDB 响应为空或过大"));
            return;
        }
        done(std::move(body));
    });
    emit state_changed();
}

void Lookup::finish_job()
{
    job_.reset();
    candidates_.clear();
    if (!waiting_.isEmpty() && ready()) timer_->start();
    emit state_changed();
}

void Lookup::fail(const QString& message)
{
    const auto path = job_ ? job_->file.path : QString{};
    notice_ = message;
    finish_job();
    emit failed(path, message);
}

} // namespace falcon::desktop::media
