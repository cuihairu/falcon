#include "sandbox_previews.hpp"

#include "dialogs/file_preview.hpp"
#include "utils/theme_manager.hpp"
#include "widgets/speed_float_widget.hpp"

#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QProcess>
#include <QStandardPaths>
#include <QThread>
#include <QToolButton>
#include <cstdio>
#include <cstdint>

namespace falcon::desktop::sandbox {

int capture_speed_float(QApplication& app, const QString& out_dir)
{
    // 悬浮速度窗走查:B21/B22 重构后的紧凑横条。布局无动画,帧推进
    // 只为让布局/省略号稳定;mid/fast 档喂任务预览(长文件名触发
    // 省略 + 暂停/继续钮 + 进度行),idle 档验证无任务占位形态。
    struct SpeedCase {
        const char* tag;
        std::uint64_t speed;
        int tasks;
        bool with_task;
        double progress;
    };
    const SpeedCase speed_cases[] = {
        {"idle", 0, 0, false, 0.0},
        {"mid", 2ULL * 1024 * 1024, 3, true, 0.42},
        {"fast", 15ULL * 1024 * 1024, 5, true, 0.87},
    };
    const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
    const auto pump = [&app](int frames) {
        for (int i = 0; i < frames; ++i) {
            app.processEvents();
            QThread::msleep(16);
        }
    };
    for (const ThemeType theme_type : themes) {
        SpeedFloatWidget float_widget;
        float_widget.apply_theme(theme_type);
        float_widget.set_show_active_tasks(true);
        float_widget.set_show_total_progress(true);
        float_widget.move(40, 40);
        float_widget.show();
        pump(6);
        for (const auto& speed_case : speed_cases) {
            SpeedFloatWidget::Stats st;
            st.download_speed = speed_case.speed;
            st.active_tasks = speed_case.tasks;
            st.overall_progress =
                speed_case.speed > 0 ? speed_case.progress : -1.0;
            float_widget.update_stats(st);
            if (speed_case.with_task) {
                SpeedFloatWidget::TaskPreview tp;
                tp.has_task = true;
                tp.task_id = 1;
                tp.running = speed_case.speed > 0;
                tp.url = QStringLiteral("https://example.com/falcon/"
                                        "speed-float-preview.bin");
                tp.file_name = QStringLiteral(
                    "speed_float_preview_very_long_file_name.bin");
                tp.directory = QStringLiteral("/tmp");
                tp.progress = speed_case.progress;
                float_widget.update_task_preview(tp);
            } else {
                float_widget.update_task_preview({});
            }
            pump(8);
            const QString prefix = out_dir + "/"
                + (theme_type == ThemeType::Light ? "light" : "dark")
                + "_" + speed_case.tag + ".png";
            float_widget.grab().save(prefix);
            std::printf("saved %s\n", qPrintable(prefix));
            // 同档再抓展开态（速度条可见），供 ui-next 原型对齐走查
            if (auto* capsule = float_widget.findChild<QToolButton*>(
                    QStringLiteral("floatCompactButton"))) {
                capsule->setChecked(true);
                pump(8);
                const QString exp = out_dir + "/"
                    + (theme_type == ThemeType::Light ? "light" : "dark")
                    + "_" + speed_case.tag + "_expanded.png";
                float_widget.grab().save(exp);
                std::printf("saved %s\n", qPrintable(exp));
                capsule->setChecked(false);
                pump(4);
            }
        }
    }
    return 0;
}

int capture_file_preview(QApplication& app, const QString& out_dir)
{
    // FilePreviewWidget 离屏走查(todo CI-UI-SANDBOX-001):沙盒与
    // 桌面主程序共用同一 SOURCES,file_preview.cpp 需要 Qt6::Multimedia
    // ——本模式跑通即证明沙盒构建面真覆盖该依赖。图片/文本/PDF 同步
    // 成形即截;视频抓帧异步(offscreen 下 QMediaPlayer 走 FFmpeg
    // 解码后端,不依赖显示服务),按 isVisible 轮询到首帧或超时自隐;
    // 样例当场生成在输出目录(工具自有目录,预览只读语义零额外写盘)
    const QString image_path = out_dir + "/preview_image.png";
    QImage image(320, 200, QImage::Format_RGB32);
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            image.setPixel(x, y, qRgb(x % 256, y % 256, 0x40));
        }
    }
    image.save(image_path, "PNG");

    const QString text_path = out_dir + "/preview_text.txt";
    {
        QFile text_file(text_path);
        text_file.open(QIODevice::WriteOnly | QIODevice::Text);
        for (int i = 1; i <= 24; ++i) {
            text_file.write(
                QStringLiteral("line %1: falcon preview sample 双语样例\n")
                    .arg(i, 2, 10, QLatin1Char('0'))
                    .toUtf8());
        }
    }

    // PDF:不渲染(用户拍板不引 QtPdf)——最小合法头即够分派与出「打开」
    const QString pdf_path = out_dir + "/preview_doc.pdf";
    {
        QFile pdf_file(pdf_path);
        pdf_file.open(QIODevice::WriteOnly);
        pdf_file.write("%PDF-1.4\n"
                        "1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n"
                        "trailer<</Root 1 0 R>>\n%%EOF\n");
    }

    // 视频样例(可选):PATH 上有 ffmpeg 才生成;缺 ffmpeg 用不存在的
    // 路径构造,截「静默降级 = 整件隐藏」形态(不伪造帧)
    const QString video_path = out_dir + "/preview_clip.mp4";
    const QString ffmpeg = QStandardPaths::findExecutable("ffmpeg");
    if (!ffmpeg.isEmpty()) {
        QProcess proc;
        proc.start(ffmpeg,
                   {"-y", "-hide_banner", "-loglevel", "error", "-f",
                    "lavfi", "-i",
                    "testsrc2=duration=1:size=320x240:rate=10",
                    "-pix_fmt", "yuv420p", "-c:v", "libx264", video_path});
        if (!proc.waitForFinished(30000)
            || !QFileInfo::exists(video_path)) {
            std::printf("ffmpeg failed; video case degrades to "
                        "missing-file shape\n");
        }
    } else {
        std::printf("no ffmpeg on PATH; video case degrades to "
                    "missing-file shape\n");
    }

    const QList<QPair<QString, QString>> preview_cases = {
        {image_path, "image"},
        {text_path, "text"},
        {pdf_path, "pdf"},
        {video_path, "video"},
    };

    ThemeManager theme;
    const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
    for (const ThemeType theme_type : themes) {
        theme.set_theme(theme_type);
        const QString theme_tag =
            theme_type == ThemeType::Light ? "light" : "dark";
        for (const auto& preview_case : preview_cases) {
            FilePreviewWidget preview(preview_case.first);
            for (int i = 0; i < 8; ++i) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
            }
            if (preview_case.second == "video") {
                // 首帧是异步的:轮询到整件可见(或超时后自隐)再截
                for (int i = 0; i < 120 && !preview.isVisible(); ++i) {
                    app.processEvents();
                    QThread::msleep(30);
                }
            }
            const QString shot = out_dir + "/" + theme_tag + "_preview_"
                + preview_case.second + ".png";
            if (!preview.grab().save(shot)) {
                std::fprintf(stderr, "failed to save %s\n",
                             qPrintable(shot));
                continue;
            }
            std::printf("saved %s (visible=%d kind=%d)\n",
                        qPrintable(shot),
                        preview.isVisible() ? 1 : 0,
                        static_cast<int>(preview.kind()));
        }
    }
    return 0;
}

} // namespace falcon::desktop::sandbox
