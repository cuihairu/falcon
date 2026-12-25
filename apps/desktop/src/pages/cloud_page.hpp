/**
 * @file cloud_page.hpp
 * @brief 云盘资源浏览页面
 * @author Falcon Team
 * @date 2025-12-27
 */

#pragma once

#include <QWidget>
#include <QTableWidget>
#include <QLineEdit>
#include <QComboBox>
#include <QPushButton>
#include <QLabel>
#include <QGridLayout>
#include <QScrollArea>
#include <QStackedWidget>
#include <QSharedPointer>
#include <QStringList>
#include "../services/storage_service.hpp"

namespace falcon::desktop {

// 前向声明
class StorageService;

/**
 * @brief 云盘资源浏览页面
 *
 * 支持多种对象存储（S3、OSS、COS、Kodo、Upyun）
 */
class CloudPage : public QWidget
{
    Q_OBJECT

public:
    explicit CloudPage(QWidget* parent = nullptr);
    /// 测试/复用注入：外部持有 StorageService（缺省自建，行为不变）
    CloudPage(QWidget* parent, QSharedPointer<StorageService> storage_service);
    ~CloudPage() override;

    QList<RemoteResourceInfo> search_loaded_entries(const QString& keyword) const;
    void search_remote_tree(const QString& keyword);
    void cancel_remote_search();
    void focus_search_result(const QString& path);

    /// 携带外部文件进入云盘上传（todo UI-CLOUD-004）：任务菜单/文件详情
    /// 「添加到云盘」入口。已连接可上传目标（S3/WebDAV）时立即上传到
    /// 当前目录；否则挂起，待下一次连接成功自动开始——上传完成刷新目录
    /// 即见远端结果。
    void begin_external_upload(const QString& file_path);

    /// 以给定配置直连并浏览远端（todo NAS-008：NAS 节点页「打开目录」
    /// 入口）。面板字段按配置回填（用户所见即本次连接所用），连接成功
    /// 后由 on_storage_connected 切浏览器面板并加载根目录。
    void open_storage_config(const CloudStorageConfig& config);
    void open_preset(const QString& id);

    // 连接状态变化回调
    void on_storage_connected(const QString& config_name);
    void on_storage_disconnected(const QString& config_name);
    void on_storage_error(const QString& config_name, const QString& message);
    void on_directory_loaded(const QString& config_name, const QString& path,
                            const QList<RemoteResourceInfo>& resources);

    /// 原型 `cloud` 屏文件表列：文件名/大小/存储位置/上传时间/操作（差异 66）。
    /// 写表与读行全部走下标常量，列序调整只改这里与表头。
    static constexpr int kFileColumnCount = 5;
    static constexpr int kFileColumnName = 0;
    static constexpr int kFileColumnSize = 1;
    static constexpr int kFileColumnLocation = 2;
    static constexpr int kFileColumnModified = 3;
    static constexpr int kFileColumnAction = 4;
    /// 远端原始类型（"directory"/"file"/…），存在文件名格 UserRole + 1：
    /// 列序变化后不再靠某列文本判定文件夹
    static constexpr int kFileTypeRole = Qt::UserRole + 1;

private slots:
    // 连接到云存储
    void connect_to_storage();

    // 断开连接
    void disconnect_storage();

    // 刷新当前目录
    void refresh_directory();

    // 进入目录
    void enter_directory(int row);

    // 返回上级目录
    void go_up();

    // 返回根目录
    void go_home();

    // 下载文件
    void download_file();

    // 上传文件
    void upload_file();

    /// 实际上传动作（upload_file 选完文件与 begin_external_upload 携带
    /// 的文件共用）：远端路径 = 当前目录 + 文件名，完成即刷新目录
    void start_upload(const QString& local_path);

    /// Show the pending file until the user chooses a directory and confirms.
    void show_pending_upload();

    // 删除选中项
    void delete_selected();

    // 新建文件夹
    void create_folder();

    // 显示上下文菜单
    void show_context_menu(const QPoint& pos);

    // 显示文件属性
    void show_file_properties(int row);

    // 重命名文件/文件夹
    void rename_item(int row);

signals:
    // 下载请求信号
    void download_requested(const QString& url, const QString& local_path);
    void remote_search_finished(const QString& keyword, bool truncated,
                                const QString& error);

private:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void setup_ui();
    QWidget* create_toolbar();
    void create_storage_selector();
    void create_file_browser();
    void create_empty_state();
    void create_status_bar();

    // 保存配置
    void save_config();
    void load_configs();
    void persist_configs();
    void refresh_saved_configs();
    void reflow_saved_configs();

    // 视图切换
    void show_empty_state();
    void show_config_panel();
    void show_browser_panel();

    // Browse scope heading (prototype #cloudScope): reads the whole-storage
    // label while no storage is entered, then "storage name . current path".
    void set_browse_scope();
    // Back on the node list: put the scope heading back to the whole-storage label.
    void reset_browse_scope();

    // 更新文件列表
    void update_file_list(const QString& path);
    void update_file_list_with_data(const QList<RemoteResourceInfo>& resources);

    // 格式化文件大小
    QString format_size(uint64_t bytes) const;

    // 预设选中：回填类型/端点/区域与占位提示
    void apply_preset(int index);

    // 控件
    QWidget* empty_state_widget_;  // 空状态视图
    QStackedWidget* stacked_widget_;  // 视图切换容器
    QPushButton* back_to_nodes_button_ = nullptr;
    QWidget* saved_configs_page_ = nullptr;
    QVBoxLayout* saved_configs_page_layout_ = nullptr;
    QScrollArea* saved_configs_scroll_ = nullptr;
    QWidget* saved_configs_container_ = nullptr;
    QGridLayout* saved_configs_layout_ = nullptr;

    // 左侧面板 - 存储选择器
    QWidget* left_panel_;
    QComboBox* preset_combo_;
    QComboBox* storage_type_combo_;
    QLabel* preset_hint_label_;
    QLineEdit* endpoint_edit_;
    QLineEdit* access_key_edit_;
    QLineEdit* secret_key_edit_;
    QLineEdit* region_edit_;
    QLineEdit* bucket_edit_;
    QPushButton* connect_button_;
    QPushButton* disconnect_button_;
    QPushButton* save_config_button_;

    // 右侧面板 - 文件浏览器
    QWidget* right_panel_;
    QLineEdit* current_path_edit_;
    QLabel* scope_label_ = nullptr;  // browse scope heading (prototype cloudScope)
    QTableWidget* file_table_;

    // 工具栏按钮
    QPushButton* refresh_button_;
    QPushButton* up_button_;
    QPushButton* home_button_;
    QPushButton* download_button_;
    QPushButton* upload_button_;
    QPushButton* delete_button_;
    QPushButton* new_folder_button_;

    // 状态栏
    QLabel* status_label_;
    QLabel* connection_status_label_;

    // 当前状态
    CloudStorageConfig current_config_;
    QString current_config_name_;  // 当前连接的配置名称
    QString current_path_;
    QString pending_search_focus_path_;
    QString remote_search_keyword_;
    QList<RemoteResourceInfo> remote_search_results_;
    std::shared_ptr<std::atomic_bool> remote_search_cancel_;
    quint64 remote_search_generation_ = 0;
    bool remote_search_complete_ = false;
    bool is_connected_ = false;
    /// 「添加到云盘」携带进来、待上传的本地文件（空 = 无挂起）
    QString pending_upload_path_;

    // 已保存的配置列表
    QList<CloudStorageConfig> saved_configs_;

    // 存储服务桥接
    QSharedPointer<StorageService> storage_service_;
};

} // namespace falcon::desktop
