/**
 * @file my_library_page.hpp
 * @brief 我的资源（内置资源管理器）：已完成任务按类型自动分类
 *
 * 对应 ui-next 屏6「我的资源」：片库 / 软件库 / 音乐 / 资料 / 图片
 * 类目标签筛选 + 搜索；片库/音乐行带「播放」按钮（复用设置页「播放」组
 * 的播放器选择），星标写入 favorites/paths 与「我的收藏」同源。
 * 与 LibraryPage（社交公开目录）无关——本页只读下载引擎的完成记录。
 *
 * @author Falcon Team
 * @date 2026-12-23
 */

#pragma once

#include <QWidget>

#include <rpc/rpc_snapshots.hpp>

#include <QButtonGroup>

#include <vector>

class QLineEdit;
class QLabel;
class QScrollArea;
class QVBoxLayout;

namespace falcon::desktop::proto {

/// 资源分类（与 ui-next 类目标签一致；索引即筛选 id）
enum class LibraryCategory {
    All = 0, Video, Software, Music, Docs, Image, Archive, DiskImage
};

/// 按扩展名归类（兼容多段扩展名；参数可为后缀或完整文件名）
LibraryCategory library_category_of(const QString& suffix);
/// 按完整文件路径归类（含多段扩展名，如 .tar.gz / .zip.001 / .iso）
LibraryCategory library_category_for_path(const QString& path);
QString library_category_name(LibraryCategory category);

class MyLibraryPage final : public QWidget
{
    Q_OBJECT
public:
    explicit MyLibraryPage(QWidget* parent = nullptr);

    /// 全量任务快照（GUI 线程；内部筛 Completed 并重建列表）
    void update_tasks(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);

signals:
    /// 点击「播放」：由 MainWindow 按设置页「播放」组解析播放器并拉起
    void play_requested(const QString& path);

private:
    void changeEvent(QEvent* event) override;
    void refresh_empty_icon();
    void rebuild();
    /// Refresh per-category counts from the unfiltered completed set (UIP-076)
    void update_category_counts();
    QWidget* make_row(const falcon::daemon::rpc::TaskSnapshot& task);

    std::vector<falcon::daemon::rpc::TaskSnapshot> completed_;
    QButtonGroup* tabs_ = nullptr;
    QLineEdit* query_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    QWidget* empty_ = nullptr;
    QLabel* empty_icon_ = nullptr;
    QLabel* empty_title_ = nullptr;
    QLabel* empty_body_ = nullptr;
    QVBoxLayout* list_ = nullptr;
    int category_ = 0;
};

} // namespace falcon::desktop::proto
