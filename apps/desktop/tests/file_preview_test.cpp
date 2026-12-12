/**
 * @file file_preview_test.cpp
 * @brief 文件预览分派与降级回归（todo F-DL-PREVIEW，用户令 2026-12-03）
 *
 * 钉住契约：
 * - 扩展名白名单分派（大小写不敏感；白名单外 = None）
 * - 图片：渲染入面板、超大图降采样到面板框、缺文件/坏图静默隐藏
 * - 文本：≤2MB 全量只读展示；超限截断 + 「文件过大仅显示前 N 行」尾注
 * - PDF：只出「打开」按钮（不内嵌渲染——用户拍板不引 QtPdf）
 * - 视频：坏文件抓帧超时 → 整件静默隐藏（不阻塞详情页）
 *
 * 与 download_page_test.cpp 同一 main（QApplication offscreen 回落）。
 */

#include "dialogs/file_preview.hpp"

#include <QApplication>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QEventLoop>
#include <QTemporaryDir>
#include <QThread>
#include <gtest/gtest.h>

#include <filesystem>
#include <system_error>

#ifdef _WIN32
#include <cstdio>
#endif

namespace falcon::desktop {
namespace {

class FilePreviewTest : public ::testing::Test {
protected:
    QString write_file(const QString& name, const QByteArray& content)
    {
        const QString path = dir_.path() + QLatin1Char('/') + name;
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::WriteOnly));
        file.write(content);
        return path;
    }

    QString write_image(const QString& name, const QSize& size)
    {
        QImage image(size, QImage::Format_RGB32);
        image.fill(0x2b7bd3);
        const QString path = dir_.path() + QLatin1Char('/') + name;
        EXPECT_TRUE(image.save(path, "PNG"));
        return path;
    }

    QTemporaryDir dir_;
};

// ---- 分派：扩展名白名单（大小写不敏感，白名单外 = None） ----

TEST_F(FilePreviewTest, ClassifiesByExtensionWhitelist)
{
    EXPECT_EQ(preview_kind_for_path("a.png"), PreviewKind::Image);
    EXPECT_EQ(preview_kind_for_path("a.JPG"), PreviewKind::Image);
    EXPECT_EQ(preview_kind_for_path("a.jpeg"), PreviewKind::Image);
    EXPECT_EQ(preview_kind_for_path("a.webp"), PreviewKind::Image);
    EXPECT_EQ(preview_kind_for_path("a.gif"), PreviewKind::Image);
    EXPECT_EQ(preview_kind_for_path("a.bmp"), PreviewKind::Image);

    EXPECT_EQ(preview_kind_for_path("notes.md"), PreviewKind::Text);
    EXPECT_EQ(preview_kind_for_path("data.JSON"), PreviewKind::Text);
    EXPECT_EQ(preview_kind_for_path("run.log"), PreviewKind::Text);
    EXPECT_EQ(preview_kind_for_path("table.csv"), PreviewKind::Text);
    EXPECT_EQ(preview_kind_for_path("readme.txt"), PreviewKind::Text);

    EXPECT_EQ(preview_kind_for_path("clip.mp4"), PreviewKind::Video);
    EXPECT_EQ(preview_kind_for_path("clip.MKV"), PreviewKind::Video);
    EXPECT_EQ(preview_kind_for_path("clip.webm"), PreviewKind::Video);

    EXPECT_EQ(preview_kind_for_path("doc.pdf"), PreviewKind::Pdf);

    // 白名单外：压缩包/种子/无后缀都不出预览区
    EXPECT_EQ(preview_kind_for_path("pack.zip"), PreviewKind::None);
    EXPECT_EQ(preview_kind_for_path("seed.torrent"), PreviewKind::None);
    EXPECT_EQ(preview_kind_for_path("noext"), PreviewKind::None);
}

// ---- 图片：渲染 + 缺文件静默隐藏 ----

TEST_F(FilePreviewTest, ImagePreviewRendersFrame)
{
    const QString path = write_image("shot.png", QSize(320, 180));
    FilePreviewWidget widget(path);
    ASSERT_TRUE(widget.has_preview());
    EXPECT_TRUE(widget.isVisibleTo(nullptr));

    auto* label = widget.findChild<QLabel*>();
    ASSERT_NE(label, nullptr);
    EXPECT_FALSE(label->pixmap().isNull());
}

TEST_F(FilePreviewTest, ImagePreviewDownsamplesHugeFrame)
{
    const QString path = write_image("huge.png", QSize(2400, 1600));
    FilePreviewWidget widget(path);
    ASSERT_TRUE(widget.has_preview());
    EXPECT_TRUE(widget.isVisibleTo(nullptr));

    auto* label = widget.findChild<QLabel*>();
    ASSERT_NE(label, nullptr);
    const QPixmap pixmap = label->pixmap();
    EXPECT_FALSE(pixmap.isNull());
    EXPECT_LE(pixmap.width(), 500);
    EXPECT_LE(pixmap.height(), 220);
}

TEST_F(FilePreviewTest, MissingOrBrokenFileStaysHidden)
{
    // 已知扩展名但文件不存在：kind 落 None，不出预览区
    FilePreviewWidget missing(dir_.path() + QLatin1String("/ghost.png"));
    EXPECT_FALSE(missing.has_preview());
    EXPECT_FALSE(missing.isVisibleTo(nullptr));

    // 扩展名骗人（内容不是图）：读失败静默隐藏
    const QString fake = write_file("fake.jpg", QByteArray("not an image"));
    FilePreviewWidget broken(fake);
    EXPECT_TRUE(broken.has_preview());
    EXPECT_FALSE(broken.isVisibleTo(nullptr));
}

// 符号链接目标解析成真实文件后可预览（canonical 路径安全校验）
TEST_F(FilePreviewTest, SymlinkedImageResolvesToCanonical)
{
    const QString real = write_image("real.png", QSize(64, 32));
    const QString link = dir_.path() + QLatin1String("/link.png");
#if defined(_WIN32)
    // Windows 建符号链接需要开发者模式/管理员权限；建不出来就跳过——
    // 这里要验的是「链接解析成 canonical」，不是建链能力本身
    std::error_code ec;
    std::filesystem::create_symlink(std::filesystem::path(real.toStdString()),
                                    std::filesystem::path(link.toStdString()),
                                    ec);
    if (ec) {
        GTEST_SKIP() << "cannot create symlink: " << ec.message();
    }
#else
    ASSERT_EQ(::symlink(real.toUtf8().constData(),
                        link.toUtf8().constData()), 0);
#endif

    FilePreviewWidget widget(link);
    EXPECT_TRUE(widget.has_preview());
    EXPECT_TRUE(widget.isVisibleTo(nullptr));
}

// ---- 文本：全量只读 / 超限截断尾注 ----

TEST_F(FilePreviewTest, TextPreviewShowsContentReadOnly)
{
    const QString path = write_file(
        "notes.json", QByteArray("hello falcon\n{\"a\": 1}\n"));
    FilePreviewWidget widget(path);
    ASSERT_TRUE(widget.has_preview());
    EXPECT_TRUE(widget.isVisibleTo(nullptr));

    auto* edit = widget.findChild<QPlainTextEdit*>();
    ASSERT_NE(edit, nullptr);
    EXPECT_TRUE(edit->isReadOnly());
    EXPECT_NE(edit->toPlainText().indexOf(QStringLiteral("hello falcon")), -1);
}

TEST_F(FilePreviewTest, TextPreviewTruncatesOversizeWithNote)
{
    // ~2.4MB（> 2MB 阈值）：只显示前 1000 行 + 尾注
    QByteArray big;
    const QByteArray line = QByteArray(119, 'x') + QByteArrayLiteral("\n");
    for (int i = 0; i < 20000; ++i) {
        big += line;
    }
    ASSERT_GT(big.size(), 2 * 1024 * 1024);
    const QString path = write_file("huge.log", big);

    FilePreviewWidget widget(path);
    ASSERT_TRUE(widget.has_preview());

    auto* edit = widget.findChild<QPlainTextEdit*>();
    ASSERT_NE(edit, nullptr);
    const QString shown = edit->toPlainText();
    EXPECT_NE(shown.indexOf(QStringLiteral("文件过大仅显示前")), -1);
    // 截断读入受行数（1000）与字节（512KB）双上限约束
    const int displayed_lines = shown.count(QLatin1Char('\n'));
    EXPECT_GT(displayed_lines, 0);
    EXPECT_LE(displayed_lines, 1001);
}

// ---- PDF：只出「打开」按钮（不内嵌渲染；不点击避免真拉起外部程序） ----

TEST_F(FilePreviewTest, PdfPreviewShowsOpenButtonOnly)
{
    const QString path = write_file("doc.pdf", QByteArray("%PDF-1.4\n"));
    FilePreviewWidget widget(path);
    ASSERT_TRUE(widget.has_preview());
    EXPECT_TRUE(widget.isVisibleTo(nullptr));

    bool found_open = false;
    const auto buttons = widget.findChildren<QPushButton*>();
    for (const auto* button : buttons) {
        if (button->text() == QStringLiteral("打开")) {
            found_open = true;
        }
    }
    EXPECT_TRUE(found_open);
    EXPECT_TRUE(widget.findChild<QLabel*>() != nullptr); // 说明文案在位
}

// ---- 视频：坏文件抓帧失败 → 静默降级（不弹错、不阻塞） ----

TEST_F(FilePreviewTest, VideoPreviewDegradesSilentlyOnGarbage)
{
    const QString path = write_file(
        "clip.mp4", QByteArray(4096, '\x7f')); // 非法流，解码必失败
    FilePreviewWidget widget(path);
    ASSERT_TRUE(widget.has_preview());
    widget.set_video_grab_timeout_ms(100);

    // 跑事件循环越过抓帧时限（错误回调或超时都会收口成隐藏）
    for (int i = 0; i < 60 && widget.isVisibleTo(nullptr); ++i) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
    QApplication::processEvents(QEventLoop::AllEvents, 50);
    EXPECT_FALSE(widget.isVisibleTo(nullptr));
}

} // namespace
} // namespace falcon::desktop
