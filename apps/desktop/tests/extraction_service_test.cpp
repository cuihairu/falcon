/**
 * @file extraction_service_test.cpp
 * @brief ExtractionService 语义回归（todo F-DL-EXTRACT，用户令 2026-12-03）
 *
 * 钉住 UI 服务层契约（引擎层真实解压往返/zip slip 拒收在
 * archive_extract_test.cpp，两文件职责互补不重叠）：
 * - 扩展名白名单（zip/7z/tar 族/rar 族，大小写不敏感；非白名单拒单）
 * - 默认落点（复合扩展 .tar.gz 等一并剥掉）
 * - 自动解压语义：每任务覆盖 always/never 优先于全局开关，缺省跟随全局
 * - 同包 busy 防并发：作业未收口前第二个 extract_to 拒单（-1）
 * - job_started/job_finished 信号 + active_job_for 收口归零
 *
 * 自定义 main（QCoreApplication，无 gtest_main）：QtConcurrent 完成信号
 * 走事件循环投递，busy 收口断言需要 QEventLoop 自旋。
 */

#include "services/extraction_service.hpp"

#include "services/archive_extract.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QtConcurrent>

#include <gtest/gtest.h>

#if defined(FALCON_DESKTOP_HAVE_LIBARCHIVE)
#include <archive.h>
#include <archive_entry.h>
#endif

namespace falcon::desktop {
namespace {

#if defined(FALCON_DESKTOP_HAVE_LIBARCHIVE)

/// 最小 zip 造包助手（与 archive_extract_test.cpp 同款写法：格式在
/// open_filename 之前设置；close 后中央目录才落盘）
class ZipWriter
{
public:
    explicit ZipWriter(const QString& path)
    {
        writer_ = archive_write_new();
        archive_write_set_format_zip(writer_);
        archive_write_open_filename(writer_, path.toUtf8().constData());
    }

    ~ZipWriter()
    {
        if (writer_) {
            archive_write_close(writer_);
            archive_write_free(writer_);
        }
    }

    ZipWriter(const ZipWriter&) = delete;
    ZipWriter& operator=(const ZipWriter&) = delete;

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

private:
    archive* writer_ = nullptr;
};

#endif // FALCON_DESKTOP_HAVE_LIBARCHIVE

class ExtractionServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        // QSettings 键空间随测试进程隔离（org/app 在 main 设定）；
        // 每用例清一次，防前序用例的覆盖残留污染优先级断言
        QSettings settings;
        settings.clear();
    }

    /// 等待解压作业收口：自旋处理事件直到 job_finished 到达或超时。
    /// （不用 QEventLoop::exec + quit：完成信号可能早于 exec 到达，
    /// quit-before-exec 的语义不可靠，自旋无竞态）
    static void wait_for_finished(int& finished_count)
    {
        QElapsedTimer timer;
        timer.start();
        while (finished_count == 0 && timer.elapsed() < 10000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        }
    }
};

TEST_F(ExtractionServiceTest, IsArchivePathWhitelist)
{
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.zip")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.ZIP")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.7z")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.tar")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.tar.gz")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.tgz")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.tar.bz2")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.tbz2")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.tar.xz")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.txz")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.rar")));
    EXPECT_TRUE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.rar5")));

    // 非白名单：普通文件 / 扩展名只是恰好含关键字 / 无扩展名
    EXPECT_FALSE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.txt")));
    EXPECT_FALSE(ExtractionService::is_archive_path(
        QStringLiteral("/d/pkg.zip.txt")));
    EXPECT_FALSE(ExtractionService::is_archive_path(
        QStringLiteral("/d/archive")));
    EXPECT_FALSE(ExtractionService::is_archive_path(QString()));
}

TEST_F(ExtractionServiceTest, DefaultDestStripsCompoundExtension)
{
    // 期望值必须从同一套绝对路径归约得出：Windows 把 "/a/pkg.tar.gz"
    // 解析成 "<drive>:/a/pkg.tar.gz"，钉死 POSIX 字面量会在 Windows 上必红
    const QString root =
        QDir(QDir::tempPath()).filePath(QStringLiteral("falcon-extract-default"));
    const auto in_dir = [&root](const QString& leaf) {
        return root + QLatin1Char('/') + leaf;
    };
    const auto expect_dest = [&root](const QString& leaf) {
        return root + QLatin1Char('/') + leaf;
    };

    EXPECT_EQ(ExtractionService::default_dest_for(in_dir("pkg.tar.gz")),
              expect_dest("pkg"));
    EXPECT_EQ(ExtractionService::default_dest_for(in_dir("pkg.tar.bz2")),
              expect_dest("pkg"));
    EXPECT_EQ(ExtractionService::default_dest_for(in_dir("pkg.tar.xz")),
              expect_dest("pkg"));
    EXPECT_EQ(ExtractionService::default_dest_for(in_dir("pkg.zip")),
              expect_dest("pkg"));
    // 名字带点：只剥扩展，不动主体
    EXPECT_EQ(ExtractionService::default_dest_for(in_dir("my.data.tar.xz")),
              expect_dest("my.data"));
    EXPECT_EQ(ExtractionService::default_dest_for(in_dir("v1.2.zip")),
              // 非复合扩展走 completeBaseName：只剥最后一个扩展，
              // 点号主体保留（v1.2.zip → v1.2，不吞掉版本号）
              expect_dest("v1.2"));
}

TEST_F(ExtractionServiceTest, AutoOverridePrecedenceOverGlobalSwitch)
{
    const QString gid = QStringLiteral("42");

    // 缺省：全局关 + 无覆盖 = 不解压
    EXPECT_FALSE(ExtractionService::should_auto_extract(gid));

    // 全局开 + 无覆盖 = 解压
    ExtractionService::set_auto_extract_enabled(true);
    EXPECT_TRUE(ExtractionService::should_auto_extract(gid));

    // 每任务 never 优先于全局开
    ExtractionService::set_task_auto_override(gid, QStringLiteral("never"));
    EXPECT_FALSE(ExtractionService::should_auto_extract(gid));

    // 每任务 always 优先于全局关
    ExtractionService::set_auto_extract_enabled(false);
    ExtractionService::set_task_auto_override(gid, QStringLiteral("always"));
    EXPECT_TRUE(ExtractionService::should_auto_extract(gid));

    // 覆盖只作用于自己：同进程其他 gid 跟随全局（关）
    EXPECT_FALSE(ExtractionService::should_auto_extract(
        QStringLiteral("43")));

    // 非法值按缺省清洗（跟随全局）
    ExtractionService::set_task_auto_override(gid, QStringLiteral("maybe"));
    EXPECT_EQ(ExtractionService::task_auto_override(gid), QString());
    EXPECT_FALSE(ExtractionService::should_auto_extract(gid));

    // 显式清除（空串）= 回到跟随全局
    ExtractionService::set_task_auto_override(gid, QStringLiteral("always"));
    ExtractionService::set_task_auto_override(gid, QString());
    EXPECT_EQ(ExtractionService::task_auto_override(gid), QString());
}

TEST_F(ExtractionServiceTest, ExtractToRejectsNonWhitelistPath)
{
    ExtractionService service;
    // 白名单外的「压缩包」直接拒单，不起作业（libarchive 接入与否无关）
    EXPECT_EQ(service.extract_to(QStringLiteral("/tmp/not-an-archive.txt"),
                                 QStringLiteral("/tmp/dest")),
              -1);
    // 白名单内但目录被占满的情形由引擎 resolve_dest_dir 消解；此处只钉
    // 服务层拒单语义，故不构造 -2..-999 目录（引擎测试已覆盖）
}

TEST_F(ExtractionServiceTest, CancelUnknownJobIsNoop)
{
    ExtractionService service;
    service.cancel_job(999); // 不存在的作业：静默无副作用
}

#if defined(FALCON_DESKTOP_HAVE_LIBARCHIVE)

TEST_F(ExtractionServiceTest, BusyGuardRejectsSecondJobOnSameArchive)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const QString archive = dir.path() + QStringLiteral("/sample.zip");

    {
        ZipWriter writer(archive);
        writer.add_file("alpha.txt", "alpha");
        writer.add_file("sub/beta.log", QByteArray(64, 'b'));
        writer.close(); // 中央目录此刻才落盘
    }

    ExtractionService service;
    ASSERT_TRUE(ExtractionService::available());

    int finished_count = 0;
    QObject::connect(&service, &ExtractionService::job_finished,
                     &service,
                     [&finished_count](int, const QString&, ArchiveError,
                                       const QString&) { ++finished_count; });

    // 第一个作业起跑（作业在 QtConcurrent 线程池；finish 走事件循环，
    // 本线程不 spin 期间它不可能收口）
    const int job1 = service.extract_to(
        archive, dir.path() + QStringLiteral("/out1"));
    ASSERT_GT(job1, 0);
    EXPECT_EQ(service.active_job_for(archive), job1);
    EXPECT_FALSE(service.job_dest(job1).isEmpty());

    // 同包第二单被 busy 守卫拒绝；不同包不受影响（这里无第二包，只钉拒单）
    EXPECT_EQ(service.extract_to(archive,
                                 dir.path() + QStringLiteral("/out2")),
              -1);

    // 等第一个作业收口：active 归零、信号恰好一次、成品落盘
    wait_for_finished(finished_count);
    EXPECT_EQ(finished_count, 1);
    EXPECT_EQ(service.active_job_for(archive), 0);
    EXPECT_TRUE(QFile::exists(dir.path() + QStringLiteral("/out1/alpha.txt")));
    EXPECT_TRUE(QFile::exists(dir.path()
                              + QStringLiteral("/out1/sub/beta.log")));
}

TEST_F(ExtractionServiceTest, JobCancelledViaServiceStopsCleanly)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    // 多条目包，给取消留出块间窗口
    const QString archive = dir.path() + QStringLiteral("/sample.zip");
    {
        ZipWriter writer(archive);
        for (int i = 0; i < 200; ++i) {
            writer.add_file(QByteArray("f") + QByteArray::number(i),
                            QByteArray(4096, 'x'));
        }
        writer.close();
    }

    ExtractionService service;
    int finished_count = 0;
    ArchiveError last_error = ArchiveError::None;
    QObject::connect(&service, &ExtractionService::job_finished,
                     &service,
                     [&](int, const QString&, ArchiveError error,
                         const QString&) {
                         ++finished_count;
                         last_error = error;
                     });

    const int job = service.extract_to(
        archive, dir.path() + QStringLiteral("/out"));
    ASSERT_GT(job, 0);
    service.cancel_job(job); // 立即置位：作业在任何条目落盘前后收口均可

    wait_for_finished(finished_count);
    EXPECT_EQ(finished_count, 1);
    EXPECT_EQ(last_error, ArchiveError::Cancelled);
    EXPECT_EQ(service.active_job_for(archive), 0);
}

#endif // FALCON_DESKTOP_HAVE_LIBARCHIVE

} // namespace
} // namespace falcon::desktop

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    // QSettings 键空间与生产隔离（settings.clear() 只清本键空间）
    QCoreApplication::setOrganizationName(QStringLiteral("falcon-test"));
    QCoreApplication::setApplicationName(QStringLiteral("extraction-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
