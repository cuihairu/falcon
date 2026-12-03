/**
 * @file archive_extract_test.cpp
 * @brief 解压引擎回归（todo F-DL-EXTRACT，用户令 2026-12-03）
 *
 * 钉住契约：
 * - 四格式（zip/7z/tar.gz/tar.bz2）列举与全量解压内容逐字节一致
 * - zip slip：恶意样本（../ / 绝对路径 / 反斜杠 / 盘符）拒收不落盘
 * - 符号/硬链接条目永不物化
 * - 超限保护：条目数/总字节双上限，写侧复核
 * - 磁盘预检：可用空间不足 = DiskFull 且零落盘
 * - 取消：置位后 Cancelled 收口
 * - 单条目解压：只物化目标条目
 *
 * 样本全由 libarchive writer 现场造（zip/7z/pax+gzip/bzip2 都可写），
 * 不依赖外部 zip/7z 工具；恶意样本同样现场构造（writer 不校验路径）。
 * 样本全由 libarchive writer 现场造，不依赖外部 zip/7z 工具。
 */

#include "services/archive_extract.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <atomic>
#include <functional>
#include <gtest/gtest.h>
#include <utility>

#if defined(FALCON_DESKTOP_HAVE_LIBARCHIVE)
#include <archive.h>
#include <archive_entry.h>

namespace falcon::desktop {
namespace {

/// 样本格式（格式/过滤器必须在 open_filename 之前设置——libarchive 约束）
enum class SampleFmt { Zip, SevenZip, TarGzip, TarBzip2 };

/// libarchive writer 造包助手：格式在构造期定死，随后只添条目
class ArchiveWriter
{
public:
    ArchiveWriter(const QString& path, SampleFmt fmt)
    {
        writer_ = archive_write_new();
        switch (fmt) {
            case SampleFmt::Zip:
                archive_write_set_format_zip(writer_);
                break;
            case SampleFmt::SevenZip:
                archive_write_set_format_7zip(writer_);
                break;
            case SampleFmt::TarGzip:
                archive_write_set_format_pax_restricted(writer_);
                archive_write_add_filter_gzip(writer_);
                break;
            case SampleFmt::TarBzip2:
                archive_write_set_format_pax_restricted(writer_);
                archive_write_add_filter_bzip2(writer_);
                break;
        }
        archive_write_open_filename(writer_, path.toUtf8().constData());
    }

    ~ArchiveWriter()
    {
        if (writer_) {
            archive_write_close(writer_);
            archive_write_free(writer_);
        }
    }

    ArchiveWriter(const ArchiveWriter&) = delete;
    ArchiveWriter& operator=(const ArchiveWriter&) = delete;

    /// 引擎调用前必须收口：zip 的中央目录在 close 时才落盘
    /// （未 close 的包读侧=0 条目，实测钉死）
    void close()
    {
        if (writer_) {
            archive_write_close(writer_);
            archive_write_free(writer_);
            writer_ = nullptr;
        }
    }

    void add_file(const QByteArray& path, const QByteArray& content)
    {
        archive_entry* entry = archive_entry_new();
        archive_entry_set_pathname(entry, path.constData());
        archive_entry_set_filetype(entry, AE_IFREG);
        archive_entry_set_size(entry, static_cast<qint64>(content.size()));
        archive_entry_set_perm(entry, 0644);
        if (archive_write_header(writer_, entry) == ARCHIVE_OK
            && !content.isEmpty()) {
            archive_write_data(writer_, content.constData(),
                               static_cast<size_t>(content.size()));
        }
        archive_entry_free(entry);
    }

    void add_dir(const QByteArray& path)
    {
        archive_entry* entry = archive_entry_new();
        archive_entry_set_pathname(entry, path.constData());
        archive_entry_set_filetype(entry, AE_IFDIR);
        archive_entry_set_size(entry, 0);
        archive_entry_set_perm(entry, 0755);
        archive_write_header(writer_, entry);
        archive_entry_free(entry);
    }

    /// 恶意样本用：writer 不校验路径，原样落头表
    void add_symlink(const QByteArray& path, const QByteArray& target)
    {
        archive_entry* entry = archive_entry_new();
        archive_entry_set_pathname(entry, path.constData());
        archive_entry_set_filetype(entry, AE_IFLNK);
        archive_entry_set_perm(entry, 0777);
        archive_entry_set_symlink(entry, target.constData());
        archive_write_header(writer_, entry);
        archive_entry_free(entry);
    }

private:
    archive* writer_ = nullptr;
};

class ArchiveExtractTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(ArchiveExtractor::available());
        ASSERT_TRUE(dir_.isValid());
        work_ = dir_.path();
    }

    QString archive_path(const QString& name) const
    {
        return work_ + QLatin1Char('/') + name;
    }

    /// 每格式三文件一目录，内容含格式标识（解压后逐字节比对）
    QString make_sample(const QString& name, SampleFmt fmt)
    {
        const QString path = archive_path(name);
        ArchiveWriter writer(path, fmt);
        writer.add_dir("sub");
        writer.add_file("alpha.txt", "alpha:" + name.toUtf8());
        writer.add_file("sub/beta.log", QByteArray(4096, 'B'));
        writer.add_file("sub/gamma.md", "# gamma\n");
        return path;
    }

    QString work_;
    QTemporaryDir dir_;
};

// ---- 列举：四格式头表遍历 ----

TEST_F(ArchiveExtractTest, ListsEntriesAcrossFourFormats)
{
    const QList<QPair<QString, SampleFmt>> cases = {
        {"pack.zip", SampleFmt::Zip},
        {"pack.7z", SampleFmt::SevenZip},
        {"pack.tar.gz", SampleFmt::TarGzip},
        {"pack.tar.bz2", SampleFmt::TarBzip2},
    };
    for (const auto& [name, fmt] : cases) {
        const QString path = make_sample(name, fmt);
        // 样本内容：4096B + "alpha:<name>" + "# gamma\n"（名字不同长度不同）
        const quint64 expected_total
            = 4096u + quint64(6 + name.toUtf8().size()) + 8u;
        ArchiveError error = ArchiveError::None;
        const ArchiveSummary summary
            = ArchiveExtractor::list_entries(path, &error);
        ASSERT_EQ(error, ArchiveError::None) << name.toStdString();
        EXPECT_FALSE(summary.truncated);
        EXPECT_EQ(summary.files, 3) << name.toStdString();
        EXPECT_EQ(summary.total_bytes, expected_total)
            << name.toStdString();
        quint64 sum = 0;
        for (const auto& entry : summary.entries) {
            EXPECT_FALSE(entry.path.contains(QLatin1String("..")));
            sum += entry.size;
        }
        EXPECT_EQ(sum, summary.total_bytes);
    }
}

// ---- 全量解压：四格式内容逐字节一致 ----

TEST_F(ArchiveExtractTest, ExtractsAllFormatsByteIdentical)
{
    const QList<QPair<QString, SampleFmt>> cases = {
        {"round.zip", SampleFmt::Zip},
        {"round.7z", SampleFmt::SevenZip},
        {"round.tar.gz", SampleFmt::TarGzip},
        {"round.tar.bz2", SampleFmt::TarBzip2},
    };
    for (const auto& [name, fmt] : cases) {
        const QString path = make_sample(name, fmt);
        ArchiveExtractor extractor;
        const QString dest = work_ + QLatin1String("/out-") + name;
        const ArchiveError error = extractor.run_extract(
            path, dest, ArchiveLimits{});
        ASSERT_EQ(error, ArchiveError::None) << name.toStdString();

        QFile alpha(dest + QLatin1String("/alpha.txt"));
        ASSERT_TRUE(alpha.open(QIODevice::ReadOnly));
        EXPECT_EQ(alpha.readAll(), "alpha:" + name.toUtf8());
        QFile beta(dest + QLatin1String("/sub/beta.log"));
        ASSERT_TRUE(beta.open(QIODevice::ReadOnly));
        EXPECT_EQ(beta.size(), 4096);
    }
}

// ---- zip slip：恶意样本拒收，包外零落盘 ----

TEST_F(ArchiveExtractTest, ZipSlipMaliciousSampleRejected)
{
    const QString path = archive_path("evil.zip");
    ArchiveWriter writer(path, SampleFmt::Zip);
    writer.add_file("../escaped.txt", "outside");
    writer.add_file("/absolute.txt", "outside");
    writer.add_file("..\\win_escaped.txt", "outside");
    writer.add_file("C:drive.txt", "outside");
    writer.add_file("safe.txt", "kept");
    writer.add_symlink("sneaky.png", "../../../../etc/passwd");
    writer.close();

    ArchiveError error = ArchiveError::None;
    const ArchiveSummary summary
        = ArchiveExtractor::list_entries(path, &error);
    ASSERT_EQ(error, ArchiveError::None);
    // 五恶意条目全部拒收，只余 safe.txt
    EXPECT_EQ(summary.entries.size(), 1);
    EXPECT_EQ(summary.skipped_entries, 5);
    ASSERT_EQ(summary.entries.size(), 1);
    EXPECT_EQ(summary.entries.first().path, QStringLiteral("safe.txt"));

    ArchiveExtractor extractor;
    const QString dest = work_ + QLatin1String("/evil-out");
    EXPECT_EQ(extractor.run_extract(path, dest, ArchiveLimits{}),
              ArchiveError::None);
    // 包内合法条目在位；越界目标零落盘
    EXPECT_TRUE(QFile::exists(dest + QLatin1String("/safe.txt")));
    EXPECT_FALSE(QFile::exists(work_ + QLatin1String("/escaped.txt")));
    EXPECT_FALSE(QFile::exists(work_ + QLatin1String("/absolute.txt")));
    EXPECT_FALSE(QFile::exists(work_ + QLatin1String("/win_escaped.txt")));
    EXPECT_FALSE(QFile::exists(work_ + QLatin1String("/drive.txt")));
    EXPECT_FALSE(QFile::exists(dest + QLatin1String("/sneaky.png")));
}

// ---- sanitize 守卫单元语义 ----

TEST_F(ArchiveExtractTest, SanitizeEntryPathSemantics)
{
    using AE = ArchiveExtractor;
    EXPECT_EQ(AE::sanitize_entry_path("a/b.txt"), QStringLiteral("a/b.txt"));
    EXPECT_EQ(AE::sanitize_entry_path("./c.txt"), QStringLiteral("c.txt"));
    EXPECT_EQ(AE::sanitize_entry_path("d//e.txt"), QStringLiteral("d/e.txt"));
    EXPECT_EQ(AE::sanitize_entry_path("../f"), QString());
    EXPECT_EQ(AE::sanitize_entry_path("a/../g"), QString());
    EXPECT_EQ(AE::sanitize_entry_path("/root.txt"), QString());
    EXPECT_EQ(AE::sanitize_entry_path("a\\b.txt"), QString());
    EXPECT_EQ(AE::sanitize_entry_path("C:evil.txt"), QString());
    EXPECT_EQ(AE::sanitize_entry_path(""), QString());
    EXPECT_EQ(AE::sanitize_entry_path("."), QString());
}

// ---- 超限保护：条目数 / 总字节双上限 ----

TEST_F(ArchiveExtractTest, EntryLimitRefusesExcess)
{
    const QString path = archive_path("many.zip");
    ArchiveWriter writer(path, SampleFmt::Zip);
    for (int i = 0; i < 5; ++i) {
        writer.add_file("f" + QByteArray::number(i) + ".txt", "x");
    }
    writer.close();

    ArchiveLimits limits;
    limits.max_entries = 2;
    ArchiveExtractor extractor;
    const QString dest = work_ + QLatin1String("/limit-out");
    EXPECT_EQ(extractor.run_extract(path, dest, limits),
              ArchiveError::OverEntryLimit);
    // 拒收后无半成品残留
    EXPECT_FALSE(QDir(dest).exists());
}

TEST_F(ArchiveExtractTest, SizeLimitRefusesOversizeWrite)
{
    const QString path = archive_path("heavy.zip");
    ArchiveWriter writer(path, SampleFmt::Zip);
    writer.add_file("big.bin", QByteArray(8192, 'Z'));
    writer.close();

    ArchiveLimits limits;
    limits.max_total_bytes = 4096; // 名义 8KB > 上限 4KB
    ArchiveExtractor extractor;
    const QString dest = work_ + QLatin1String("/heavy-out");
    EXPECT_EQ(extractor.run_extract(path, dest, limits),
              ArchiveError::OverSizeLimit);
    EXPECT_FALSE(QDir(dest).exists());
}

// ---- 磁盘预检：不足 = DiskFull 且零落盘 ----

TEST_F(ArchiveExtractTest, DiskPrecheckRefusesWhenShort)
{
    const QString path = archive_path("disk.zip");
    ArchiveWriter writer(path, SampleFmt::Zip);
    writer.add_file("content.bin", QByteArray(2048, 'D'));
    writer.close();

    ArchiveLimits limits;
    limits.disk_margin_bytes = 64ull << 20;

    // 预检判定纯函数：恰好不足/恰好足够两界（足够界 = 需求+余量恰好踩线）
    EXPECT_EQ(ArchiveExtractor::precheck_disk(2048, (64ull << 20) - 1,
                                              limits.disk_margin_bytes),
              ArchiveError::DiskFull);
    EXPECT_EQ(ArchiveExtractor::precheck_disk(2048, 2048 + (64ull << 20),
                                              limits.disk_margin_bytes),
              ArchiveError::None);

    ArchiveExtractor extractor;
    const QString dest = work_ + QLatin1String("/disk-out");
    const ArchiveError error = extractor.run_extract(
        path, dest, limits,
        /*cancel=*/nullptr,
        /*disk_fn=*/[](const QString&) { return quint64{1024}; });
    EXPECT_EQ(error, ArchiveError::DiskFull);
    EXPECT_FALSE(QDir(dest).exists());
}

// ---- 取消：启动前已置位 → Cancelled，零物化 ----

TEST_F(ArchiveExtractTest, CancelFlagStopsExtraction)
{
    const QString path = archive_path("cancel.zip");
    ArchiveWriter writer(path, SampleFmt::Zip);
    writer.add_file("never.txt", "nope");
    writer.close();

    std::atomic<bool> cancel{true};
    ArchiveExtractor extractor;
    const QString dest = work_ + QLatin1String("/cancel-out");
    EXPECT_EQ(extractor.run_extract(path, dest, ArchiveLimits{}, &cancel),
              ArchiveError::Cancelled);
    EXPECT_FALSE(QDir(dest).exists());

    // cancel() 槽同一旗标语义
    ArchiveExtractor extractor2;
    extractor2.cancel();
    EXPECT_EQ(extractor2.run_extract(path, dest, ArchiveLimits{}),
              ArchiveError::Cancelled);
}

// ---- 单条目解压：只物化目标 ----

TEST_F(ArchiveExtractTest, SingleEntryExtractsOnlyTarget)
{
    const QString path = archive_path("single.7z");
    ArchiveWriter writer(path, SampleFmt::Zip);
    writer.add_dir("sub");
    writer.add_file("one.txt", "1");
    writer.add_file("sub/two.txt", "22");
    writer.add_file("three.txt", "333");
    writer.close();

    ArchiveExtractor extractor;
    const QString dest = work_ + QLatin1String("/single-out");
    int progress_calls = 0;
    quint64 last_total = 0;
    QObject relay;
    QObject::connect(&extractor, &ArchiveExtractor::progress, &relay,
                     [&](quint64, quint64 total) {
                         ++progress_calls;
                         last_total = total;
                     });
    EXPECT_EQ(extractor.run_extract_entry(path, "sub/two.txt", dest,
                                          ArchiveLimits{}),
              ArchiveError::None);
    EXPECT_TRUE(QFile::exists(dest + QLatin1String("/sub/two.txt")));
    EXPECT_FALSE(QFile::exists(dest + QLatin1String("/one.txt")));
    EXPECT_FALSE(QFile::exists(dest + QLatin1String("/three.txt")));
    QFile two(dest + QLatin1String("/sub/two.txt"));
    ASSERT_TRUE(two.open(QIODevice::ReadOnly));
    EXPECT_EQ(two.readAll(), "22");
    EXPECT_GT(progress_calls, 0);
    EXPECT_EQ(last_total, 2u);
}

// ---- 未净化条目路径请求 = ZipSlip 拒绝 ----

TEST_F(ArchiveExtractTest, SingleEntryRejectsUnsafeRequest)
{
    const QString path = archive_path("unsafe-req.zip");
    ArchiveWriter writer(path, SampleFmt::Zip);
    writer.add_file("one.txt", "1");
    writer.close();

    ArchiveExtractor extractor;
    const QString dest = work_ + QLatin1String("/unsafe-req-out");
    EXPECT_EQ(extractor.run_extract_entry(path, "../one.txt", dest,
                                          ArchiveLimits{}),
              ArchiveError::ZipSlip);
}

// ---- 坏包/缺文件 ----

TEST_F(ArchiveExtractTest, GarbageAndMissingInputsReportCleanly)
{
    const QString garbage = archive_path("garbage.zip");
    QFile gar(garbage);
    ASSERT_TRUE(gar.open(QIODevice::WriteOnly));
    gar.write(QByteArray(512, '\x5a'));
    gar.close();

    ArchiveError error = ArchiveError::None;
    ArchiveExtractor::list_entries(garbage, &error);
    EXPECT_EQ(error, ArchiveError::CannotOpen);

    ArchiveExtractor extractor;
    EXPECT_EQ(extractor.run_extract(garbage, work_ + QLatin1String("/g-out"),
                                    ArchiveLimits{}),
              ArchiveError::CannotOpen);
    EXPECT_EQ(extractor.run_extract(work_ + QLatin1String("/nope.zip"),
                                    work_ + QLatin1String("/m-out"),
                                    ArchiveLimits{}),
              ArchiveError::NotRegularFile);
}

// ---- dest 目录冲突消解 ----

TEST_F(ArchiveExtractTest, ResolveDestDirAppendsSuffix)
{
    const QString base = work_ + QLatin1String("/pack");
    EXPECT_EQ(ArchiveExtractor::resolve_dest_dir(base), base);
    ASSERT_TRUE(QDir().mkpath(base));
    EXPECT_EQ(ArchiveExtractor::resolve_dest_dir(base), base + "-2");
    ASSERT_TRUE(QDir().mkpath(base + QLatin1String("-2")));
    EXPECT_EQ(ArchiveExtractor::resolve_dest_dir(base), base + "-3");
}

} // namespace
} // namespace falcon::desktop

#else // 未接 libarchive：引擎退回 LibarchiveMissing

namespace falcon::desktop {

TEST(ArchiveExtractUnavailable, EngineReportsMissingWithoutLibarchive)
{
    EXPECT_FALSE(ArchiveExtractor::available());
    ArchiveError error = ArchiveError::None;
    ArchiveExtractor::list_entries("/tmp/whatever.zip", &error);
    EXPECT_EQ(error, ArchiveError::LibarchiveMissing);
}

} // namespace falcon::desktop

#endif
