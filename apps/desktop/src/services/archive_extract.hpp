/**
 * @file archive_extract.hpp
 * @brief 压缩包列举与解压引擎（todo F-DL-EXTRACT，用户令 2026-12-03）
 *
 * 选型（用户拍板）：libarchive 单库（BSD-2-Clause）——zip/7z/tar.gz/
 * tar.bz2 原生可读，rar5 只读。CMake 侧 find_package(LibArchive) QUIET
 * 可选接入：未接入时 available()=false，UI 隐藏解压入口，本文件代码
 * 原样编译（引擎各入口退回 LibarchiveMissing）。
 *
 * 安全面：
 *   - zip slip 防护：条目路径经 sanitize（拒绝对路径、盘符、反斜杠、
 *     ".." 成分），符号/硬链接条目不落盘（跳过计数），只物化常规文件与目录
 *   - 超限保护：条目数上限 + 解压总字节上限（列举与写侧双复核，防谎报尺寸）
 *   - 磁盘空间预检：解压前 dest 所在盘可用空间 ≥ 预估总量 + 余量
 *   - 全程只读源文件，解压输出只写进 dest_dir 之内；取消/失败清理只限
 *     本调用新建的目录（调用前已存在的目录绝不动）
 *
 * 线程语义：run_extract / run_extract_entry 阻塞在调用线程（配
 * QtConcurrent::run 用，UI 用 QFutureWatcher 收完成）；progress 信号
 * 跨线程自动排队到 UI 线程；cancel() 可从任意线程调。
 */

#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

namespace falcon::desktop {

/// 单个压缩包条目（流式遍历产物；path 已过安全过滤）
struct ArchiveEntryInfo {
    QString path;      ///< 条目内相对路径（'/' 分隔）
    quint64 size = 0;  ///< 解压后字节数（目录为 0）
    bool is_dir = false;
};

enum class ArchiveError {
    None,
    LibarchiveMissing,  ///< 构建时未接 libarchive（功能整体不可用）
    CannotOpen,         ///< 打不开/不是可识别的压缩包格式
    NotRegularFile,     ///< 输入路径不是常规文件
    ZipSlip,            ///< 条目路径越界（已拒收，不落盘）
    OverEntryLimit,     ///< 条目数超上限
    OverSizeLimit,      ///< 解压总字节超上限（写侧复核）
    DiskFull,           ///< 磁盘空间预检不足
    ReadFailure,        ///< 归档流读失败（数据损坏/截断）
    WriteFailure,       ///< 写盘失败（权限/中途真满等）
    Cancelled,
};

/// 解压上限（超限保护；0 = 不限，UI 层按设置覆写）
struct ArchiveLimits {
    quint64 max_total_bytes = 0;  ///< 解压总字节上限
    int max_entries = 0;          ///< 条目数上限
    quint64 disk_margin_bytes = 64ull << 20;  ///< 预检余量（默认 64MB）
};

/// 压缩包内容摘要（预览面「包含 N 个文件，共 X MB」的数据源）
struct ArchiveSummary {
    QList<ArchiveEntryInfo> entries;
    quint64 total_bytes = 0;
    int skipped_entries = 0;    ///< 安全拒收/不物化的条目数（符号链接等）
    bool truncated = false;     ///< 列举在硬上限处截断（仅防内存滥用）
    int files = 0;              ///< 常规文件条目数（不含目录）
};

/// 磁盘可用空间探针（测试注入口；缺省用真盘 statvfs）
using DiskAvailableFn = std::function<quint64(const QString&)>;

/**
 * @brief 压缩包列举/解压引擎
 *
 * 列举与守卫是静态纯函数（头表流式遍历，不解数据）；解压是成员阻塞
 * 调用，在工作线程跑，进度经信号跨线程送 UI。
 */
class ArchiveExtractor : public QObject
{
    Q_OBJECT

public:
    explicit ArchiveExtractor(QObject* parent = nullptr);

    /// 构建期是否接入 libarchive（决定 UI 是否出解压/压缩包预览入口）
    static bool available();

    /// 流式遍历头表出条目列表（不解数据）；error 输出失败原因。
    /// 列举只受引擎内部硬上限约束（内存滥用防线），用户上限由
    /// run_extract 解压前复核（limits 参数在那边生效）
    static ArchiveSummary list_entries(const QString& archive_path,
                                       ArchiveError* error);

    /// zip slip 守卫：合法条目返回净化后的相对路径，越界返回空串
    static QString sanitize_entry_path(const QString& raw_path);

    /// 磁盘预检判定（纯函数，测试钉语义）：不足 = DiskFull
    static ArchiveError precheck_disk(quint64 needed_bytes,
                                      quint64 available_bytes,
                                      quint64 margin_bytes);

    /// 目标目录冲突消解：base 不存在原样返回；存在追加 -2/-3/…
    static QString resolve_dest_dir(const QString& base_dir);

    /**
     * @brief 全量解压（阻塞，配 QtConcurrent::run 调用）
     *
     * 流程：头表列举 → 条目超限复核 → 磁盘预检 → 逐条目物化
     * （进度实时上报，写侧复核总量与条目数）。dest_dir 自动创建；
     * 取消/失败时若目录是本调用新建的则清掉半成品。
     * @param cancel 可选取消旗标（任意线程可置位）
     * @param disk_fn 可选磁盘探针（缺省 statvfs 真盘；测试注入假值）
     */
    ArchiveError run_extract(const QString& archive_path,
                             const QString& dest_dir,
                             const ArchiveLimits& limits,
                             std::atomic<bool>* cancel = nullptr,
                             DiskAvailableFn disk_fn = {});

    /// 解压单个条目（entry_path 须来自 list_entries 的净化路径）
    ArchiveError run_extract_entry(const QString& archive_path,
                                   const QString& entry_path,
                                   const QString& dest_dir,
                                   const ArchiveLimits& limits,
                                   std::atomic<bool>* cancel = nullptr,
                                   DiskAvailableFn disk_fn = {});

public slots:
    /// 请求停止（置位后解压循环在当前数据块边界收口为 Cancelled）
    void cancel() { cancel_flag_.store(true); }

signals:
    /// 解压进度（工作线程发，UI 自动排队；bytes_total 为头表预估总量）
    void progress(quint64 bytes_done, quint64 bytes_total);

private:
    std::atomic<bool> cancel_flag_{false};
};

} // namespace falcon::desktop
