/**
 * @file device_picker_dialog.hpp
 * @brief 「发送到其他设备」目标设备选择（todo UI-D2D-001）
 *
 * 候选 = 本端 daemon 配对台账里的已配对设备，在线态由
 * falcon.connectionCheck（台账 endpoint 上的 RPC 探针）给出。
 * 用户确认的设计方向：**目标设备仅显示已配对且在线的，离线置灰带原因**——
 * 离线设备保留在列表里（附原因文案，让用户知道去哪台/为什么发不了），
 * 但不可选。
 *
 * @author Falcon Team
 * @date 2026-12-04
 */

#pragma once

#include <QDialog>
#include <QVector>
#include <QString>

class QListWidget;
class QPushButton;
class QLabel;

namespace falcon::desktop {

/// 候选设备行（falcon.connectionStatus + falcon.connectionCheck 的
/// 桌面侧投影；离线原因 = connectionCheck 的 detail 文案）
struct DevicePickRow {
    QString id;         ///< 对端设备 id（公钥 hex）
    QString name;       ///< 显示名（FLCN-XXXX / 台账名）
    bool online = false;
    QString reason;     ///< 离线原因（在线时为空）
};

/**
 * @brief 目标设备选择对话框
 *
 * 布局：标题 + 设备列表（在线可选 / 离线置灰带原因）+ 发送按钮。
 * 无任何候选时列表给空态文案、发送按钮不可用。
 */
class DevicePickerDialog : public QDialog
{
    Q_OBJECT

public:
    explicit DevicePickerDialog(QWidget* parent = nullptr);

    /// 候选全量替换（在线可选、离线置灰带原因）；既有选中项仍在线则保持选中
    void populate(const QVector<DevicePickRow>& rows);

    /// 选中设备的 id（无候选 / 无选中 / 选中离线 → 空串）
    QString selected_device_id() const;
    /// 选中设备的显示名（同上，空串）
    QString selected_device_name() const;
    /// 候选数量（空态断言用）
    int device_count() const;

private:
    void setup_ui();
    /// 选中项是否在线 → 发送按钮可用性
    void update_accept_state();

    QListWidget* device_list_ = nullptr;
    QLabel* hint_label_ = nullptr;
    QPushButton* accept_button_ = nullptr;
    QVector<DevicePickRow> rows_;
};

} // namespace falcon::desktop
