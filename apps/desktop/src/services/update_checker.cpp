/**
 * @file update_checker.cpp
 * @brief GitHub Releases 检查更新服务实现
 * @author Falcon Team
 * @date 2026-09-28
 */

#include "update_checker.hpp"

#if __has_include("falcon_build_info.hpp")
#  include "falcon_build_info.hpp"
#endif

#include <falcon/version.hpp>

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>

namespace falcon::desktop {

namespace {

// 仓库 releases/latest 端点（GitHub API 强制要求 User-Agent 头）
constexpr const char* kLatestReleaseUrl =
    "https://api.github.com/repos/cuihairu/falcon/releases/latest";
constexpr const char* kNightlyReleaseUrl =
    "https://api.github.com/repos/cuihairu/falcon/releases/tags/nightly";
constexpr const char* kReleasesPageUrl =
    "https://github.com/cuihairu/falcon/releases";
constexpr int kTimeoutMs = 15000;

/** 剥 tag 前导 v/V */
QString strip_tag_prefix(const QString& tag)
{
    QString version = tag.trimmed();
    if (!version.isEmpty() && (version.startsWith(QLatin1Char('v'))
                               || version.startsWith(QLatin1Char('V')))) {
        version.remove(0, 1);
    }
    return version;
}

} // namespace

UpdateChecker::UpdateChecker(QObject* parent)
    : QObject(parent)
    , nam_(new QNetworkAccessManager(this))
    , checking_(false)
{
}

UpdateChecker::~UpdateChecker() = default;

QString UpdateChecker::current_version()
{
    return QString::fromLatin1(FALCON_VERSION_STRING);
}

bool UpdateChecker::is_newer_tag_version(const QString& tag)
{
    // 解析失败的 tag（非常规版本号）视作无更新，绝不误报
    const auto latest = falcon::Version::parse(strip_tag_prefix(tag).toStdString());
    const auto current = falcon::Version::parse(FALCON_VERSION_STRING);
    return latest.has_value() && current.has_value() && *latest > *current;
}

QString UpdateChecker::build_commit()
{
#ifdef FALCON_BUILD_COMMIT
    return QString::fromLatin1(FALCON_BUILD_COMMIT);
#else
    return {};
#endif
}

QString UpdateChecker::nightly_version_from_release_body(const QString& body)
{
    static const QRegularExpression nightly_version(
        QStringLiteral("nightly-\\d{8}-[0-9a-fA-F]{7,40}"));
    const auto match = nightly_version.match(body);
    return match.hasMatch() ? match.captured(0) : QString();
}

bool UpdateChecker::is_newer_nightly_build(const QString& body, const QString& local_commit)
{
    const QString release_version = nightly_version_from_release_body(body);
    if (release_version.isEmpty()) {
        return false;
    }
    const QString release_commit = release_version.section(QLatin1Char('-'), -1);
    return local_commit.isEmpty()
        || !local_commit.startsWith(release_commit, Qt::CaseInsensitive);
}

void UpdateChecker::check_for_updates(Channel channel)
{
    if (checking_) {
        return;
    }
    checking_ = true;

    const char* endpoint = channel == Channel::Dev ? kNightlyReleaseUrl : kLatestReleaseUrl;
    QNetworkRequest request{QUrl(QString::fromLatin1(endpoint))};
    request.setRawHeader("User-Agent", "Falcon-Desktop/" FALCON_VERSION_STRING);
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setTransferTimeout(kTimeoutMs);

    QNetworkReply* reply = nam_->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, channel]() {
        checking_ = false;
        reply->deleteLater();

        if (reply->error() != QNetworkReply::NoError) {
            emit check_failed(reply->errorString());
            return;
        }

        const auto doc = QJsonDocument::fromJson(reply->readAll());
        if (!doc.isObject()) {
            emit check_failed(tr("响应不是有效的 JSON"));
            return;
        }
        const auto obj = doc.object();
        const QString tag = obj.value("tag_name").toString();
        if (channel == Channel::Dev) {
            const QString release_body = obj.value("body").toString();
            const QString release_version = nightly_version_from_release_body(release_body);
            const QString local_commit = build_commit();
            if (tag != QLatin1String("nightly") || release_version.isEmpty()) {
                emit check_failed(tr("Nightly 发布信息格式无效"));
                return;
            }
            if (!is_newer_nightly_build(release_body, local_commit)) {
                emit up_to_date();
                return;
            }
            QString release_url = obj.value("html_url").toString();
            if (release_url.isEmpty()) {
                release_url = QString::fromLatin1(kReleasesPageUrl) + "/tag/nightly";
            }
            emit update_available(release_version, release_url);
            return;
        }
        if (strip_tag_prefix(tag).isEmpty()) {
            emit check_failed(tr("响应缺少 tag_name 字段"));
            return;
        }
        if (!is_newer_tag_version(tag)) {
            emit up_to_date();
            return;
        }
        QString release_url = obj.value("html_url").toString();
        if (release_url.isEmpty()) {
            release_url = QString::fromLatin1(kReleasesPageUrl);
        }
        emit update_available(strip_tag_prefix(tag), release_url);
    });
}

} // namespace falcon::desktop
