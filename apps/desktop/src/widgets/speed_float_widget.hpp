/**
 * @file speed_float_widget.hpp
 * @brief 同一置顶窗口中的迷你速度胶囊和独立详情卡片。
 * 拖动后由主窗口保存位置。任务操作保留在两个形态共用的右键菜单。
 */

#pragma once

#include <QPoint>
#include <QVector>
#include <QWidget>

#include "utils/theme_manager.hpp"
#include "utils/theme_tokens.hpp"

class QFrame;
class QLabel;
class QProgressBar;
class QPushButton;
class QToolButton;
class QVBoxLayout;

namespace falcon::desktop {

class SpeedFloatDockPill;

class SpeedFloatWidget : public QWidget
{
    Q_OBJECT

public:
    /// 尺寸档位(设置页"大小"下拉,序号即枚举值;Small = 默认紧凑档)
    enum class SizePreset { Small = 0, Medium = 1, Large = 2 };

    /// 一次统计快照(MainWindow 从 GlobalStats + 任务快照装配)
    struct Stats {
        std::uint64_t download_speed = 0;   // 字节/秒
        std::uint64_t upload_speed = 0;
        int active_tasks = 0;               // 活跃任务数
        double overall_progress = -1.0;     // 0..1;<0 = 无活跃任务/未知
    };

    /// 当前预览任务(B21:第一条 Downloading,否则第一条 Paused;
    /// 宿主在任务快照回调里装配,无活跃/暂停任务时 has_task=false)
    struct TaskPreview {
        bool has_task = false;
        std::uint64_t task_id = 0;
        bool running = false;               // true=下载中(钮/菜单=暂停)
        QString url;                        // 复制链接用
        QString file_name;                  // 标题行(自动省略)
        QString directory;                  // 输出目录(打开所在目录用)
        double progress = 0.0;              // 0..1
    };

    /// 悬停任务明细中的一条下载任务（ui-next：胶囊下方弹出每个下载中
    /// 任务的进度与速度；宿主在任务快照回调装配，最多展示前 5 条）
    struct TaskDetail {
        QString file_name;
        double progress = 0.0;              // 0..1
        std::uint64_t speed = 0;            // 字节/秒
    };

    explicit SpeedFloatWidget(QWidget* parent = nullptr);
    ~SpeedFloatWidget() override;

    /// 主题切换时刷新配色(tokens_for 全量取自当前主题)
    void apply_theme(ThemeType theme);

    /// 家族切换时刷新配色(tokens_for 按家族色板取值,与 apply_theme 对称)
    void apply_family(ThemeFamily family);
    /// Dock side (0 = undocked, 1 = left screen edge, 2 = right screen edge)
    int dock_side() const { return dock_side_; }
    /// The 18x56 self-painted dock pill widget (or nullptr before init)
    QWidget* dock_pill_widget() const;
    /// Public wrapper to evaluate edge dock immediately (also used by tests)
    void refresh_edge_dock() { update_dock_state(); }

    /// 喂入新统计(数据由 MainWindow 在 stats 快照回调装配)
    void update_stats(const Stats& stats);

    /// 喂入当前预览任务(MainWindow 在任务快照回调装配)
    void update_task_preview(const TaskPreview& preview);

    void set_show_active_tasks(bool show);
    void set_show_total_progress(bool show);
    void set_size_preset(SizePreset preset);
    /// 30..100(%);经 setWindowOpacity 生效
    void set_opacity_percent(int percent);
    /// 鼠标穿透:开启后悬浮窗对点击完全透明(经设置页开关关闭)
    void set_click_through(bool enable);
    /// true=水位六边形（点击展开速度条），false=详情卡片
    void setCompact(bool compact);

    /// ui-next：悬停任务明细（鼠标悬停弹出每个下载任务的进度与速度）
    void set_hover_detail_enabled(bool enable);
    /// ui-next：贴边自动收起（拖到屏幕边缘收缩为窄条胶囊，悬停展开）
    void set_edge_dock_enabled(bool enable);
    /// 喂入悬停明细的任务列表（与 update_task_preview 同一回调装配）
    void update_task_list(const QVector<TaskDetail>& tasks);

    bool is_compact() const { return compact_; }
    bool shows_active_tasks() const { return show_active_tasks_; }
    bool shows_total_progress() const { return show_total_progress_; }
    SizePreset size_preset() const { return size_preset_; }
    int opacity_percent() const { return opacity_percent_; }
    bool click_through() const { return click_through_; }
    bool hover_detail_enabled() const { return hover_detail_enabled_; }
    bool edge_dock_enabled() const { return edge_dock_enabled_; }

    /// 速度文本(与 StatusBar::format_speed 同风格 "1.5 MB/s")
    static QString format_speed(std::uint64_t bytes_per_second);

signals:
    /// 一次拖动结束(位置持久化由宿主负责)
    void position_changed(const QPoint& pos);

    /// 右键菜单请求切换任务运行态:pause=true 请求暂停,false 请求继续
    void pause_resume_requested(std::uint64_t task_id, bool pause);

    /// 右键菜单「关闭浮窗」(宿主负责隐藏 + 持久化关闭状态)
    void close_requested();
    void compact_changed(bool compact);

    /// 詳情卡片底部点击请求显示主窗口
    void open_main_requested();

protected:
    void contextMenuEvent(QContextMenuEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void setup_ui();
    void refresh_display();
    void keep_on_screen();
    void start_drag(const QPoint& global);
    void update_drag(const QPoint& global);
    bool finish_drag();
    void restyle();
    void sync_layout_size();
    /// 贴边收起：按当前位置判定/应用停靠（0=不贴边 1=左 2=右）
    void update_dock_state(bool after_drag = false);
    /// 从贴边窄条展开为完整胶囊（悬停/拖动开始时；side 保持传入值）
    void expand_from_dock();
    void update_dock_pill_content();
    /// 悬停任务明细弹层
    void show_hover_detail();
    void hide_hover_detail();
    void restyle_hover_popup();

    ThemeType theme_ = ThemeType::Dark;
    ThemeFamily family_ = ThemeFamily::Warm;
    Stats stats_;
    TaskPreview preview_;

    QToolButton* compact_button_ = nullptr;
    QFrame* card_ = nullptr;
    QLabel* activity_dot_ = nullptr;
    QLabel* download_label_ = nullptr;
    QLabel* upload_label_ = nullptr;
    QProgressBar* progress_bar_ = nullptr;
    QPushButton* open_main_button_ = nullptr;

    bool show_active_tasks_ = true;
    bool show_total_progress_ = true;
    SizePreset size_preset_ = SizePreset::Small;   // B21①: 默认紧凑档
    int opacity_percent_ = 90;
    bool click_through_ = false;
    bool compact_ = true;    // 原型默认态：迷你速度胶囊
    // ui-next：悬停任务明细 / 贴边自动收起（默认开，设置页可关）
    bool hover_detail_enabled_ = true;
    bool edge_dock_enabled_ = true;
    bool wait_for_dock_leave_ = false;
    int dock_side_ = 0;      // 0 = undocked, 1 = left edge, 2 = right edge
    SpeedFloatDockPill* dock_pill_ = nullptr;
    bool pre_dock_compact_ = true;
    QRect pre_dock_geometry_;
    bool has_pre_dock_geometry_ = false;
    QWidget* hover_popup_ = nullptr;
    QVBoxLayout* hover_rows_ = nullptr;
    QVector<TaskDetail> task_list_;
    ThemeTokens tokens_;
    bool pressed_ = false;
    bool dragging_ = false;
    QPoint press_global_;
    QPoint compact_position_;
    bool restore_compact_position_ = false;
    QPoint drag_offset_;
};

} // namespace falcon::desktop
