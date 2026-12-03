/**
 * @file archive_extract.cpp
 * @brief ArchiveExtractor 实现（todo F-DL-EXTRACT，用户令 2026-12-03）
 */

#include "archive_extract.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#if defined(Q_OS_WIN)
#include <windows.h>
#else
#include <sys/statvfs.h>
#endif

// libarchive 头与全部 API 引用都在 FALCON_DESKTOP_HAVE_LIBARCHIVE 门内：
// 构建未接入时本文件要能独立编译（头文件契约「原样编译」，CI ubuntu
// 无 libarchive 实证 fatal error）——available() 恒 false，各入口早退
#ifdef FALCON_DESKTOP_HAVE_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif


namespace falcon::desktop {

namespace {

/// 读取缓冲（64KB：解压热循环的拷贝粒度）
constexpr int kReadChunkBytes = 64 * 1024;
/// 列举条目硬上限（防恶意头表撑爆内存；与用户上限取小者）
constexpr int kListHardCap = 20000;

#ifdef FALCON_DESKTOP_HAVE_LIBARCHIVE
/// 每次 next_header 的可接受返回：OK/WARN 都算拿到条目
bool header_usable(int r)
{
    return r == ARCHIVE_OK || r == ARCHIVE_WARN;
}

bool entry_is_dir(archive_entry* entry)
{
    return archive_entry_filetype(entry) == AE_IFDIR;
}

bool entry_is_regular(archive_entry* entry)
{
    return archive_entry_filetype(entry) == AE_IFREG;
}

/// 符号/硬链接条目一律不物化（链接目标在包外 = 越界写通路）
bool entry_is_link(archive_entry* entry)
{
    return archive_entry_symlink(entry) != nullptr
           || archive_entry_hardlink(entry) != nullptr;
}

quint64 entry_size(archive_entry* entry)
{
    return static_cast<quint64>(qMax<qint64>(0, archive_entry_size(entry)));
}
#endif // FALCON_DESKTOP_HAVE_LIBARCHIVE

/// 磁盘可用空间（POSIX statvfs；Windows 走 GetDiskFreeSpaceExW）
#if defined(Q_OS_WIN)
quint64 disk_available_bytes(const QString& dir)
{
    const QString root = QFileInfo(dir).absolutePath();
    ULARGE_INTEGER free_bytes;
    if (!GetDiskFreeSpaceExW(reinterpret_cast<const wchar_t*>(root.utf16()),
                             &free_bytes, nullptr, nullptr)) {
        return 0;
    }
    return static_cast<quint64>(free_bytes.QuadPart);
}
#else
quint64 disk_available_bytes(const QString& dir)
{
    struct statvfs vfs;
    if (statvfs(dir.toUtf8().constData(), &vfs) != 0) {
        return 0; // 探不到 = 按不足处理（宁拒误放）
    }
    return static_cast<quint64>(vfs.f_bavail) * static_cast<quint64>(vfs.f_frsize);
}
#endif

/// 打开归档（format/filter 全支持；失败时 error 填 CannotOpen）
#ifdef FALCON_DESKTOP_HAVE_LIBARCHIVE
archive* open_reader(const QString& path, ArchiveError* error)
{
    archive* a = archive_read_new();
    archive_read_support_format_all(a);
    archive_read_support_filter_all(a);
    if (archive_read_open_filename(a, path.toUtf8().constData(), kReadChunkBytes)
        != ARCHIVE_OK) {
        archive_read_free(a);
        if (error) {
            *error = ArchiveError::CannotOpen;
        }
        return nullptr;
    }
    return a;
}
#endif // FALCON_DESKTOP_HAVE_LIBARCHIVE

/// 目标文件父目录链（不存在则 mkpath；失败返回 false）
bool ensure_parent_dirs(const QString& dest_path)
{
    return QFileInfo(dest_path).dir().mkpath(QStringLiteral("."));
}

} // namespace

ArchiveExtractor::ArchiveExtractor(QObject* parent)
    : QObject(parent)
{
}

bool ArchiveExtractor::available()
{
#ifdef FALCON_DESKTOP_HAVE_LIBARCHIVE
    return true;
#else
    return false;
#endif
}

QString ArchiveExtractor::sanitize_entry_path(const QString& raw_path)
{
    if (raw_path.isEmpty()) {
        return {};
    }
    // 绝对路径 / Windows 盘符 / 反斜杠分隔符（"..\" 越界惯用伎俩）
    if (raw_path.startsWith(QLatin1Char('/'))
        || raw_path.startsWith(QLatin1Char('\\'))) {
        return {};
    }
    if (raw_path.contains(QLatin1Char('\\'))) {
        return {};
    }
    static const QRegularExpression drive(QStringLiteral("^[A-Za-z]:"));
    if (raw_path.contains(drive)) {
        return {};
    }
    // 成分法：跳过 "."，出现 ".." 即拒收（不留任何上跳出口）
    QStringList parts;
    const QStringList raw_parts
        = raw_path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString& part : raw_parts) {
        if (part == QLatin1String(".")) {
            continue;
        }
        if (part == QLatin1String("..")) {
            return {};
        }
        parts.push_back(part);
    }
    if (parts.isEmpty()) {
        return {};
    }
    return parts.join(QLatin1Char('/'));
}

ArchiveError ArchiveExtractor::precheck_disk(quint64 needed_bytes,
                                             quint64 available_bytes,
                                             quint64 margin_bytes)
{
    if (available_bytes < needed_bytes + margin_bytes) {
        return ArchiveError::DiskFull;
    }
    return ArchiveError::None;
}

QString ArchiveExtractor::resolve_dest_dir(const QString& base_dir)
{
    if (!QFileInfo::exists(base_dir)) {
        return base_dir;
    }
    for (int i = 2; i < 1000; ++i) {
        const QString candidate
            = base_dir + QLatin1Char('-') + QString::number(i);
        if (!QFileInfo::exists(candidate)) {
            return candidate;
        }
    }
    return {}; // 999 个同名目录都占着：放弃（调用方按写失败报）
}

ArchiveSummary ArchiveExtractor::list_entries(const QString& archive_path,
                                              ArchiveError* error)
{
    ArchiveSummary summary;
    if (error) {
        *error = ArchiveError::None;
    }
    if (!available()) {
        if (error) {
            *error = ArchiveError::LibarchiveMissing;
        }
        return summary;
    }
    const QFileInfo info(archive_path);
    if (!info.exists() || !info.isFile()) {
        if (error) {
            *error = ArchiveError::NotRegularFile;
        }
        return summary;
    }

#ifndef FALCON_DESKTOP_HAVE_LIBARCHIVE
    // 无 libarchive 构建：available() 恒 false，上面的守卫已拦，这里只补
    // 返回路径让本文件不依赖 libarchive 头也能原样编译（头文件契约）
    if (error) {
        *error = ArchiveError::LibarchiveMissing;
    }
    return summary;
#else
    ArchiveError local_error = ArchiveError::None;
    archive* a = open_reader(archive_path, &local_error);
    if (!a) {
        if (error) {
            *error = local_error;
        }
        return summary;
    }

    // 列举面只受硬上限约束（内存滥用防线）；用户上限由解压前复核
    archive_entry* entry = nullptr;
    int r = ARCHIVE_OK;
    while ((r = archive_read_next_header(a, &entry)) != ARCHIVE_EOF) {
        if (!header_usable(r)) {
            // 头表半路损坏：已拿到的条目不返回，按打不开报
            archive_read_free(a);
            if (error) {
                *error = ArchiveError::CannotOpen;
            }
            return ArchiveSummary{};
        }
        const QString safe = sanitize_entry_path(
            QString::fromUtf8(archive_entry_pathname(entry)));
        if (safe.isEmpty() || entry_is_link(entry)) {
            ++summary.skipped_entries;
            archive_read_data_skip(a);
            continue;
        }
        ArchiveEntryInfo item;
        item.path = safe;
        item.is_dir = entry_is_dir(entry);
        item.size = entry_size(entry);
        if (!item.is_dir) {
            ++summary.files;
            summary.total_bytes += item.size;
        }
        summary.entries.push_back(item);
        if (summary.entries.size() >= kListHardCap) {
            summary.truncated = true;
            break; // 截断返回：列举是预览面，不当作错误
        }
        archive_read_data_skip(a);
    }
    archive_read_free(a);
    return summary;
#endif // FALCON_DESKTOP_HAVE_LIBARCHIVE
}

ArchiveError ArchiveExtractor::run_extract(const QString& archive_path,
                                           const QString& dest_dir,
                                           const ArchiveLimits& limits,
                                           std::atomic<bool>* cancel,
                                           DiskAvailableFn disk_fn)
{
    if (!available()) {
        return ArchiveError::LibarchiveMissing;
    }
    const QFileInfo info(archive_path);
    if (!info.exists() || !info.isFile()) {
        return ArchiveError::NotRegularFile;
    }
#ifndef FALCON_DESKTOP_HAVE_LIBARCHIVE
    // 无 libarchive 构建：available() 恒 false，上面的守卫已拦，这里只补
    // 返回路径（放在 mkpath 之前，避免未接库构建还动盘）
    (void)dest_dir;
    (void)limits;
    (void)cancel;
    (void)disk_fn;
    return ArchiveError::LibarchiveMissing;
#else
    // 目录是否调用前已存在：取消/失败清理只动本调用新建的目录
    const bool existed_before = QFileInfo::exists(dest_dir);
    if (!QDir().mkpath(dest_dir)) {
        return ArchiveError::WriteFailure;
    }
    // mkpath 之后的早退统一走这里：清掉本调用新建的空目录
    const auto bail = [&](ArchiveError error) {
        if (!existed_before) {
            QDir(dest_dir).removeRecursively();
        }
        return error;
    };

    // cancel() 槽的成员旗标与外部旗标任一置位即停（两者可并存）
    std::atomic<bool>* active_cancel
        = cancel ? cancel : &cancel_flag_;

    // 第一遍：头表列举出预估总量（超限与磁盘预检都在动盘前收口）
    ArchiveError list_error = ArchiveError::None;
    const ArchiveSummary summary = list_entries(archive_path, &list_error);
    if (list_error != ArchiveError::None) {
        return bail(list_error);
    }
    const qsizetype total_entries
        = summary.entries.size() + summary.skipped_entries;
    if (limits.max_entries > 0 && total_entries > limits.max_entries) {
        return bail(ArchiveError::OverEntryLimit);
    }
    const auto disk = disk_fn ? disk_fn : disk_available_bytes;
    if (precheck_disk(summary.total_bytes, disk(dest_dir),
                      limits.disk_margin_bytes)
        != ArchiveError::None) {
        return bail(ArchiveError::DiskFull);
    }

    if (active_cancel->load()) {
        return bail(ArchiveError::Cancelled);
    }

    // 第二遍：逐条目物化（写侧复核总量与条目数，防炸弹谎报尺寸）
    archive* a = open_reader(archive_path, nullptr);
    if (!a) {
        return ArchiveError::CannotOpen;
    }

    quint64 bytes_done = 0;
    const quint64 bytes_total = summary.total_bytes;
    int seen_entries = 0;
    ArchiveError result = ArchiveError::None;
    QByteArray buffer(kReadChunkBytes, Qt::Uninitialized);

    archive_entry* entry = nullptr;
    int r = ARCHIVE_OK;
    while ((r = archive_read_next_header(a, &entry)) != ARCHIVE_EOF) {
        if (!header_usable(r)) {
            result = ArchiveError::ReadFailure;
            break;
        }
        ++seen_entries;
        if (limits.max_entries > 0 && seen_entries > limits.max_entries) {
            result = ArchiveError::OverEntryLimit;
            break;
        }
        if (active_cancel->load()) {
            result = ArchiveError::Cancelled;
            break;
        }
        const QString safe = sanitize_entry_path(
            QString::fromUtf8(archive_entry_pathname(entry)));
        const bool link = entry_is_link(entry);
        if (safe.isEmpty() || link || !entry_is_regular(entry)) {
            // 目录靠文件落盘的 mkpath 成树；链接/特种条目永不物化
            archive_read_data_skip(a);
            continue;
        }
        const QString dest_path = dest_dir + QLatin1Char('/') + safe;
        if (!ensure_parent_dirs(dest_path)) {
            result = ArchiveError::WriteFailure;
            break;
        }
        QFile out(dest_path);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            result = ArchiveError::WriteFailure;
            break;
        }
        bool entry_ok = true;
        la_ssize_t n = 0;
        while ((n = archive_read_data(a, buffer.data(),
                       static_cast<size_t>(buffer.size()))) > 0) {
            if (out.write(buffer.constData(), n) != n) {
                result = ArchiveError::WriteFailure;
                entry_ok = false;
                break;
            }
            bytes_done += static_cast<quint64>(n);
            if (limits.max_total_bytes > 0
                && bytes_done > limits.max_total_bytes) {
                result = ArchiveError::OverSizeLimit;
                entry_ok = false;
                break;
            }
            if (active_cancel->load()) {
                result = ArchiveError::Cancelled;
                entry_ok = false;
                break;
            }
            emit progress(bytes_done, bytes_total);
        }
        out.close();
        if (!entry_ok) {
            break;
        }
        if (n < 0) {
            result = ArchiveError::ReadFailure;
            break;
        }
        // 进度兜底：条目收尾也发一次（0 字节文件等），防进度停格
        emit progress(bytes_done, bytes_total);
    }
    archive_read_free(a);

    if (result != ArchiveError::None && !existed_before) {
        QDir(dest_dir).removeRecursively(); // 只清自己新建的半成品
    }
    return result;
#endif // FALCON_DESKTOP_HAVE_LIBARCHIVE
}

ArchiveError ArchiveExtractor::run_extract_entry(const QString& archive_path,
                                                 const QString& entry_path,
                                                 const QString& dest_dir,
                                                 const ArchiveLimits& limits,
                                                 std::atomic<bool>* cancel,
                                                 DiskAvailableFn disk_fn)
{
    if (!available()) {
        return ArchiveError::LibarchiveMissing;
    }
    const QFileInfo info(archive_path);
    if (!info.exists() || !info.isFile()) {
        return ArchiveError::NotRegularFile;
    }
    // 请求的条目路径必须是已净化的相对路径（防调用方绕过守卫）
    const QString safe_request = sanitize_entry_path(entry_path);
    if (safe_request.isEmpty() || safe_request != entry_path) {
        return ArchiveError::ZipSlip;
    }
#ifndef FALCON_DESKTOP_HAVE_LIBARCHIVE
    // 无 libarchive 构建：available() 恒 false，上面的守卫已拦，这里只补
    // 返回路径（放在 mkpath 之前，避免未接库构建还动盘）
    (void)dest_dir;
    (void)limits;
    (void)cancel;
    (void)disk_fn;
    return ArchiveError::LibarchiveMissing;
#else
    if (!QDir().mkpath(dest_dir)) {
        return ArchiveError::WriteFailure;
    }
    // 单条目失败也清掉本调用新建的目录（成功则原样保留）
    const bool existed_before = QFileInfo::exists(dest_dir);
    const auto bail = [&](ArchiveError error) {
        if (error != ArchiveError::None && !existed_before) {
            QDir(dest_dir).removeRecursively();
        }
        return error;
    };
    std::atomic<bool>* active_cancel = cancel ? cancel : &cancel_flag_;
    const auto disk = disk_fn ? disk_fn : disk_available_bytes;

    archive* a = open_reader(archive_path, nullptr);
    if (!a) {
        return bail(ArchiveError::CannotOpen);
    }

    ArchiveError result = ArchiveError::None;
    QByteArray buffer(kReadChunkBytes, Qt::Uninitialized);
    archive_entry* entry = nullptr;
    int r = ARCHIVE_OK;
    while ((r = archive_read_next_header(a, &entry)) != ARCHIVE_EOF) {
        if (!header_usable(r)) {
            result = ArchiveError::ReadFailure;
            break;
        }
        const QString safe = sanitize_entry_path(
            QString::fromUtf8(archive_entry_pathname(entry)));
        if (safe != entry_path) {
            archive_read_data_skip(a);
            continue;
        }
        // 命中目标：链接/目录条目拒物化（与全量解压同口径）
        if (entry_is_link(entry) || !entry_is_regular(entry)) {
            result = ArchiveError::ZipSlip;
            break;
        }
        // 按条目名义尺寸 + 余量做磁盘预检
        if (precheck_disk(entry_size(entry), disk(dest_dir),
                          limits.disk_margin_bytes)
            != ArchiveError::None) {
            result = ArchiveError::DiskFull;
            break;
        }
        if (active_cancel->load()) {
            result = ArchiveError::Cancelled;
            break;
        }
        const QString dest_path = dest_dir + QLatin1Char('/') + entry_path;
        if (!ensure_parent_dirs(dest_path)) {
            result = ArchiveError::WriteFailure;
            break;
        }
        QFile out(dest_path);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            result = ArchiveError::WriteFailure;
            break;
        }
        quint64 bytes_done = 0;
        const quint64 bytes_total = entry_size(entry);
        bool entry_ok = true;
        la_ssize_t n = 0;
        while ((n = archive_read_data(a, buffer.data(),
                       static_cast<size_t>(buffer.size()))) > 0) {
            if (out.write(buffer.constData(), n) != n) {
                result = ArchiveError::WriteFailure;
                entry_ok = false;
                break;
            }
            bytes_done += static_cast<quint64>(n);
            if (limits.max_total_bytes > 0
                && bytes_done > limits.max_total_bytes) {
                result = ArchiveError::OverSizeLimit;
                entry_ok = false;
                break;
            }
            if (active_cancel->load()) {
                result = ArchiveError::Cancelled;
                entry_ok = false;
                break;
            }
            emit progress(bytes_done, bytes_total);
        }
        out.close();
        if (!entry_ok) {
            break;
        }
        if (n < 0) {
            result = ArchiveError::ReadFailure;
            break;
        }
        break; // 目标条目完成，收口
    }
    archive_read_free(a);

    if (result == ArchiveError::None
        && !QFileInfo::exists(dest_dir + QLatin1Char('/') + entry_path)) {
        result = ArchiveError::CannotOpen; // 遍历结束都没命中条目
    }
    return bail(result);
#endif // FALCON_DESKTOP_HAVE_LIBARCHIVE
}

} // namespace falcon::desktop
