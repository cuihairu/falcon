/**
 * @file file_preview.hpp
 * @brief 已完成任务详情面板的文件预览（todo F-DL-PREVIEW，用户令 2026-12-03）
 *
 * 四类只读预览（按扩展名白名单分派）：
 *   - 图片（png/jpg/jpeg/webp/gif/bmp）：QImageReader 读盘缩略，解码侧
 *     降采样到面板尺寸（gif 动图取首帧——reader 不开循环）
 *   - 文本/代码（txt/md/json/log/csv，>2MB 截断前 N 行 + 尾注）
 *   - 视频（mp4/mkv/webm）：QMediaPlayer+QVideoSink 抓首帧缩略；不内嵌
 *     播放器——双击用系统默认程序打开
 *   - PDF：不渲染（2026-12-03 用户拍板不引 QtPdf/LGPL 审计负担）——只给
 *     「打开」按钮走系统默认程序
 *
 * 安全与降级：全程只读（零写盘）；路径经存在性/常规文件校验并取
 * canonicalFilePath；预览失败（文件缺失/不可读/解码失败/抓帧超时）
 * 整体隐藏自身，绝不阻塞详情页。
 */

#pragma once

#include <QWidget>

// Qt 前向声明必须在全局作用域（放 falcon::desktop 内会声明出同名的
// 本命名空间类型，cpp 里 new QMediaPlayer 命中的是真类型=类型不匹配）
QT_BEGIN_NAMESPACE
class QTimer;
class QMediaPlayer;
class QVideoSink;
QT_END_NAMESPACE

namespace falcon::desktop {

/// 按扩展名分派的预览类别（大小写不敏感；白名单外 = None 不出预览区）
enum class PreviewKind {
    None,
    Image,
    Text,
    Video,
    Pdf,
};

/// 纯分派（不碰盘，只看扩展名）——UI 与测试共用
PreviewKind preview_kind_for_path(const QString& path);

/**
 * @brief 单文件只读预览区
 *
 * 构造即按类别装配：图片/文本/PDF 同步成形，视频异步抓首帧（帧到达
 * 前与超时后整件保持隐藏——静默降级）。kind()=None 或构造路径不存在时
 * has_preview() 为 false，调用方不加进布局。
 */
class FilePreviewWidget : public QWidget
{
    Q_OBJECT

public:
    explicit FilePreviewWidget(const QString& file_path,
                               QWidget* parent = nullptr);

    PreviewKind kind() const { return kind_; }
    /// 类别适用且文件通过安全校验（视频为「抓帧尚未放弃」）
    bool has_preview() const { return kind_ != PreviewKind::None; }

    /// 测试注入口：视频抓帧放弃时限（缺省 4000ms）
    void set_video_grab_timeout_ms(int ms) { video_timeout_ms_ = ms; }

protected:
    /// 图片/视频/PDF：双击用系统默认程序打开（视频不内嵌播放器的复用入口）
    void mouseDoubleClickEvent(QMouseEvent* event) override;

private:
    void show_image_preview(const QString& canonical);
    void show_text_preview(const QString& canonical);
    void show_pdf_preview();
    void start_video_grab(const QString& canonical);
    /// 静默降级：隐藏自身并停掉播放器（详情页零阻塞）
    void hide_preview();
    /// 系统默认程序打开（QDesktopServices，只读语义）
    void open_externally();

    PreviewKind kind_ = PreviewKind::None;
    QString canonical_;
    int video_timeout_ms_ = 4000;
    bool got_video_frame_ = false;
    QMediaPlayer* video_player_ = nullptr;
    QVideoSink* video_sink_ = nullptr;
    QTimer* video_grab_timer_ = nullptr;
};

} // namespace falcon::desktop
