/**
 * @file my_library_page.hpp
 * @brief 我的资源（内置资源管理器）：已完成任务按类型自动分类
 *
 * 对应 ui-next 屏6「我的资源」：片库 / 软件库 / 音乐 / 资料 / 图片
 * 类目标签筛选 + 搜索；片库/音乐行带「播放」按钮（复用设置页「播放」组
 * 的播放器选择），星标写入 favorites/paths 与「我的收藏」同源。
 * Unrelated to LibraryPage (social public catalog): this file view reads completed
 * records while the cinema library uses its own independent index.
 *
 * @author Falcon Team
 * @date 2026-12-23
 */

#pragma once

#include <QWidget>

#include <rpc/rpc_snapshots.hpp>

#include <QButtonGroup>
#include <QHash>

#include <vector>

class QLineEdit;
class QCheckBox;
class QLabel;
class QScrollArea;
class QVBoxLayout;
class QStackedLayout;

namespace falcon::desktop::media { class Catalog; }

namespace falcon::desktop::proto {

class CinemaPage;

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
    explicit MyLibraryPage(QWidget* parent = nullptr, const QString& storage = {});

    void set_local_downloads(bool enabled);
    void show_media_settings();
    /// Switch to the embedded cinema poster wall (route "cinema").
    void show_cinema();
    /// Toggle a resource source ("local", "cinema", "cloud", "devices").
    void set_source_enabled(const QString& source, bool enabled);
    bool source_enabled(const QString& source) const;
    QStringList mpv_arguments(const QString& path);

    /// 全量任务快照（GUI 线程；内部筛 Completed 并重建列表）
    void update_tasks(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);

signals:
    /// 点击「播放」：由 MainWindow 按设置页「播放」组解析播放器并拉起
    void play_requested(const QString& path);
    /// "接入" button in the resource source card requests navigation to a route.
    void source_connect_requested(const QString& route);

private:
    void changeEvent(QEvent* event) override;
    void refresh_empty_icon();
    void rebuild();
    /// Refresh per-category counts from the unfiltered completed set (UIP-076)
    void update_category_counts();
    QWidget* make_row(const falcon::daemon::rpc::TaskSnapshot& task,
                      const std::vector<std::string>& all_paths, const QStringList& favorites);
    bool matches(const QString& path, const QString& term) const;

    media::Catalog* catalog_ = nullptr;
    QStackedLayout* views_ = nullptr;
    CinemaPage* cinema_ = nullptr;
    bool local_downloads_ = true;

    std::vector<falcon::daemon::rpc::TaskSnapshot> completed_;
    QButtonGroup* tabs_ = nullptr;
    QCheckBox* local_nfo_ = nullptr;
    QLineEdit* query_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    QWidget* empty_ = nullptr;
    QLabel* empty_icon_ = nullptr;
    QLabel* empty_title_ = nullptr;
    QLabel* empty_body_ = nullptr;
    QVBoxLayout* list_ = nullptr;
    QHash<QString, QCheckBox*> source_toggles_;
    int category_ = 0;
};

} // namespace falcon::desktop::proto
