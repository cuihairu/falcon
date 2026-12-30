/**
 * @file download_page.hpp
 * @brief 下载管理页面（迅雷风格）
 * @author Falcon Team
 * @date 2026-04-15
 */

#pragma once

#include <QWidget>
#include <QTableWidget>
#include <QPushButton>
#include <QLineEdit>
#include <QButtonGroup>
#include <QSet>
#include <QLabel>
#include <QTimer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QStackedWidget>
#include <QFrame>
#include <QMenu>
#include <QAction>

#include <rpc/rpc_snapshots.hpp>
#include "services/device_transfer_types.hpp"
#include "services/download_queue_policy.hpp"

#include <functional>
#include <vector>

namespace falcon::desktop {

class TaskTableWidget;

/**
 * @brief 当前视图模式
 */
enum class DownloadViewMode {
    Downloading,   // 下载中
    Completed,     // 已完成
    Sharing        // 分享中（正在做种或向 peer 上传）
};

/**
 * @brief 任务显示样式
 */
enum class TaskDisplayStyle {
    Table,         // 表格视图
    Grid           // 网格/卡片视图
};

/// 下载中行内连接来源（ui-next srcInfo：N 连接 · Tracker X / Peer Y / DHT Z）；
/// 全部计数未知时返回空串。表格速度副行与卡片 meta 行共用（download_page.cpp）
QString conn_info_text(const falcon::daemon::rpc::TaskSnapshot& snap);

/**
 * @brief 下载管理页面（迅雷风格）
 *
 * 只消费 TaskSnapshot（DownloadService 每 500ms 推送），不直接持有引擎
 * 或任务对象；暂停/继续等操作经信号交由 MainWindow 转发到下载服务。
 *
 * 布局：
 * - 顶部：状态标题 + 操作按钮 + 新建按钮
 * - 中间：任务列表表格
 * - 底部：推广区域（预留）
 */
class DownloadPage : public QWidget
{
    Q_OBJECT

public:
    explicit DownloadPage(QWidget* parent = nullptr);
    ~DownloadPage() override;

    /// UI-UX-001 list density toggle (comfortable / compact for narrow windows).
    void set_row_density(queue_policy::Density density);
    [[nodiscard]] queue_policy::Density row_density() const noexcept {
        return row_density_;
    }

    /// 全量替换任务快照并刷新显示（DownloadService 每个轮询周期调用）
    void update_tasks(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);
    /// Inject right-click Move-to-Trash confirm stub (for UIP-068 tests; default QMessageBox::warning with default No)
    static void set_remove_to_trash_confirm_for_test(
        std::function<bool(const QString& prompt, int count)> hook);
    /// 设备间传输行全量替换（todo UI-D2D-001；MainWindow ~1s 轮询
    /// falcon.transferStatus 后调用）。行合入任务表：活动（queued/sending）
    /// 归「下载中」视图、终态归「已完成」视图，状态列带发送/接收方向，
    /// 追加列固定「设备间传输」。任务快照全量重建后自动重挂
    void update_device_transfers(const std::vector<DeviceTransferSnapshot>& transfers);
    /// 「发送到其他设备」菜单项开关（daemon 模式才有配对台账与传输面；
    /// 进程内引擎模式无对端，置灰）
    void set_device_transfer_enabled(bool enabled);
    /// 设备间传输行右键菜单（todo UI-D2D-001）：只一项「取消传输」，
    /// 终态行置灰。建好即返回、调用方 exec——右键路径与测试共用同一装配
    /// 代码（右键菜单 exec 在无头测试里会挂事件循环，故不弹菜单直查动作）
    QMenu* build_transfer_context_menu(int row);
    /// 任务行右键菜单（下载中/已完成通用）：装配即返回、调用方 exec——
    /// 同传输菜单惯例（右键菜单 exec 在无头测试里会挂事件循环，故
    /// 不弹菜单直查动作）；已完成多选命中返回批量菜单（含取消全选）
    QMenu* build_task_context_menu(int row);
    /// 「发送到其他设备」动作装配（todo UI-D2D-001）：daemon 模式开关
    /// 门控——未启用返回空指针，启用则挂进菜单并返回
    QAction* append_send_to_device_action(QMenu& menu, const QString& save_path);
    /// 「自定义路径…」目录选择器（默认弹 QFileDialog；测试注入桩，
    /// 返回空串 = 取消）。挂载点 store_custom_dir_picker
    void set_custom_dir_picker(std::function<QString(QWidget*)> picker);
    /// 「重新下载」动作（UI-DL-008 语义）：沿用原链接与保存目录（auto rename
    /// 不覆盖），经 redownload_requested 出站。批量菜单与已完成行右键菜单
    /// 共用同一装配（UI-RD-002 差异 42），url 为空时置灰。
    /// Attach prototype 14px icons and danger colouring to context-menu items (UIP-069)
    void decorate_context_menu(QMenu* menu);
    QAction* create_redownload_action(QMenu& menu, const QString& url,
                                      const QString& output_dir);
    void set_view_mode(DownloadViewMode mode);
    DownloadViewMode view_mode() const { return view_mode_; }
    void set_display_style(TaskDisplayStyle style);
    /// 顶栏搜索框回车 → 按文件名过滤当前视图（空串清除过滤）
    void set_text_filter(const QString& text);
    /// 顶栏视图切换 → 表格/网格互切（与页内按钮共用同一状态）
    void toggle_display_style();
    /// 当前显示样式（表格/卡片）；默认卡片（首次/无记录），供持久化与设置页同步
    TaskDisplayStyle display_style() const { return display_style_; }
    /// 恢复持久化的手动排序（启动时从 QSettings 装载；表格/网格共用，
    /// 空序 = 从未拖拽，保持 id 升序默认行为）
    void set_task_order(const std::vector<falcon::TaskId>& order);

    // ---- 多选批量动作（todo UI-DL-007，菜单与测试共用入口） ----
    /// 表格当前选中的全部任务 id（行序）；网格视图无选中模型恒空
    QList<falcon::TaskId> selected_task_ids() const;
    /// 选中项批量进回收站（toolbar 菜单「删除选中」/ 多选右键菜单）：
    /// 每个选中 id 一次 remove_task_requested，与单选同链路
    void remove_selected_to_trash();
    /// 选中项批量彻底删除：一次确认 + 每个选中 id 一次 purge_task_requested
    void purge_selected_tasks();
    /// 上面的无确认版（确认对话框在无头测试环境会模态阻塞；菜单挂确认
    /// 包装，测试直接调本方法断言信号）
    void purge_selected_tasks_immediate();
    /// 全选（已完成表格视图；网格卡片无选中模型，忽略）
    void select_all_completed_tasks();

    // ---- 链接收藏库（todo UI-DL-010，菜单与测试共用入口） ----
    /// 收藏一条下载链接（QSettings 持久化，重启保持；已存在去重）
    static void add_link_favorite(const QString& url);

    // ---- 任务菜单快捷键（todo UI-DL-012，菜单项与快捷键共用实现） ----
    /// 暂停/继续（下载中/准备中→暂停；暂停/失败→继续；其余无动作）——
    /// 与菜单状态分支同语义
    void pause_or_resume_task(falcon::TaskId id, falcon::TaskStatus status);
    /// 复制任务来源链接到剪贴板（空串忽略）
    void copy_task_url(const QString& url);
    /// 打开成品所在文件夹（路径缺失明确提示；同菜单 open_completed_target）
    void open_task_folder(const QString& save_path);
    /// 打开成品文件（同菜单 open_completed_target）
    void open_task_file(const QString& save_path);

    // ---- 解压（todo F-DL-EXTRACT，表格/卡片菜单共用实现） ----
    /// 成品是否为可解压的压缩包（libarchive 已接入且扩展名在白名单）
    static bool archive_extractable(const QString& output_path);
    /// 「解压到…」：选目标目录后发出 extract_archive_requested
    void extract_completed_archive(const QString& output_path);

signals:
    void stats_requested();
    void publish_requested(const QString& file_path);
    void new_task_requested();
    /// Empty download queue "Resource Search" entry navigates to the discovery page.
    void discovery_requested();
    void remove_task_requested(falcon::TaskId id);
    /// 彻底删除（已完成视图表格/卡片菜单）：永久删除文件与记录，不进回收站
    void purge_task_requested(falcon::TaskId id);
    /// 重命名已完成文件（todo UI-DL-006，表格/卡片菜单）：仅文件名，
    /// 磁盘与任务记录路径同步更新（daemon 模式由 daemon 所在机器执行）
    void rename_task_requested(falcon::TaskId id, const QString& new_name);
    /// 移动已完成文件到目标目录（todo UI-DL-009，表格/卡片菜单）：跨卷走
    /// copy+删除回退，磁盘与任务记录路径同步更新（daemon 模式由 daemon
    /// 所在机器执行）
    void move_task_requested(falcon::TaskId id, const QString& target_dir);
    void remove_finished_tasks_requested();
    void priority_changed(falcon::TaskId id, falcon::TaskPriority priority);
    void pause_requested(falcon::TaskId id);
    void resume_requested(falcon::TaskId id);
    /// 停止做种（BitTorrent；仅对 seeding_active 任务出现菜单项）
    void stop_seeding_requested(falcon::TaskId id);
    /// 重新下载（todo UI-DL-008，已完成视图菜单）：按原 URL + 原保存目录
    /// 新建任务并立即开始；同名文件不覆盖（auto_file_renaming 自动改名）
    void redownload_requested(const QString& url, const QString& output_dir);
    /// 拖拽排序变化 → 序列化串（"3,1,2"），MainWindow 落 QSettings
    void task_order_changed(const QString& serialized);
    /// 显示样式实际变化 → MainWindow 落 QSettings（手动切换记忆）并同步设置页
    /// @param grid_view true=卡片视图，false=列表视图
    void display_style_changed(bool grid_view);
    /// 视图模式实际变化（下载中/已完成）→ MainWindow 同步侧栏高亮
    /// （B20 双向联动：页头分段切换器 → 侧栏方向；侧栏 → 页签方向
    /// 走 downloadingTabClicked/completedTabClicked 既有接线）
    void view_mode_changed(DownloadViewMode mode);
    /// 右键「文件详情」→ MainWindow 弹 TaskDetailDialog（真实快照数据）
    void file_details_requested(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    /// 任务行「播放」（ui-next 边下边播，下载中的音视频任务）→
    /// MainWindow 按设置页「播放」组拉起播放器；@param file_path 半成品文件
    void play_requested(const QString& file_path);
    /// 右键「添加到云盘」（todo UI-CLOUD-004）→ MainWindow 切云盘页并
    /// 携带已完成文件进入云盘上传；@param file_path 成品文件绝对路径
    void add_to_cloud_requested(const QString& file_path);
    /// 右键「发送到其他设备」（todo UI-D2D-001，仅 daemon 模式）→
    /// MainWindow 弹设备选择（在线探针）后 falcon.transferSubmit
    /// @param file_path 成品文件绝对路径
    void send_to_device_requested(const QString& file_path);
    /// 设备间传输行右键「取消传输」→ MainWindow falcon.transferCancel
    void cancel_device_transfer_requested(const QString& transfer_id);
    /// 右键「解压到…」（todo F-DL-EXTRACT，表格/卡片菜单）→ MainWindow
    /// 交 ExtractionService 启动解压作业；@param dest_dir 用户选的目标目录
    void extract_archive_requested(const QString& archive_path,
                                   const QString& dest_dir);
    /// 右键「自动解压」子菜单选择（todo F-DL-EXTRACT）→ MainWindow 落
    /// QSettings 每任务覆盖；mode: "always"/"never"/""（跟随全局）
    void auto_extract_override_requested(const QString& task_id,
                                         const QString& mode);

private slots:
    void on_new_task_clicked();
    void on_more_options_clicked();
    void on_pause_selected();
    void on_resume_selected();
    void on_delete_selected();

private:
    // 任务显示记录：快照 + 预格式化的文本列
    struct TaskRecord {
        falcon::daemon::rpc::TaskSnapshot snapshot;
        QString filename;
        QString save_path;
        QString size_text;
        QString status_text;
        QString error_text;
    };

public:
    /// 快捷键的「当前任务」（todo UI-DL-012）：表格=选中行；卡片=最后
    /// 聚焦的卡片（无聚焦/任务已移除=nullptr，调用方判空）。签名用到
    /// 私有嵌套 TaskRecord，故声明放在该 struct 之后
    const TaskRecord* current_record_for_shortcut() const;

    /// 网格卡片右键菜单装配（exec 由 show_grid_context_menu 负责；测试直接
    /// 取菜单核对/触发项，不进事件循环）
    QMenu* build_grid_context_menu(const falcon::daemon::rpc::TaskSnapshot& snapshot,
                                   const QString& save_path);

private:

    void setup_ui();
    void create_header_bar();
    void create_empty_state();
    void create_task_table();
    void create_task_grid();  // 创建网格视图
    /// 页面级任务快捷键装配（todo UI-DL-012；表格锚表、卡片锚网格容器，
    /// setup_ui 尾部调用一次）
    void install_task_shortcuts();
    void update_header_for_mode();
    void update_column_visibility();
    void fit_task_table();
    void update_empty_state();
    void show_context_menu(const QPoint& pos);
    void show_grid_context_menu(const QPoint& pos);  // 网格视图右键菜单
    void rerender();             // 从当前 task_records_ 全量刷新显示
    void reflow_task_grid();
    void sync_task_grid();       // 同步网格内容
    void sync_task_row(const TaskRecord& record);   // 按视图过滤增/删行
    void update_row_texts(int row, const TaskRecord& record);
    QWidget* create_task_card(const TaskRecord& record);
    void update_task_card(QWidget* card, const TaskRecord& record);
    void rebuild_display_positions();  // 由 task_order_+task_records_ 重建排序位置表
    void rebuild_table_rows();         // 清空表格行并按当前排序全量重插
    // 表格拖拽落定：可见子集换位 → 全局 order 重建 → 重排 → 持久化信号
    void on_table_reorder(int from_row, int to_row);
    // 拖拽会话开始/结束（结束时补刷会话期间挂起的快照）
    void on_drag_session(bool active);

protected:
    // B18: 网格卡片双击（卡片是普通 QWidget，经事件过滤器捕获双击）
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // B18: 已完成任务双击 → 按设置页「双击行为」打开文件/所在文件夹
    void handle_completed_double_click(const TaskRecord& record);
    // B18: 打开成品文件/所在文件夹；不存在或被移动时明确提示不静默
    void open_completed_target(const QString& save_path, bool open_folder);

    // ui-next 右键能力：收藏夹（QSettings 本地持久化）
    void toggle_favorite(const QString& save_path);
    void request_task_rename(falcon::TaskId id, const QString& current_name);
    void confirm_task_purge(const QList<falcon::TaskId>& ids);
    void context_remove_to_trash(qulonglong menu_task_id);
    void confirm_remove_to_trash(const QList<falcon::TaskId>& ids);
    static std::function<bool(const QString&, int)> remove_to_trash_confirm_hook_;
    // 「移动文件到」子菜单（表格/卡片菜单共用，UI-RD-002 差异 43）：原型
    // 标签目录项「默认目录 / 软件 / 系统镜像」+「自定义路径…」，当前目录项
    // 勾选置灰（同目录移动无意义）。自定义路径经 custom_dir_picker_ 取目标
    // （默认 QFileDialog；测试注入桩），取消不发信号
    QMenu* append_move_menu(QMenu& menu, falcon::TaskId id, const QString& save_path);
    std::function<QString(QWidget*)> custom_dir_picker_;

    const TaskRecord* record_by_id(qulonglong key) const;
    const TaskRecord* record_from_sender() const;
    const TaskRecord* selected_record() const;
    const TaskRecord* record_at_row(int row) const;
    void remove_task_row(qulonglong key);
    bool should_show(const falcon::daemon::rpc::TaskSnapshot& snapshot) const;

    static QString filename_for(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    static QString format_bytes(uint64_t bytes);
    static QString format_speed(uint64_t bytes_per_second);
    static QString seeding_text(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    static QString seed_ratio_text(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    static QString seed_duration_text(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    // 做种列汇总("做种中 · 1.20 · 2时15分";无做种信息为空串)与明细 tooltip
    static QString seed_column_text(const falcon::daemon::rpc::TaskSnapshot& snapshot);

    /// 节点列文本:"种子 3 · 连接 10";协议层未上报(单源协议/旧 daemon)
    /// 返回空串(空值,与 0 区分——0 是真实计数)(todo UI-DL-004)
    static QString node_column_text(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    static QString seed_column_tooltip(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    // 速度列三态(todo UI-DL-002/003):已完成=完成时刻(旧记录无值=空串);
    // 活动中="速度 · 剩余 X"(剩余在未知大小/零速时省略=空值);其余="—"
    // (0 B/s 与占位符是无信息量噪音)。表头随视图切换:速度/剩余 ⇄ 完成时间。
    static QString speed_display_text(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    // 速度列悬浮明细:完成时刻全格式(yyyy-MM-dd HH:mm:ss),其余返回空串
    static QString speed_display_tooltip(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    // 完成时刻短格式(MM-dd HH:mm;旧记录无值返回空串)
    static QString completed_time_text(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    // 剩余时间文本("剩余 X";未知大小/零速返回空串=空值,向上取整不闪 0)
    static QString remaining_time_text(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    // 秒数紧凑格式("42秒"/"3分24秒"/"1时23分"/"2天5时")
    static QString format_duration(uint64_t seconds);
    // 追加列：下载中=来源域名(URL host)，已完成=保存位置目录(output_path 父目录)
    QString extra_column_text(const falcon::daemon::rpc::TaskSnapshot& snapshot) const;

    // 当前视图模式
    DownloadViewMode view_mode_;

    // 头部区域
    QHBoxLayout* header_layout_;
    QLabel* page_title_label_ = nullptr;
    QPushButton* grid_view_button_ = nullptr;
    QPushButton* table_view_button_ = nullptr;
    QPushButton* more_button_;
    TaskDisplayStyle downloading_display_style_ = TaskDisplayStyle::Grid;
    QWidget* empty_state_widget_ = nullptr;
    QLabel* empty_state_icon_ = nullptr;
    QPushButton* empty_state_button_ = nullptr;
    QPushButton* empty_state_secondary_button_ = nullptr;
    QHBoxLayout* empty_state_actions_ = nullptr;
    QLabel* empty_state_title_ = nullptr;
    QLabel* empty_state_body_ = nullptr;

    // 内容区三页栈（空态/表格/网格互斥页）：三态恒占同一 stretch 区域，
    // 有无任务页面占用体积一致——空态直挂布局时自然高度 vs 表格
    // stretch=1 会随任务出现/清空跳动
    QStackedWidget* content_stack_ = nullptr;
    QWidget* table_page_ = nullptr;
    QWidget* empty_page_ = nullptr;  // 空态页（卡片垂直居中）

    // 任务表格（支持行拖拽排序）
    TaskTableWidget* task_table_;

    // 任务数据（DownloadService 推送的快照副本）
    QHash<qulonglong, int> row_by_task_id_;
    QHash<qulonglong, TaskRecord> task_records_;

    // 手动排序（拖拽持久化）：任务 id 序列；显示排序键 = (order 位置, id)，
    // 空序退化为 id 升序（算法见 services/task_order.hpp）
    std::vector<falcon::TaskId> task_order_;
    // id → 显示排序位置（rerender 前由 rebuild_display_positions 重建）
    QHash<qulonglong, int> display_pos_;

    // 拖拽会话期间挂起 500ms 快照刷新（行被重建会使落点行号失真）
    bool drag_active_ = false;
    bool has_pending_tasks_ = false;
    std::vector<falcon::daemon::rpc::TaskSnapshot> pending_tasks_;

    // 显示样式
    TaskDisplayStyle display_style_;

    // 卡片视图快捷键的「当前卡片」（todo UI-DL-012；FocusIn 跟踪，
    // record 移除后 record_by_id 自然落空）
    falcon::TaskId grid_current_id_ = 0;

    // 文件名过滤词（顶栏搜索框，空串 = 不过滤）
    QString text_filter_;
    QLineEdit* filter_edit_ = nullptr;
    QPushButton* stats_button_ = nullptr;
    QWidget* state_bar_ = nullptr;
    QButtonGroup* state_buttons_ = nullptr;
    QPushButton* select_tasks_ = nullptr;
    QPushButton* density_button_ = nullptr;
    queue_policy::Density row_density_ = queue_policy::Density::Comfortable;
    QSet<qulonglong> checked_tasks_;
    void update_filters();
    void set_task_checked(qulonglong id, bool checked);
    enum class Batch { Pause, Resume, Retry, Remove };
    struct BatchAction {
        Batch type;
        QString title;
        QPushButton* button;
        QList<falcon::TaskId> ids;
    };
    QList<BatchAction> batch_actions_;
    void run_batch(Batch action);
    QString completed_display_name(const TaskRecord& record) const;
    QString filename_display_text(const TaskRecord& record, bool compact) const;
    QString filename_tooltip_text(const TaskRecord& record) const;
    int row_height_for_current_density() const;
    QWidget* task_actions(const TaskRecord& record, QWidget* parent);
    void show_source(qulonglong id, const QPoint& position);
    void show_task_menu(qulonglong id, const QPoint& position);
    static QString source_type(const falcon::daemon::rpc::TaskSnapshot& snapshot);
    static QString volume_text(const TaskRecord& record);
    static QString status_text(const TaskRecord& record);


    // ---- 设备间传输行（todo UI-D2D-001，任务表尾部的合成行） ----
    std::vector<DeviceTransferSnapshot> device_transfers_;
    /// 传输行号 → 传送 id（右键菜单判定与取消的数据源；rerender 重建）
    QHash<int, QString> transfer_id_by_row_;
    /// 「发送到其他设备」菜单开关（daemon 模式由 MainWindow 置 true）
    bool device_transfer_enabled_ = false;

    /// 擦掉合成传输行（rerender 开头调用；任务行号不受影响）
    void remove_device_transfer_rows();
    /// 按当前视图把传输行追加到任务表尾部（rerender 尾部调用）
    void append_device_transfer_rows();
    /// 传输行状态列文案（方向 × 状态；如「发送中」「接收失败」）
    QString transfer_status_text(const DeviceTransferSnapshot& row) const;

    // 网格视图组件
    QWidget* grid_container_;      // 网格视图容器
    QScrollArea* grid_scroll_area_;  // 网格滚动区域
    QWidget* grid_widget_;         // 网格内容 widget
    int grid_columns_ = 0;
    QGridLayout* grid_layout_;     // 网格布局
};

} // namespace falcon::desktop
