/**
 * @file flow_dialogs.hpp
 * @brief ui-next 六个弹层对话框（真实本地动作）
 *
 * @author Falcon Team
 * @date 2026-11-27
 */

#pragma once

#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include <rpc/rpc_snapshots.hpp>

#include <QString>
#include <QStringList>
#include <functional>

class QListWidget;
class QListWidgetItem;
class QComboBox;
class QProgressBar;
class QRubberBand;

namespace falcon {
namespace desktop {
class ExtractionService;
class AccountClient;
struct NearbyDevice;
}
}

namespace falcon::desktop::proto {

/** 文件详情（屏21）：读 TaskSnapshot 真实字段；无数据源显示「—」 */
class TaskDetailDialog : public QDialog
{
    Q_OBJECT
public:
    explicit TaskDetailDialog(const falcon::daemon::rpc::TaskSnapshot& snapshot,
                              falcon::desktop::ExtractionService* extraction = nullptr,
                              QWidget* parent = nullptr);

signals:
    /// 「添加到云盘」携带成品文件（todo UI-CLOUD-004：output_path）
    void add_to_cloud_requested(const QString& file_path);

private:
    /// F-DL-EXTRACT: 压缩包成品节（解压入口 + 条目列表；非压缩包/库
    /// 未接入时不建，详情页零变化）。@param archive_path 成品绝对路径
    void build_archive_section(const QString& archive_path);

    falcon::daemon::rpc::TaskSnapshot snapshot_;
    // 应用级解压服务（MainWindow 持有；作业生命周期独立于本弹层——
    // 弹层关闭只断开显示连接，不杀在跑的解压）
    falcon::desktop::ExtractionService* extraction_ = nullptr;

    // 压缩包节控件（build_archive_section 装配；非压缩包全空）
    QString archive_path_;
    QLabel* archive_summary_label_ = nullptr;
    QListWidget* archive_entries_ = nullptr;
    QProgressBar* archive_progress_ = nullptr;
    QPushButton* archive_extract_button_ = nullptr;
    QPushButton* archive_cancel_button_ = nullptr;
    int archive_job_id_ = 0;
};

/** 展示传送码（屏19）：配对码 + 120s 倒计时 + 复制/刷新。
 *  码源两档（DDC-004a）：daemon 模式注入 CodeProvider（falcon.pairStart
 *  真实配对码，与对端手输码走同一条 SPAKE2 链）；未注入回落本地码库。 */
class ShowCodeDialog : public QDialog
{
    Q_OBJECT
public:
    /** @param purpose 一次性码用途：airdrop=配对（默认）；session=一次性会话 */
    explicit ShowCodeDialog(QWidget* parent = nullptr,
                            const QString& purpose = QStringLiteral("airdrop"));

    /** 码源缝（DDC-004a）：取码失败返回空串并填 @p error（弹层内展示） */
    using CodeProvider = std::function<QString(QString* error)>;
    void set_code_provider(CodeProvider provider);

    /** 注入 provider 后重取一次码（覆盖构造时的本地码）；倒计时复位 */
    void refresh_code();

    /** 当前展示码（测试缝；取码失败为空） */
    QString current_code() const { return code_; }

private slots:
    void copy_code();
    void tick_countdown();

private:
    void regenerate();

    void update_qr();
    void render_countdown();

    QLabel* qr_label_;
    QLabel* code_label_;
    QLabel* countdown_label_;
    QPushButton* copy_button_ = nullptr;
    QTimer* timer_;
    int remaining_seconds_ = 120;
    QString code_;
    QString purpose_;
    CodeProvider provider_;   ///< daemon 码源（空 = 本地码库回落）
    QString fetch_error_;     ///< provider 取码失败原因（倒计时位展示）
};

/** 屏幕二维码区域拾取（UI-SEND-007）：全屏半透明蒙层 + 拉框选区。
 *  全屏快照由调用方持有，拾取器只出逻辑坐标几何（跨 DPR 换算调用方做）。
 *  Esc / 点取消即放弃。 */
class QrRegionPicker : public QDialog
{
    Q_OBJECT
public:
    explicit QrRegionPicker(const QPixmap& full_screen,
                            QWidget* parent = nullptr);

    /** 逻辑坐标选区（空=未选/取消） */
    QRect selected_region() const { return selected_region_; }

protected:
    void paintEvent(QPaintEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    QPixmap full_screen_;
    QRubberBand* rubber_ = nullptr;
    QPoint origin_;
    QRect selected_region_;
};

/** 匹配码配对（屏18）：扫码/手输切换 + 6 位本地校验 */
class PairCodeDialog : public QDialog
{
    Q_OBJECT
public:
    explicit PairCodeDialog(QWidget* parent = nullptr);

    void set_peer_endpoint(const QString& endpoint);
    /// Connecting state: disable/re-enable Connect button and refresh status row (UIP-029)
    void set_connecting(bool connecting);
    /// Show pairing failure reason inside original dialog (does not close dialog, allows retry or cancel; UIP-029)
    void show_pair_error(const QString& reason);

    /** UI-SEND-007：把扫描得到的码送进与手输相同的流程——两个输入框同填、
     *  切到扫码页；后续校验/落库与手输共用 emit_connect（纯逻辑测试缝）。 */
    void apply_scanned_code(const QString& code);

signals:
    /** DDC-004a：手输/扫码得到的配对码 + 对端 daemon RPC 端点
     *  （host:port 或 http://host:port）。码的真实性由对端 daemon 码窗
     *  裁决（错误/过期/重放都在对端失败并回可读原因），本地只做非空粗检。 */
    void connect_requested(const QString& code, const QString& peer_endpoint);

private slots:
    void set_scan_mode();
    void set_manual_mode();
    void emit_connect();
    void paste_from_clipboard();
    void pick_from_screen();

private:
    QWidget* scan_pane_;
    QWidget* manual_pane_;
    QLineEdit* code_edit_;
    QLineEdit* scan_code_edit_;
    QLineEdit* peer_endpoint_edit_;  ///< 对端 daemon RPC 端点（两模式共用）
    QComboBox* mode_model_;  ///< 扫码/手输分段 model（segmented_control 惯例）
    QPushButton* connect_button_ = nullptr;
    QLabel* pair_status_label_ = nullptr;
};

/** 添加 NAS 节点表单数据 */
struct NodeDraft {
    QString name;
    QString protocol;
    QString endpoint;
    QString access_key;
    QString secret_key;
    QString region;
    QString bucket;
};

/** 添加 NAS 节点（屏20）：预设 + 协议参数（本地保存 + 参数校验） */
class AddNodeDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AddNodeDialog(QWidget* parent = nullptr);

    /// LAN-004: pre-fill from a discovered mDNS storage candidate. Protocol is
    /// locked to the announced storage service and cannot become a task-capable
    /// FalconDaemon node. Saving stays disabled until authentication succeeds.
    void apply_discovered_storage(const falcon::desktop::NearbyDevice& device);
    void set_connection_verified(bool verified);
    bool connection_verified() const { return connection_verified_; }
    bool discovered_storage_mode() const { return discovered_storage_; }

signals:
    void test_connection_requested(const NodeDraft& draft);
    void save_requested(const NodeDraft& draft);

private slots:
    void apply_preset(const QString& preset);
    void emit_test();
    void emit_save();

private:
    QLineEdit* name_edit_ = nullptr;
    QLineEdit* protocol_edit_ = nullptr;
    QLineEdit* endpoint_edit_ = nullptr;
    QLineEdit* access_key_edit_ = nullptr;
    QLineEdit* secret_key_edit_ = nullptr;
    QLineEdit* region_edit_ = nullptr;
    QLineEdit* bucket_edit_ = nullptr;
    QPushButton* save_button_ = nullptr;
    QList<QPushButton*> preset_buttons_;
    bool discovered_storage_ = false;
    bool connection_verified_ = false;

    NodeDraft draft() const;
};

/** 向 Falcon Daemon 节点下发任务（todo NAS-009）：URL + 保存目录，
 *  确认后由节点侧 daemon 执行（桌面退出不中断） */
class DispatchTaskDialog : public QDialog
{
    Q_OBJECT
public:
    /// node_name 仅用于标题展示（例：「向书房 NAS 下发任务」）
    explicit DispatchTaskDialog(const QString& node_name,
                                QWidget* parent = nullptr);

signals:
    void dispatch_requested(const QString& url, const QString& directory);

private slots:
    void emit_dispatch();

private:
    QLineEdit* url_edit_ = nullptr;
    QLineEdit* directory_edit_ = nullptr;
};

/** 登录（本地会话）：手机号 + 本地验证码闭环 */
class AccountClient;

class LoginDialog : public QDialog
{
    Q_OBJECT
public:
    explicit LoginDialog(QWidget* parent = nullptr);

    /// 注入账号服务端客户端（ACC-SRV-004）：非空时走邮箱验证注册/登录真链路；
    /// 为空时保持原型本地演示（手机号 + 本机验证码）。
    void set_account_client(falcon::desktop::AccountClient* client);

signals:
    void login_succeeded(const QString& phone);

private slots:
    void request_code();
    void emit_login();

private:
    QLineEdit* phone_edit_ = nullptr;
    QLineEdit* code_edit_ = nullptr;
    QLabel* code_hint_ = nullptr;
    QLabel* sub_ = nullptr;
    QLabel* identity_label_ = nullptr;
    QWidget* notice_label_ = nullptr;
    bool account_mode_ = false;
    falcon::desktop::AccountClient* account_client_ = nullptr;
};

/** 编辑资料（屏22）：昵称本地持久化 */
class EditProfileDialog : public QDialog
{
    Q_OBJECT
public:
    explicit EditProfileDialog(falcon::desktop::AccountClient* account_client = nullptr,
                               QWidget* parent = nullptr);

private slots:
    void emit_save();

private:
    QLineEdit* nickname_edit_ = nullptr;
    QString avatar_file_path_;
    falcon::desktop::AccountClient* account_client_ = nullptr;
};

/** 账号邮箱更换：验证旧邮箱，再验证新邮箱（服务端两阶段） */
class ChangeEmailDialog : public QDialog
{
    Q_OBJECT
public:
    explicit ChangeEmailDialog(falcon::desktop::AccountClient* account_client,
                               QWidget* parent = nullptr);

private slots:
    void advance();

private:
    enum class Step { RequestOldCode, VerifyOldCode, VerifyNewCode, Submitting };
    void set_step(Step step, const QString& message = QString());

    falcon::desktop::AccountClient* account_client_ = nullptr;
    QLineEdit* new_email_edit_ = nullptr;
    QLineEdit* old_code_edit_ = nullptr;
    QLineEdit* new_code_edit_ = nullptr;
    QLabel* status_label_ = nullptr;
    QPushButton* advance_button_ = nullptr;
    Step step_ = Step::RequestOldCode;
    Step submitted_from_ = Step::RequestOldCode;
};

} // namespace falcon::desktop::proto
