/**
 * @file file_preview.cpp
 * @brief FilePreviewWidget 实现（todo F-DL-PREVIEW，用户令 2026-12-03）
 */

#include "file_preview.hpp"

#include <QDesktopServices>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QVideoFrame>
#include <QVideoSink>

#include <QMediaPlayer>

namespace falcon::desktop {

namespace {

/// 预览面板内容框（详情窗 560 宽 - 边距，高度留信息格呼吸感）
constexpr int kPreviewBoxWidth = 500;
constexpr int kPreviewBoxHeight = 220;
/// 文本全量展示阈值（超出即截断前 N 行 + 尾注）
constexpr qint64 kTextMaxBytes = 2 * 1024 * 1024;
/// 截断模式读入字节上限（防病态超长单行撑爆内存）
constexpr qint64 kTextReadCapBytes = 512 * 1024;
constexpr int kTextPreviewLines = 1000;
/// 视频首帧抓取放弃时限（抓不到 = 静默降级不阻塞详情页）
constexpr int kDefaultVideoGrabTimeoutMs = 4000;

bool suffix_in(const QString& path, std::initializer_list<const char*> suffixes)
{
    const QString suffix = QFileInfo(path).suffix();
    for (const char* expected : suffixes) {
        if (suffix.compare(QLatin1String(expected), Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

/// 预览内容缩略到面板框内（保持纵横比；仅放大上限不放大小图）
QImage fit_into_box(const QImage& image, const QSize& box)
{
    if (image.width() <= box.width() && image.height() <= box.height()) {
        return image;
    }
    return image.scaled(box, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

} // namespace

PreviewKind preview_kind_for_path(const QString& path)
{
    if (suffix_in(path, {"png", "jpg", "jpeg", "webp", "gif", "bmp"})) {
        return PreviewKind::Image;
    }
    if (suffix_in(path, {"txt", "md", "json", "log", "csv"})) {
        return PreviewKind::Text;
    }
    if (suffix_in(path, {"mp4", "mkv", "webm"})) {
        return PreviewKind::Video;
    }
    if (suffix_in(path, {"pdf"})) {
        return PreviewKind::Pdf;
    }
    return PreviewKind::None;
}

FilePreviewWidget::FilePreviewWidget(const QString& file_path, QWidget* parent)
    : QWidget(parent)
{
    setVisible(false); // 失败/未成形时保持隐藏（降级语义的缺省态）

    kind_ = preview_kind_for_path(file_path);
    if (kind_ == PreviewKind::None) {
        return;
    }

    // 安全面：只读预览的前提——目标存在且是常规文件，取 canonical 路径
    // （符号链接在此解析成真实目标；解析失败=不可预览）
    const QFileInfo info(file_path);
    if (!info.exists() || !info.isFile()) {
        kind_ = PreviewKind::None;
        return;
    }
    canonical_ = info.canonicalFilePath();
    if (canonical_.isEmpty()) {
        kind_ = PreviewKind::None;
        return;
    }

    switch (kind_) {
        case PreviewKind::Image:
            show_image_preview(canonical_);
            break;
        case PreviewKind::Text:
            show_text_preview(canonical_);
            break;
        case PreviewKind::Video:
            start_video_grab(canonical_);
            break;
        case PreviewKind::Pdf:
            show_pdf_preview();
            break;
        case PreviewKind::None:
            break;
    }
}

void FilePreviewWidget::show_image_preview(const QString& canonical)
{
    const QSize box(kPreviewBoxWidth, kPreviewBoxHeight);
    QImageReader reader(canonical);
    const QSize natural = reader.size();
    if (natural.isValid()) {
        // 解码侧降采样：超大图不整幅读入内存（gif 取首帧=不开循环读取）
        reader.setScaledSize(natural.scaled(box, Qt::KeepAspectRatio));
    }
    QImage image = reader.read();
    if (image.isNull() && natural.isValid()) {
        // 个别格式不支持解码侧缩放：回退整幅读后内存缩放
        reader.setScaledSize(QSize());
        image = reader.read();
    }
    if (image.isNull()) {
        hide_preview();
        return;
    }
    image = fit_into_box(image, box);

    auto* box_layout = new QVBoxLayout(this);
    box_layout->setContentsMargins(0, 0, 0, 0);

    auto* label = new QLabel(this);
    label->setPixmap(QPixmap::fromImage(image));
    label->setAlignment(Qt::AlignCenter);
    label->setCursor(Qt::PointingHandCursor);
    label->setToolTip(tr("双击用系统默认程序打开"));
    box_layout->addWidget(label);

    setVisible(true);
}

void FilePreviewWidget::show_text_preview(const QString& canonical)
{
    QFile file(canonical);
    if (!file.open(QIODevice::ReadOnly)) {
        hide_preview();
        return;
    }

    QString text;
    if (file.size() > kTextMaxBytes) {
        // 超限截断：行数与字节双上限读入 + 尾注（验收文案）
        qint64 read_bytes = 0;
        int lines = 0;
        while (!file.atEnd() && lines < kTextPreviewLines
               && read_bytes < kTextReadCapBytes) {
            const QByteArray raw = file.readLine();
            text += QString::fromUtf8(raw);
            read_bytes += raw.size();
            ++lines;
        }
        if (!file.atEnd() || lines >= kTextPreviewLines) {
            text += QLatin1Char('\n')
                    + tr("文件过大仅显示前 %1 行").arg(lines);
        }
    } else {
        text = QString::fromUtf8(file.readAll());
    }

    auto* box_layout = new QVBoxLayout(this);
    box_layout->setContentsMargins(0, 0, 0, 0);

    auto* edit = new QPlainTextEdit(this);
    edit->setObjectName("previewText");
    edit->setPlainText(text);
    edit->setReadOnly(true); // 只读：预览绝不写回源文件
    edit->setMaximumHeight(kPreviewBoxHeight + 24);
    QFont fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    fixed.setPointSize(qMax(9, fixed.pointSize()));
    edit->setFont(fixed);
    box_layout->addWidget(edit);

    setVisible(true);
}

void FilePreviewWidget::show_pdf_preview()
{
    // 2026-12-03 用户拍板：不引 QtPdf（LGPL 审计负担），PDF 只给「打开」
    auto* row_layout = new QHBoxLayout(this);
    row_layout->setContentsMargins(0, 0, 0, 0);

    auto* label = new QLabel(tr("PDF 文件——用系统默认程序打开"), this);
    label->setObjectName("cardInfoLabel");
    auto* open = new QPushButton(tr("打开"), this);
    open->setObjectName("primaryButton");
    connect(open, &QPushButton::clicked, this,
            [this]() { open_externally(); });

    row_layout->addStretch();
    row_layout->addWidget(label);
    row_layout->addWidget(open);
    row_layout->addStretch();

    setVisible(true);
}

void FilePreviewWidget::start_video_grab(const QString& canonical)
{
    new QVBoxLayout(this); // 帧到达时往里填缩略标签

    video_player_ = new QMediaPlayer(this);
    video_sink_ = new QVideoSink(this);
    video_player_->setVideoSink(video_sink_);

    connect(video_sink_, &QVideoSink::videoFrameChanged, this,
            [this](const QVideoFrame& frame) {
                if (got_video_frame_) {
                    return;
                }
                const QImage image = frame.toImage();
                if (image.isNull()) {
                    return;
                }
                got_video_frame_ = true;
                video_grab_timer_->stop();
                video_player_->stop();

                const QImage scaled = fit_into_box(
                    image, QSize(kPreviewBoxWidth, kPreviewBoxHeight));
                auto* label = new QLabel(this);
                label->setPixmap(QPixmap::fromImage(scaled));
                label->setAlignment(Qt::AlignCenter);
                label->setCursor(Qt::PointingHandCursor);
                label->setToolTip(tr("双击用系统默认播放器打开"));
                if (layout()) {
                    layout()->addWidget(label);
                }
                setVisible(true);
            });
    // 解码失败（坏文件/缺后端）：静默降级不弹错
    connect(video_player_, &QMediaPlayer::errorOccurred, this,
            [this](QMediaPlayer::Error, const QString&) { hide_preview(); });

    video_grab_timer_ = new QTimer(this);
    video_grab_timer_->setSingleShot(true);
    connect(video_grab_timer_, &QTimer::timeout, this, [this]() {
        if (!got_video_frame_) {
            hide_preview(); // 抓不到首帧：静默降级
        }
    });

    video_grab_timer_->start(video_timeout_ms_);
    video_player_->setSource(QUrl::fromLocalFile(canonical));
    video_player_->play();
}

void FilePreviewWidget::hide_preview()
{
    if (video_grab_timer_) {
        video_grab_timer_->stop();
    }
    if (video_player_) {
        video_player_->stop();
    }
    setVisible(false);
}

void FilePreviewWidget::open_externally()
{
    if (!canonical_.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(canonical_));
    }
}

void FilePreviewWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    // 视频（不内嵌播放器）/图片：双击系统默认程序；PDF 按钮同路
    if (event->button() == Qt::LeftButton
        && (kind_ == PreviewKind::Video || kind_ == PreviewKind::Image
            || kind_ == PreviewKind::Pdf)) {
        open_externally();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

} // namespace falcon::desktop
