/**
 * @file device_picker_dialog.cpp
 * @brief 「发送到其他设备」目标设备选择实现（todo UI-D2D-001）
 * @author Falcon Team
 * @date 2026-12-04
 */

#include "dialogs/device_picker_dialog.hpp"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QVBoxLayout>

namespace falcon::desktop {

namespace {
/// 列表项携带的设备 id（UserRole；离线项同带，供取消选择判定）
constexpr int kRoleId = Qt::UserRole + 1;
} // namespace

DevicePickerDialog::DevicePickerDialog(QWidget* parent)
    : QDialog(parent)
{
    setup_ui();
}

void DevicePickerDialog::setup_ui()
{
    setWindowTitle(tr("发送到其他设备"));
    setMinimumWidth(420);

    auto* layout = new QVBoxLayout(this);

    auto* title = new QLabel(tr("选择目标设备"), this);
    layout->addWidget(title);

    hint_label_ = new QLabel(
        tr("仅已配对且在线的设备可接收；离线设备置灰并附原因。"), this);
    hint_label_->setObjectName("hintLabel");
    hint_label_->setWordWrap(true);
    layout->addWidget(hint_label_);

    device_list_ = new QListWidget(this);
    device_list_->setObjectName("deviceList");
    device_list_->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(device_list_, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    accept_button_ = buttons->addButton(tr("发送"), QDialogButtonBox::AcceptRole);
    accept_button_->setObjectName("sendButton");
    accept_button_->setEnabled(false);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(accept_button_, &QPushButton::clicked, this, &QDialog::accept);
    layout->addWidget(buttons);

    connect(device_list_, &QListWidget::itemSelectionChanged,
            this, &DevicePickerDialog::update_accept_state);
}

void DevicePickerDialog::populate(const QVector<DevicePickRow>& rows)
{
    // 重建前记住选中 id，全量替换后尽力保持（新候选里仍在线才恢复）
    const QString keep_id = selected_device_id();
    rows_ = rows;
    device_list_->clear();

    if (rows.isEmpty()) {
        // 空态：单行禁用文案，发送按钮自然不可用
        auto* empty = new QListWidgetItem(tr("暂无已配对设备"), device_list_);
        empty->setFlags(Qt::NoItemFlags);
        update_accept_state();
        return;
    }

    for (const auto& row : rows) {
        const QString text =
            row.online
                ? tr("%1（在线）").arg(row.name)
                : tr("%1（离线：%2）").arg(row.name,
                                          row.reason.isEmpty()
                                              ? tr("不可达")
                                              : row.reason);
        auto* item = new QListWidgetItem(text, device_list_);
        item->setData(kRoleId, row.id);
        if (!row.online) {
            // 离线置灰带原因：保留在列表里但不可选（设计方向）
            item->setFlags(Qt::NoItemFlags);
        } else if (row.id == keep_id) {
            // setCurrentRow（不只是 setSelected）：选中判定的事实源是
            // currentItem，轮询全量替换后高亮与选择必须一起回来
            device_list_->setCurrentRow(device_list_->count() - 1);
        }
    }
    update_accept_state();
}

QString DevicePickerDialog::selected_device_id() const
{
    auto* item = device_list_ ? device_list_->currentItem() : nullptr;
    if (!item || !(item->flags() & Qt::ItemIsSelectable)) {
        return {};
    }
    return item->data(kRoleId).toString();
}

QString DevicePickerDialog::selected_device_name() const
{
    const QString id = selected_device_id();
    for (const auto& row : rows_) {
        if (row.id == id && row.online) {
            return row.name;
        }
    }
    return {};
}

int DevicePickerDialog::device_count() const
{
    return static_cast<int>(rows_.size());
}

void DevicePickerDialog::update_accept_state()
{
    if (accept_button_) {
        accept_button_->setEnabled(!selected_device_id().isEmpty());
    }
}

} // namespace falcon::desktop
