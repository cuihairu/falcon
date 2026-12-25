/**
 * @file nas_tasks_dialog.cpp
 * @brief NAS task panel implementation (todo NAS-014).
 */

#include "dialogs/nas_tasks_dialog.hpp"

#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace falcon::desktop {
namespace {

constexpr int kRoleGid = Qt::UserRole + 1;

QString size_text(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("? MB");
    const double mib = static_cast<double>(bytes) / (1024.0 * 1024.0);
    return QStringLiteral("%1 MB").arg(mib, 0, 'f', 1);
}

} // namespace

NasTasksDialog::NasTasksDialog(QString node_name, INasTaskClient* client,
                               std::function<void(std::function<void()>)> runner,
                               QWidget* parent)
    : QDialog(parent),
      node_name_(std::move(node_name)),
      client_(client),
      runner_(std::move(runner)) {
    setWindowTitle(tr("NAS 任务 — %1").arg(node_name_));
    setMinimumSize(520, 420);

    auto* layout = new QVBoxLayout(this);

    fingerprint_label_ = new QLabel(this);
    fingerprint_label_->setObjectName("fingerprintLabel");
    fingerprint_label_->setWordWrap(true);
    const QString fingerprint =
        client_ ? client_->device_fingerprint() : QString{};
    fingerprint_label_->setText(
        fingerprint.isEmpty()
            ? tr("本机设备身份不可用；请先完成账号登录与设备绑定。")
            : tr("以设备指纹 %1 访问；未授权设备将被远端拒绝。")
                  .arg(fingerprint));
    layout->addWidget(fingerprint_label_);

    task_list_ = new QListWidget(this);
    task_list_->setObjectName("taskList");
    task_list_->setSelectionMode(QAbstractItemView::SingleSelection);
    layout->addWidget(task_list_, 1);

    status_label_ = new QLabel(this);
    status_label_->setObjectName("statusLabel");
    status_label_->setWordWrap(true);
    layout->addWidget(status_label_);

    auto* actions = new QHBoxLayout;
    refresh_button_ = new QPushButton(tr("刷新"), this);
    refresh_button_->setObjectName("refreshButton");
    pause_button_ = new QPushButton(tr("暂停"), this);
    pause_button_->setObjectName("pauseButton");
    resume_button_ = new QPushButton(tr("继续"), this);
    resume_button_->setObjectName("resumeButton");
    remove_button_ = new QPushButton(tr("移除"), this);
    remove_button_->setObjectName("removeButton");
    actions->addWidget(refresh_button_);
    actions->addStretch();
    actions->addWidget(pause_button_);
    actions->addWidget(resume_button_);
    actions->addWidget(remove_button_);
    layout->addLayout(actions);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    connect(refresh_button_, &QPushButton::clicked, this, [this] { refresh(); });
    connect(pause_button_, &QPushButton::clicked, this,
            [this] { act_on_selected(tr("暂停"), &INasTaskClient::pause_task); });
    connect(resume_button_, &QPushButton::clicked, this,
            [this] { act_on_selected(tr("继续"), &INasTaskClient::resume_task); });
    connect(remove_button_, &QPushButton::clicked, this,
            &NasTasksDialog::on_remove);
    connect(task_list_, &QListWidget::itemSelectionChanged, this, [this] {
        const bool has = !selected_gid().isEmpty() && !busy_;
        pause_button_->setEnabled(has);
        resume_button_->setEnabled(has);
        remove_button_->setEnabled(has);
    });

    pause_button_->setEnabled(false);
    resume_button_->setEnabled(false);
    remove_button_->setEnabled(false);

    refresh();
}

QString NasTasksDialog::selected_gid() const {
    const auto* item = task_list_->currentItem();
    return item ? item->data(kRoleGid).toString() : QString{};
}

int NasTasksDialog::task_count() const { return task_list_->count(); }

void NasTasksDialog::populate_tasks(const std::vector<NasTaskEntry>& tasks) {
    const QString keep_gid = selected_gid();
    task_list_->clear();
    for (const NasTaskEntry& task : tasks) {
        const QString text =
            tr("%1 — %2 — %3 / %4")
                .arg(task.name, task.status, size_text(task.completed_bytes),
                     size_text(task.total_bytes));
        auto* item = new QListWidgetItem(text, task_list_);
        item->setData(kRoleGid, task.gid);
        if (task.gid == keep_gid) task_list_->setCurrentItem(item);
    }
    if (tasks.empty()) {
        auto* item = new QListWidgetItem(tr("该节点当前没有任务。"), task_list_);
        item->setFlags(Qt::NoItemFlags);
    }
}

void NasTasksDialog::show_status(const QString& text, bool is_error) {
    status_label_->setText(text);
    status_label_->setStyleSheet(is_error
                                     ? QStringLiteral("color: #d9534f;")
                                     : QString{});
}

void NasTasksDialog::refresh() {
    if (!client_ || busy_) return;
    busy_ = true;
    show_status(tr("正在读取任务…"), false);
    runner_([this] {
        const NasTaskResult<std::vector<NasTaskEntry>> result =
            client_->list_tasks();
        QMetaObject::invokeMethod(this, [this, result] {
            busy_ = false;
            if (!result.ok()) {
                show_status(result.error, true);
                return;
            }
            populate_tasks(result.value);
            show_status(tr("共 %1 个任务。").arg(task_count()), false);
        }, Qt::QueuedConnection);
    });
}

void NasTasksDialog::act_on_selected(
    const QString& action,
    NasTaskResult<bool> (INasTaskClient::*method)(const QString&) const) {
    const QString gid = selected_gid();
    if (!client_ || gid.isEmpty() || busy_) return;
    busy_ = true;
    show_status(tr("正在执行「%1」…").arg(action), false);
    runner_([this, gid, action, method] {
        const NasTaskResult<bool> result = (client_->*method)(gid);
        QMetaObject::invokeMethod(this, [this, result, action] {
            busy_ = false;
            if (!result.ok()) {
                show_status(tr("「%1」被拒绝：%2").arg(action, result.error), true);
                return;
            }
            show_status(tr("「%1」已完成。").arg(action), false);
            refresh();
        }, Qt::QueuedConnection);
    });
}

void NasTasksDialog::on_remove() {
    const QString gid = selected_gid();
    if (gid.isEmpty()) return;
    const auto choice = QMessageBox::question(
        this, tr("移除任务"),
        tr("确定从节点 %1 移除任务 %2？已下载数据保留在节点上。")
            .arg(node_name_, gid));
    if (choice != QMessageBox::Yes) return;
    act_on_selected(tr("移除"), &INasTaskClient::remove_task);
}

} // namespace falcon::desktop
