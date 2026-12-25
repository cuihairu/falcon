/**
 * @file device_pages.hpp
 * @brief ui-next 设备域页面：跨设备 / NAS 与路由 / 隔空传送 / NAS Web
 *
 * 数据来自 LocalStore（本机持久化），配对码 / 传送码为本机闭环演示；
 * 真正的跨设备中继需后端，UI 明确标注边界，不冒充联网能力。
 *
 * @author Falcon Team
 * @date 2026-11-27
 */

#pragma once

#include "widgets/proto_page.hpp"
#include "services/storage_service.hpp"
#include "services/local_store.hpp"
#include "services/nearby_browser.hpp"

#include <QMap>
#include <QStringList>
#include <QVector>

class QLineEdit;

namespace falcon::desktop::proto {

/** 跨设备：5 项同步开关 + 我的设备 + 隔空传送入口 */
class CrossDevicePage : public ProtoPage
{
    Q_OBJECT
public:
    explicit CrossDevicePage(QWidget* parent = nullptr);

    void refresh();
    /// Inject paired device ledger (daemon mode uses daemon truth; UIP-026)
    void set_paired_devices(const QVector<PairedDevice>& devices);
    /// Enable external removal delegation via remove_device_requested (UIP-027)
    void set_external_remove_handler(bool enabled)
    {
        setProperty("externalRemoveHandler", enabled);
    }
    /// Inject account state (feature gate + sign-in status; UIP-039)
    void set_account_state(bool enabled, bool signed_in);


signals:
    void show_code_requested();
    void pair_code_requested();
    void airdrop_requested();
    /// Remove paired device request carrying device id (UIP-027)
    void remove_device_requested(const QString& device_id);
    /// Friend-message sync requires sign-in; a logged-out toggle asks to log in
    void login_requested();

private slots:
    void on_generate_code();
    void on_pair_clicked();
    void on_sync_toggled(bool checked);
    void on_remove_device();

private:
    void build_content();
    QVector<PairedDevice> effective_paired_devices() const;
    QVector<PairedDevice> paired_devices_;
    bool paired_devices_injected_ = false;
    bool account_enabled_ = true;
    bool account_signed_in_ = false;
    QString sync_key_for(QObject* sender) const;
};

/** NAS 与路由：节点卡列表 + 原生安装说明 */
class NasNodesPage : public ProtoPage
{
    Q_OBJECT
public:
    explicit NasNodesPage(QWidget* parent = nullptr,
                          QSharedPointer<StorageService> storage_service = {});

    void refresh();

signals:
    void add_node_requested();
    void web_requested();
    /// 打开节点远端目录（todo NAS-008）：携带节点换算的云存储配置，
    /// 主窗口切云盘页直连并浏览
    void browse_node_requested(const falcon::desktop::CloudStorageConfig& config);
    /// 向 Falcon Daemon 节点下发任务（todo NAS-009）：主窗口弹
    /// DispatchTaskDialog 收 URL/保存目录后经 RPC 提交节点执行
    void dispatch_task_requested(const falcon::desktop::NasNode& node);
    /// 打开节点任务面板（todo NAS-014）：主窗口弹 NasTasksDialog，
    /// 每次请求携带本机设备签名声明，远端能力门决定是否放行
    void open_tasks_requested(const falcon::desktop::NasNode& node);

private slots:
    void on_add_node_clicked();
    void on_remove_node();
    void on_browse_node();
    void on_dispatch_node();
    void on_open_tasks_node();
    void on_test_node_connection();
    void on_connection_tested(const QString& config_name, const QString& status,
                              const QString& message);

private:
    void build_content();

    QSharedPointer<StorageService> storage_service_;
    // 最近一次连接测试结论（节点 id → 状态键），refresh 重建卡片时回显
    QMap<QString, QString> test_results_;
};

/** 隔空传送：发送入口 + 接收方（已配对设备可选中）+ 最近传送 */
class AirdropPage : public ProtoPage
{
    Q_OBJECT
public:
    explicit AirdropPage(QWidget* parent = nullptr);

    void refresh();
    /// Inject paired device ledger for receiver rows and selection checks (UIP-026)
    void set_paired_devices(const QVector<PairedDevice>& devices);
    /// Preselect paired receiver device (clears selection when id is not in paired ledger; UIP-035)
    void select_device(const QString& id);
    QString selected_device_id() const { return selected_device_id_; }
    void set_file_sending_available(bool available);
    void set_nearby_candidates(const QList<NearbyDevice>& candidates);

signals:
    void show_code_requested();
    void pair_code_requested();
    void share_records_requested();
    /// Click send local file: carries currently selected receiver device id (may be empty; UIP-041)
    void choose_local_file_requested(const QString& preferred_device_id);
    /** UI-SEND-002：请求打开一次性会话码展示（purpose=session 的码） */
    void session_code_requested();
    void pair_candidate_requested(const QString& name, const QString& endpoint);
    /// Nearby card header entry: jump to the nearby page (UIP-042)
    void view_all_devices_requested();
    /** UI-SEND-005：对收到的链接请求新建下载（主窗口接添加下载对话框，
     *  URL 预填、用户确认后下发——可选，不自动建任务） */
    void create_download_requested(const QString& url);
    /** UI-SEND-006：用户取消传送（记录已落 canceled，主窗口接到引擎后中止） */
    void transfer_cancel_requested();

private slots:
    void on_generate_code();
    void on_pair_clicked();
    void on_records_clicked();
    void on_device_selected();
    void on_send_file_clicked();
    void on_issue_session_code();
    void on_connect_session_clicked();
    void on_send_link_clicked();
    void on_new_download_clicked();
    void on_dismiss_link_clicked();
    void on_transfer_cancel_clicked();

public:
    /** UI-SEND-001：对当前选中设备发起一条传输请求（ShareRecord 落库，
     *  target=且仅=选中设备）。成功返回接收方名称；未选中设备 / 设备已移除 /
     *  文件不存在返回空串。文件对话框与确认弹层在此之外——本方法保持纯逻辑，
     *  可直接喂路径（测试缝，无模态）。 */
    QString send_transfer_request(const QString& file_path);
    /** UI-SEND-005：把完整原链接发给选中设备（纯逻辑测试缝）。成功返回
     *  接收方名称；未选中设备 / 设备已移除 / 链接修剪后为空返回空串。 */
    QString send_link_request(const QString& url);
    /** UI-SEND-005：接收一条来自对方的完整链接（纯逻辑缝——DDC 链落地前
     *  替代引擎 link_received 交联）。链接进「收到的链接」行供新建下载。
     *  空链接拒收返回 false。仅本会话内存，不落盘（记录属 UI-SEND-006）。 */
    bool deliver_incoming_link(const QString& url);
    /** UI-SEND-006：传输事件缝（DDC 链落地前由测试/主窗口直喂引擎事件）。
     *  进度行随发送更新（不落盘）；无进行中传输 / 参数非法返回 false。 */
    bool report_transfer_progress(qint64 confirmed_bytes, qint64 total_bytes);
    /** UI-SEND-006：引擎终局回写记录状态（completed / failed，failed 带
     *  原因进进度行）。无进行中传输返回 false。 */
    bool transfer_finished(bool ok, const QString& reason = QString());
    /** UI-SEND-006：用户取消——记录落 canceled、发 transfer_cancel_requested。
     *  无进行中传输返回 false。 */
    bool transfer_canceled();

    /** UI-SEND-002：生成一次性会话码（session 用途，120 秒）。返回码串。 */
    QString issue_session_code();
    /** UI-SEND-002：用对方一次性码接通会话（纯逻辑测试缝，无模态）。
     *  成功返回对方标识；码无效 / 过期 / 已用返回空串。
     *  不生成好友或配对关系——store 侧保证。 */
    QString connect_session_by_code(const QString& code);

private:
    void build_content();
    /** 发送按钮随「选中设备仍在配对表」联动（刷新/移除设备后失能） */
    void update_send_enabled();
    /** 选中设备仍在配对表则返回该设备，否则返回空 id 的设备 */
    PairedDevice selected_device() const;

    QString selected_device_id_;
    QVector<PairedDevice> effective_paired_devices() const;
    QVector<PairedDevice> paired_devices_;
    bool paired_devices_injected_ = false;
    bool file_sending_available_ = false;
    QList<NearbyDevice> nearby_candidates_;
    QPushButton* send_button_ = nullptr;
    QPushButton* send_link_button_ = nullptr;
    QLineEdit* link_input_ = nullptr;
    QStringList incoming_links_;      // 本会话收到的链接（不落盘）
    QString active_record_id_;        // 进行中传送的记录 id（空=无）
    QString progress_text_;           // 进度/结论行文案（空=不渲染）
    QPushButton* cancel_button_ = nullptr;
    QLabel* progress_label_ = nullptr;
};

/** NAS / 路由版 Web 管理（屏23）：任务 + 存储 + 配对最小集（本地预览） */
class NasWebPage : public ProtoPage
{
    Q_OBJECT
public:
    explicit NasWebPage(QWidget* parent = nullptr);

    void refresh();
    /// Inject paired device count source for NAS Web overview (UIP-026)
    void set_paired_devices(const QVector<PairedDevice>& devices);

signals:
    /// Back entry to the NAS nodes page (UIP-043)
    void back_to_nodes_requested();

private:
    void build_content();
    QVector<PairedDevice> effective_paired_devices() const;
    QVector<PairedDevice> paired_devices_;
    bool paired_devices_injected_ = false;
};

} // namespace falcon::desktop::proto
