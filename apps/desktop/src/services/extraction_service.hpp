/**
 * @file extraction_service.hpp
 * @brief 桌面端解压作业服务（todo F-DL-EXTRACT，用户令 2026-12-03）
 *
 * 包装 ArchiveExtractor 引擎（QtConcurrent::run + QFutureWatcher）：
 *   - extract_to / extract_entry 异步作业（进度/完成信号跨线程送 UI）
 *   - 同一压缩包同时只跑一个作业（busy 防并发重复解压）
 *   - 自动解压设置面：全局开关（默认关——数据外发/自动行为默认关是
 *     用户硬要求）+ 每任务覆盖（QSettings 按 gid 存 always/never/缺省）
 *
 * libarchive 未接入（find_package 落空）时 available()=false，UI 侧
 * 据此隐藏解压入口，服务本身退化为空壳（作业直接报 LibarchiveMissing）。
 */

#pragma once

#include "archive_extract.hpp"

#include <QFutureWatcher>
#include <QObject>
#include <QString>

#include <QMap>
#include <unordered_map>

#include <atomic>

namespace falcon::desktop {

class ExtractionService : public QObject
{
    Q_OBJECT

public:
    explicit ExtractionService(QObject* parent = nullptr);

    /// 构建期是否接入 libarchive（UI 据此出/隐解压入口）
    static bool available();

    /// UI 展示面的压缩包扩展名白名单（zip/7z/tar 族/rar 族）
    static bool is_archive_path(const QString& path);

    /// 默认落点：压缩包同目录、去扩展名的同名目录
    static QString default_dest_for(const QString& archive_path);

    // ---- 自动解压设置（QSettings 持久化）----
    /// 全局开关，默认 false（自动行为默认关）
    static bool auto_extract_enabled();
    static void set_auto_extract_enabled(bool on);
    /// 每任务覆盖："always"/"never"/""（缺省=跟随全局）
    static QString task_auto_override(const QString& gid);
    static void set_task_auto_override(const QString& gid,
                                       const QString& mode);
    /// 按自动解压语义判定该 gid 是否要解压
    static bool should_auto_extract(const QString& gid);

    // ---- 作业面 ----
    /**
     * @brief 全量解压（异步）
     * @param dest_dir 目标目录；内部先经 resolve_dest_dir 消解同名冲突
     * @return 作业 id（<0 = 未启动：库未接入/路径非白名单包/同包已忙）
     */
    int extract_to(const QString& archive_path, const QString& dest_dir);

    /// 单条目解压（entry 须来自列表页的净化路径；异步）
    int extract_entry(const QString& archive_path,
                      const QString& entry_path, const QString& dest_dir);

    /// 取消作业（引擎在当前数据块边界收口为 Cancelled）
    void cancel_job(int job_id);

    /// 该压缩包是否有进行中的作业（防同包并发；无 = 0）
    int active_job_for(const QString& archive_path) const;

    /// 实际落点（消解后的 dest；未知作业返回空串）
    QString job_dest(int job_id) const;

signals:
    void job_started(int job_id, const QString& archive_path,
                     const QString& dest_dir);
    void job_progress(int job_id, quint64 bytes_done, quint64 bytes_total);
    void job_finished(int job_id, const QString& archive_path,
                      falcon::desktop::ArchiveError error,
                      const QString& dest_dir);

private:
    /// 作业公共装配（single_entry 选 run_extract_entry / run_extract）
    int start_job(bool single_entry, const QString& archive_path,
                  const QString& dest_dir, const QString& entry_path);

    struct Job
    {
        std::unique_ptr<ArchiveExtractor> extractor;
        QFutureWatcher<ArchiveError>* watcher = nullptr;
        QString archive_path;
        QString dest_dir;
    };

    void finish_job(int job_id, ArchiveError error);

    std::atomic<int> next_id_{1};
    // Job 持 unique_ptr 不可拷贝，QMap 值语义要求可拷贝 → 用 std 容器
    std::unordered_map<int, Job> jobs_;
    QMap<QString, int> active_job_by_archive_;
};

} // namespace falcon::desktop
