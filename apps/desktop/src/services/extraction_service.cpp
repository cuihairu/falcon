/**
 * @file extraction_service.cpp
 * @brief ExtractionService 实现（todo F-DL-EXTRACT，用户令 2026-12-03）
 */

#include "extraction_service.hpp"

#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QtConcurrent>

namespace falcon::desktop {

namespace {

/// 每任务覆盖的有效取值（QSettings 存原文，读侧清洗）
constexpr auto kOverrideAlways = "always";
constexpr auto kOverrideNever = "never";

bool suffix_matches(const QString& path, const QString& suffix)
{
    return path.endsWith(suffix, Qt::CaseInsensitive);
}

} // namespace

ExtractionService::ExtractionService(QObject* parent)
    : QObject(parent)
{
}

bool ExtractionService::available()
{
    return ArchiveExtractor::available();
}

bool ExtractionService::is_archive_path(const QString& path)
{
    // 顺序无关（endswith 非互斥）；rar 覆盖 rar4/rar5（libarchive 读侧）
    static const QList<QString> names = {
        QStringLiteral(".zip"),   QStringLiteral(".7z"),
        QStringLiteral(".tar"),   QStringLiteral(".tar.gz"),
        QStringLiteral(".tgz"),   QStringLiteral(".tar.bz2"),
        QStringLiteral(".tbz2"),  QStringLiteral(".tar.xz"),
        QStringLiteral(".txz"),   QStringLiteral(".rar"),
        QStringLiteral(".rar5"),
    };
    for (const QString& suffix : names) {
        if (suffix_matches(path, suffix)) {
            return true;
        }
    }
    return false;
}

QString ExtractionService::default_dest_for(const QString& archive_path)
{
    const QFileInfo info(archive_path);
    QString stem = info.fileName();
    // 去掉复合扩展（.tar.gz/.tar.bz2/.tar.xz 一并剥掉）
    static const QList<QString> compound = {
        QStringLiteral(".tar.gz"), QStringLiteral(".tar.bz2"),
        QStringLiteral(".tar.xz"),
    };
    for (const QString& suffix : compound) {
        if (stem.endsWith(suffix, Qt::CaseInsensitive)) {
            stem.chop(suffix.size());
            break;
        }
    }
    if (stem == info.fileName()) {
        stem = info.completeBaseName();
    }
    return info.absolutePath() + QLatin1Char('/') + stem;
}

bool ExtractionService::auto_extract_enabled()
{
    QSettings settings;
    return settings.value(QStringLiteral("extraction/auto_enabled"),
                          false)
        .toBool();
}

void ExtractionService::set_auto_extract_enabled(bool on)
{
    QSettings settings;
    settings.setValue(QStringLiteral("extraction/auto_enabled"), on);
}

QString ExtractionService::task_auto_override(const QString& gid)
{
    QSettings settings;
    const QString value = settings
        .value(QStringLiteral("extraction/auto_override/") + gid)
        .toString();
    if (value == QLatin1String(kOverrideAlways)
        || value == QLatin1String(kOverrideNever)) {
        return value;
    }
    return {}; // 未知值按缺省（跟随全局）
}

void ExtractionService::set_task_auto_override(const QString& gid,
                                               const QString& mode)
{
    QSettings settings;
    const QString key = QStringLiteral("extraction/auto_override/") + gid;
    if (mode == QLatin1String(kOverrideAlways)
        || mode == QLatin1String(kOverrideNever)) {
        settings.setValue(key, mode);
    } else {
        settings.remove(key); // 缺省/清除
    }
}

bool ExtractionService::should_auto_extract(const QString& gid)
{
    const QString override_mode = task_auto_override(gid);
    if (override_mode == QLatin1String(kOverrideAlways)) {
        return true;
    }
    if (override_mode == QLatin1String(kOverrideNever)) {
        return false;
    }
    return auto_extract_enabled();
}

int ExtractionService::extract_to(const QString& archive_path,
                                  const QString& dest_dir)
{
    if (!available() || !is_archive_path(archive_path)) {
        return -1;
    }
    const QString resolved
        = ArchiveExtractor::resolve_dest_dir(dest_dir);
    if (resolved.isEmpty()) {
        return -1; // 目标被 999 个同名目录占满：放弃
    }
    return start_job(/*single_entry=*/false, archive_path, resolved,
                     QString());
}

int ExtractionService::extract_entry(const QString& archive_path,
                                     const QString& entry_path,
                                     const QString& dest_dir)
{
    if (!available() || !is_archive_path(archive_path)) {
        return -1;
    }
    if (entry_path.isEmpty()) {
        return -1;
    }
    return start_job(/*single_entry=*/true, archive_path, dest_dir,
                     entry_path);
}

void ExtractionService::cancel_job(int job_id)
{
    const auto it = jobs_.find(job_id);
    if (it != jobs_.end() && it->second.extractor) {
        it->second.extractor->cancel();
    }
}

int ExtractionService::active_job_for(const QString& archive_path) const
{
    return active_job_by_archive_.value(archive_path, 0);
}

QString ExtractionService::job_dest(int job_id) const
{
    const auto it = jobs_.find(job_id);
    return it != jobs_.end() ? it->second.dest_dir : QString();
}

int ExtractionService::start_job(bool single_entry,
                                 const QString& archive_path,
                                 const QString& dest_dir,
                                 const QString& entry_path)
{
    if (active_job_by_archive_.contains(archive_path)) {
        return -1; // 同包并发：拒绝（上一个作业仍在跑）
    }
    const int job_id = next_id_.fetch_add(1);

    Job job;
    job.archive_path = archive_path;
    job.dest_dir = dest_dir;
    job.extractor = std::make_unique<ArchiveExtractor>();
    ArchiveExtractor* extractor = job.extractor.get();

    // 进度转发：extractor 在工作线程 emit，本连接自动排队到服务线程
    connect(extractor, &ArchiveExtractor::progress, this,
            [this, job_id](quint64 done, quint64 total) {
                emit job_progress(job_id, done, total);
            });

    auto* watcher = new QFutureWatcher<ArchiveError>(this);
    job.watcher = watcher;

    connect(watcher, &QFutureWatcher<ArchiveError>::finished, this,
            [this, watcher, job_id]() {
                const ArchiveError error = watcher->result();
                finish_job(job_id, error);
            });

    watcher->setFuture(QtConcurrent::run(
        [extractor, single_entry, archive_path, dest_dir, entry_path]() {
            if (single_entry) {
                return extractor->run_extract_entry(
                    archive_path, entry_path, dest_dir, ArchiveLimits{});
            }
            return extractor->run_extract(archive_path, dest_dir,
                                          ArchiveLimits{});
        }));

    jobs_.emplace(job_id, std::move(job));
    active_job_by_archive_.insert(archive_path, job_id);
    emit job_started(job_id, archive_path, dest_dir);
    return job_id;
}

void ExtractionService::finish_job(int job_id, ArchiveError error)
{
    const auto it = jobs_.find(job_id);
    if (it == jobs_.end()) {
        return;
    }
    const QString archive_path = it->second.archive_path;
    const QString dest_dir = it->second.dest_dir;
    if (active_job_by_archive_.value(archive_path) == job_id) {
        active_job_by_archive_.remove(archive_path);
    }
    if (it->second.watcher) {
        it->second.watcher->deleteLater();
    }
    it->second.extractor.reset(); // 引擎对象随作业收口
    jobs_.erase(it);
    emit job_finished(job_id, archive_path, error, dest_dir);
}

} // namespace falcon::desktop
