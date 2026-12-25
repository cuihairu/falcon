#include "widgets/ui_components.hpp"
/**
 * @file cloud_page_aux.cpp
 * @brief 云盘资源浏览页面实现
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "cloud_page.hpp"
#include "../services/storage_service.hpp"
#include "../utils/icon_utils.hpp"
#include "../utils/elevation.hpp"
#include <falcon/storage/resource_browser.hpp>
#include <falcon/storage/storage_presets.hpp>

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QFileDialog>
#include <QMessageBox>
#include <QMenu>
#include <QStyle>
#include <QFileInfo>
#include <QDir>
#include <QSettings>
#include <QEvent>
#include <QTimer>
#include <QUrl>
#include <algorithm>

namespace falcon::desktop {

QString CloudPage::format_size(uint64_t bytes) const
{
    if (bytes == 0) {
        return "0 B";
    }

    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit_index = 0;
    double size = static_cast<double>(bytes);

    while (size >= 1024.0 && unit_index < 4) {
        size /= 1024.0;
        unit_index++;
    }

    return QString("%1 %2").arg(size, 0, 'f', 1).arg(units[unit_index]);
}

void CloudPage::create_empty_state()
{
    // 空态升级(UI-ELEVATION-001)：大空卡 + accent-soft 图标盘 + accent
    // 实底引导按钮
    empty_state_widget_ = new QWidget(this);
    empty_state_widget_->setObjectName("summaryCard");
    empty_state_widget_->setAttribute(Qt::WA_StyledBackground);
    auto* layout = new QVBoxLayout(empty_state_widget_);
    layout->setAlignment(Qt::AlignCenter);
    layout->setSpacing(18);
    layout->addStretch();

    // 云盘图标(主题感知 SVG,40px 停在 72px 图标盘上;盘底走 QSS
    // {{accent_soft}} 自动换色;icon pixmap 为渲染快照,与页内既有图标
    // 同口径,主题切换经下一轮刷新重建)
    auto* icon_label = new QLabel(empty_state_widget_);
    icon_label->setObjectName("emptyStateGlyph");
    icon_label->setFixedSize(72, 72);
    icon_label->setPixmap(
        icons::themed(icons::Id::Cloud, icons::ColorRole::Accent).pixmap(40, 40));
    icon_label->setAlignment(Qt::AlignCenter);
    layout->addWidget(icon_label, 0, Qt::AlignHCenter);

    // 提示文本(字号/字重由 QSS #emptyStateTitle 统一管控)
    auto* title_label = new QLabel(tr("尚未配置云存储"), empty_state_widget_);
    title_label->setObjectName("emptyStateTitle");
    title_label->setAlignment(Qt::AlignCenter);
    layout->addWidget(title_label, 0, Qt::AlignHCenter);

    auto* desc_label = new QLabel(tr("添加云存储配置后即可浏览与管理远端文件。"), empty_state_widget_);
    desc_label->setObjectName("emptyStateBody");
    desc_label->setAlignment(Qt::AlignCenter);
    desc_label->setWordWrap(true);
    desc_label->setMinimumSize(320, 40);
    layout->addWidget(desc_label, 0, Qt::AlignHCenter);

    layout->addSpacing(16);

    // 添加配置按钮(accent 实底主按钮;图标随 AccentText 保证实底上可读)
    auto* add_button = new QPushButton(tr("添加云存储"), empty_state_widget_);
    add_button->setObjectName("primaryButton");
    add_button->setIcon(
        icons::themed(icons::Id::FolderPlus, icons::ColorRole::AccentText));
    add_button->setCursor(Qt::PointingHandCursor);
    add_button->setMinimumWidth(200);
    connect(add_button, &QPushButton::clicked, this, [this]() {
        show_config_panel();
    });
    layout->addWidget(add_button, 0, Qt::AlignHCenter);

    layout->addStretch();
}

void CloudPage::show_empty_state()
{
    // Returning to the node list restores the whole-storage scope (prototype
    // cloudScope reset). The connection is still live after returning, so the
    // connection-derived set_browse_scope() would keep the storage title here.
    reset_browse_scope();
    if (saved_configs_.isEmpty()) {
        stacked_widget_->setCurrentWidget(empty_state_widget_);
        return;
    }
    right_panel_->hide();
    saved_configs_scroll_->show();
    stacked_widget_->setCurrentWidget(saved_configs_page_);
}

void CloudPage::show_config_panel()
{
    right_panel_->hide();
    left_panel_->show();
    stacked_widget_->setCurrentWidget(left_panel_);
}

void CloudPage::show_browser_panel()
{
    saved_configs_scroll_->show();
    right_panel_->show();
    stacked_widget_->setCurrentWidget(saved_configs_page_);
}

void CloudPage::save_config()
{
    // 从输入字段获取配置
    CloudStorageConfig config;
    config.protocol = storage_type_combo_->currentData().toString();
    config.endpoint = endpoint_edit_->text().trimmed();
    config.access_key = access_key_edit_->text().trimmed();
    config.secret_key = secret_key_edit_->text().trimmed();
    config.region = region_edit_->text().trimmed();
    config.bucket = bucket_edit_->text().trimmed();

    // 生成配置名称（基于协议和端点）
    const QString protocol_name = storage_type_combo_->currentText();
    config.name = QString("%1 (%2)").arg(protocol_name, config.endpoint);

    // 验证必填字段
    if (config.endpoint.isEmpty() || config.access_key.isEmpty() || config.secret_key.isEmpty()) {
        QMessageBox::warning(this, tr("校验失败"),
            tr("请填写必填项（Endpoint、Access Key、Secret Key）。"));
        return;
    }

    // 检查是否已存在相同配置
    for (const auto& saved : saved_configs_) {
        if (saved.name == config.name && saved.endpoint == config.endpoint) {
            QMessageBox::StandardButton reply = QMessageBox::question(this,
                tr("配置已存在"),
                tr("同名配置已存在，是否覆盖?"),
                QMessageBox::Yes | QMessageBox::No);
            if (reply == QMessageBox::No) {
                return;
            }
            // 移除旧配置
            saved_configs_.removeOne(saved);
            break;
        }
    }

    // 添加到保存列表
    saved_configs_.append(config);

    // 持久化配置
    persist_configs();
    refresh_saved_configs();

    QMessageBox::information(this, tr("成功"),
        tr("配置「%1」已保存。").arg(config.name));
}

void CloudPage::load_configs()
{
    QSettings settings;
    settings.beginGroup("CloudStorage");
    const int size = settings.beginReadArray("configs");

    saved_configs_.clear();
    for (int i = 0; i < size; ++i) {
        settings.setArrayIndex(i);
        CloudStorageConfig config;
        config.name = settings.value("name").toString();
        config.protocol = settings.value("protocol").toString();
        config.endpoint = settings.value("endpoint").toString();
        config.access_key = settings.value("access_key").toString();
        config.secret_key = settings.value("secret_key").toString();
        config.region = settings.value("region").toString();
        config.bucket = settings.value("bucket").toString();
        saved_configs_.append(config);
    }

    settings.endArray();
    settings.endGroup();
    refresh_saved_configs();
    show_empty_state();
}

void CloudPage::refresh_saved_configs()
{
    if (!saved_configs_layout_) {
        return;
    }

    while (auto* item = saved_configs_layout_->takeAt(0)) {
        if (auto* widget = item->widget()) {
            delete widget;
        }
        delete item;
    }

    for (int i = 0; i < saved_configs_.size(); ++i) {
        const CloudStorageConfig config = saved_configs_.at(i);
        auto* card = new QFrame(saved_configs_container_);
        card->setObjectName("summaryCard");
        card->setFixedHeight(136);
        card->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        elevation::apply(card, elevation::Level::Card);

        auto* card_layout = new QVBoxLayout(card);
        card_layout->setContentsMargins(14, 12, 14, 12);
        card_layout->setSpacing(6);

        auto* header = new QHBoxLayout();
        auto* icon_plate = new QFrame(card);
        icon_plate->setObjectName("cloudNodeIcon");
        icon_plate->setFixedSize(36, 36);
        auto* icon_layout = new QHBoxLayout(icon_plate);
        icon_layout->setContentsMargins(0, 0, 0, 0);
        icon_layout->setAlignment(Qt::AlignCenter);
        auto* icon = new QLabel(icon_plate);
        const bool network_storage =
            config.protocol == QLatin1String("webdav") ||
            config.protocol == QLatin1String("smb") ||
            config.protocol == QLatin1String("sftp");
        icon->setPixmap(icons::themed(
            network_storage ? icons::Id::FolderOpen : icons::Id::Cloud,
            icons::ColorRole::Accent).pixmap(18, 18));
        icon_layout->addWidget(icon);
        header->addWidget(icon_plate);

        auto* identity = new QVBoxLayout();
        identity->setSpacing(2);
        auto* name = new ui::ElidedLabel(config.name, card);
        name->setObjectName("workspaceStrong");
        identity->addWidget(name);
        const QUrl endpoint_url = QUrl::fromUserInput(config.endpoint);
        const QString endpoint_summary = config.region.isEmpty()
            ? endpoint_url.host()
            : config.region;
        auto* endpoint = new ui::ElidedLabel(
            QStringLiteral("%1 · %2")
                .arg(config.protocol.toUpper(),
                     endpoint_summary.isEmpty() ? config.endpoint : endpoint_summary),
            card);
        endpoint->setObjectName("cardInfoLabel");
        endpoint->setToolTip(config.endpoint);
        endpoint->setTextInteractionFlags(Qt::TextSelectableByMouse);
        identity->addWidget(endpoint);
        header->addLayout(identity, 1);
        const bool connected = storage_service_->is_connected(config.name);
        auto* connection_label = new QLabel(
            connected ? tr("已连接") : tr("已保存"), card);
        connection_label->setObjectName("cloudConnectionStatus");
        connection_label->setProperty("connected", connected);
        connection_label->setFixedHeight(22);
        connection_label->setAlignment(Qt::AlignCenter);
        header->addWidget(connection_label);
        card_layout->addLayout(header);

        auto* capabilities = new QHBoxLayout();
        capabilities->setSpacing(6);
        auto* protocol_tag = new QLabel(config.protocol.toUpper(), card);
        protocol_tag->setObjectName("cloudCapabilityTag");
        capabilities->addWidget(protocol_tag);
        if (connected && storage_service_->upload_supported(config.name)) {
            auto* access_tag = new QLabel(tr("读写"), card);
            access_tag->setObjectName("cloudCapabilityTag");
            capabilities->addWidget(access_tag);
        }
        capabilities->addStretch(1);
        card_layout->addLayout(capabilities);

        auto* actions = new QHBoxLayout();
        auto* open_button = new QPushButton(
            connected ? tr("浏览文件") : tr("连接"), card);
        open_button->setObjectName("downloadBatchButton");
        open_button->setCursor(Qt::PointingHandCursor);
        actions->addWidget(open_button);
        if (connected) {
            actions->addStretch(1);
            auto* disconnect_button = new QPushButton(tr("断开"), card);
            disconnect_button->setObjectName("quietAction");
            disconnect_button->setCursor(Qt::PointingHandCursor);
            actions->addWidget(disconnect_button);
            connect(disconnect_button, &QPushButton::clicked, this,
                    [this, config]() {
                        storage_service_->disconnect_storage(config.name);
                    });
        } else {
            actions->addStretch(1);
        }
        card_layout->addLayout(actions);
        connect(open_button, &QPushButton::clicked, this, [this, config]() {
            if (storage_service_->is_connected(config.name)) {
                current_config_ = config;
                current_config_name_ = config.name;
                on_storage_connected(config.name);
            } else {
                open_storage_config(config);
            }
        });

        saved_configs_layout_->addWidget(card, i / 3, i % 3, Qt::AlignTop);
    }

    reflow_saved_configs();
    saved_configs_scroll_->setVisible(!saved_configs_.isEmpty());
    if (back_to_nodes_button_) {
        back_to_nodes_button_->setVisible(!saved_configs_.isEmpty());
    }
}

void CloudPage::reflow_saved_configs()
{
    const int width = saved_configs_scroll_->viewport()->width();
    if (width <= 0) {
        return;
    }

    constexpr int card_min_width = 250;
    constexpr int gap = 12;
    constexpr int horizontal_padding = 8;
    const int columns = std::clamp(
        (width - horizontal_padding + gap) / (card_min_width + gap), 1, 3);
    const int available = width - horizontal_padding - (columns - 1) * gap;

    QList<QWidget*> cards;
    cards.reserve(saved_configs_layout_->count());
    while (auto* item = saved_configs_layout_->takeAt(0)) {
        if (auto* card = item->widget()) {
            cards.append(card);
        }
        delete item;
    }

    for (int column = 0; column < 3; ++column) {
        saved_configs_layout_->setColumnStretch(column, column < columns ? 1 : 0);
    }
    for (int index = 0; index < cards.size(); ++index) {
        const int column = index % columns;
        const int row = index / columns;
        const int card_width = available / columns + (column < available % columns ? 1 : 0);
        cards.at(index)->setFixedWidth(card_width);
        saved_configs_layout_->addWidget(cards.at(index), row, column, Qt::AlignTop);
    }
}

bool CloudPage::eventFilter(QObject* watched, QEvent* event)
{
    if (saved_configs_scroll_ && watched == saved_configs_scroll_->viewport() &&
        event->type() == QEvent::Resize) {
        reflow_saved_configs();
    }
    return QWidget::eventFilter(watched, event);
}

void CloudPage::persist_configs()
{
    QSettings settings;
    settings.beginGroup("CloudStorage");
    settings.beginWriteArray("configs", saved_configs_.size());

    for (int i = 0; i < saved_configs_.size(); ++i) {
        const auto& config = saved_configs_.at(i);
        settings.setArrayIndex(i);
        settings.setValue("name", config.name);
        settings.setValue("protocol", config.protocol);
        settings.setValue("endpoint", config.endpoint);
        settings.setValue("access_key", config.access_key);
        settings.setValue("secret_key", config.secret_key);
        settings.setValue("region", config.region);
        settings.setValue("bucket", config.bucket);
    }

    settings.endArray();
    settings.endGroup();
}

void CloudPage::show_file_properties(int row)
{
    if (row < 0 || row >= file_table_->rowCount()) {
        return;
    }

    // 获取文件信息
    auto* name_item = file_table_->item(row, kFileColumnName);
    auto* size_item = file_table_->item(row, kFileColumnSize);
    auto* date_item = file_table_->item(row, kFileColumnModified);

    if (!name_item) {
        return;
    }

    QString name = name_item->text();
    QString size = size_item ? size_item->text() : "-";
    QString date = date_item ? date_item->text() : "-";
    const QString raw_type = name_item->data(kFileTypeRole).toString();
    const QString type = raw_type == "directory" ? tr("文件夹") : raw_type;

    // 判断是文件还是文件夹
    bool is_folder = (raw_type == "directory");

    // 构建属性信息
    QString info;
    info += "<table border='0' cellpadding='2' cellspacing='0'>";
    info += "<tr><td colspan='2'><b>" + tr("名称") + ":</b></td></tr>";
    info += "<tr><td width='20'></td><td>" + name + "</td></tr>";
    info += "<tr><td colspan='2'>&nbsp;</td></tr>";

    info += "<tr><td colspan='2'><b>" + tr("类型") + ":</b></td></tr>";
    info += "<tr><td width='20'></td><td>" + type + "</td></tr>";
    info += "<tr><td colspan='2'>&nbsp;</td></tr>";

    info += "<tr><td colspan='2'><b>" + tr("大小") + ":</b></td></tr>";
    info += "<tr><td width='20'></td><td>" + (is_folder ? tr("（文件夹）") : size) + "</td></tr>";
    info += "<tr><td colspan='2'>&nbsp;</td></tr>";

    info += "<tr><td colspan='2'><b>" + tr("修改时间") + ":</b></td></tr>";
    info += "<tr><td width='20'></td><td>" + date + "</td></tr>";
    info += "<tr><td colspan='2'>&nbsp;</td></tr>";

    info += "<tr><td colspan='2'><b>" + tr("位置") + ":</b></td></tr>";
    info += "<tr><td width='20'></td><td>" + current_path_ + "</td></tr>";

    info += "</table>";

    // 创建对话框
    QMessageBox msg_box(this);
    msg_box.setWindowTitle(tr("属性"));
    msg_box.setText(name);
    msg_box.setInformativeText(info);
    msg_box.setTextFormat(Qt::RichText);

    // 设置图标
    if (is_folder) {
        msg_box.setIconPixmap(icons::themed(icons::Id::Folder, icons::ColorRole::TextSecondary)
                                  .pixmap(48, 48));
    } else {
        msg_box.setIconPixmap(icons::themed(icons::Id::File, icons::ColorRole::TextSecondary)
                                  .pixmap(48, 48));
    }

    msg_box.exec();
}

void CloudPage::rename_item(int row)
{
    if (!is_connected_ || current_config_name_.isEmpty()) {
        return;
    }

    if (row < 0 || row >= file_table_->rowCount()) {
        return;
    }

    auto* name_item = file_table_->item(row, kFileColumnName);
    if (!name_item) {
        return;
    }

    const QString old_name = name_item->text();

    // 获取新名称
    bool ok = false;
    QString new_name = QInputDialog::getText(
        this,
        tr("重命名"),
        tr("输入新名称:"),
        QLineEdit::Normal,
        old_name,
        &ok
    );

    if (!ok || new_name.isEmpty() || new_name == old_name) {
        return;
    }

    // 验证新名称
    if (new_name.contains('/') || new_name.contains('\\') || new_name.contains(':')) {
        QMessageBox::warning(this, tr("名称无效"),
            tr("名称不能包含特殊字符: / \\ :"));
        return;
    }

    // 构建旧路径和新路径
    QString old_path = current_path_;
    if (!old_path.endsWith("/")) {
        old_path += "/";
    }
    old_path += old_name;

    QString new_path = current_path_;
    if (!new_path.endsWith("/")) {
        new_path += "/";
    }
    new_path += new_name;

    // 调用重命名 API
    if (storage_service_->rename_resource(current_config_name_, old_path, new_path)) {
        status_label_->setText(tr("已将「%1」重命名为「%2」。").arg(old_name, new_name));
        refresh_directory();
    } else {
        QMessageBox::warning(this, tr("重命名失败"),
            tr("重命名「%1」为「%2」失败。").arg(old_name, new_name));
    }
}

// ============================================================================
// StorageService 回调实现
// ============================================================================

void CloudPage::on_storage_connected(const QString& config_name) {
    is_connected_ = true;
    current_path_ = "/";
    // 当前连接以信号携带的配置为准（注入式连接/换连场景下面板变量
    // 是旧值——挂起上传的 upload_supported 查询按「本次连接」判定；
    // 面板路径两者同值，行为不变）
    current_config_name_ = config_name;
    set_browse_scope();
    QTimer::singleShot(0, this, [this]() { refresh_saved_configs(); });

    // 更新UI状态
    connect_button_->setEnabled(false);
    disconnect_button_->setEnabled(true);
    up_button_->setEnabled(true);
    home_button_->setEnabled(true);
    refresh_button_->setEnabled(true);
    upload_button_->setEnabled(storage_service_->upload_supported(config_name));
    download_button_->setEnabled(true);
    new_folder_button_->setEnabled(true);
    delete_button_->setEnabled(true);

    connection_status_label_->setText(tr("已连接"));

    // 切换到浏览器面板
    show_browser_panel();

    // 加载根目录内容
    storage_service_->list_directory(config_name, "/", nullptr);

    show_pending_upload();
}

void CloudPage::on_storage_disconnected(const QString& config_name) {
    (void)config_name;
    is_connected_ = false;
    QTimer::singleShot(0, this, [this]() { refresh_saved_configs(); });

    // 更新UI状态
    connect_button_->setEnabled(true);
    disconnect_button_->setEnabled(false);
    up_button_->setEnabled(false);
    home_button_->setEnabled(false);
    refresh_button_->setEnabled(false);
    upload_button_->setEnabled(false);
    download_button_->setEnabled(false);
    new_folder_button_->setEnabled(false);
    delete_button_->setEnabled(false);

    connection_status_label_->setText(tr("未连接"));

    file_table_->setRowCount(0);
    current_path_edit_->clear();
    set_browse_scope();

    // 返回空状态
    show_empty_state();
}

void CloudPage::on_storage_error(const QString& config_name, const QString& message) {
    (void)config_name;
    status_label_->setText(tr("错误: %1").arg(message));
    QMessageBox::warning(this, tr("存储错误"), message);
}

void CloudPage::on_directory_loaded(const QString& config_name, const QString& path,
                                     const QList<RemoteResourceInfo>& resources) {
    if (!is_connected_ || config_name != current_config_name_ || path != current_path_) {
        return;
    }
    update_file_list_with_data(resources);
    if (!pending_search_focus_path_.isEmpty()) {
        for (int row = 0; row < file_table_->rowCount(); ++row) {
            auto* item = file_table_->item(row, kFileColumnName);
            if (item && item->data(Qt::UserRole).toString() == pending_search_focus_path_) {
                file_table_->setCurrentCell(row, 0);
                file_table_->selectRow(row);
                file_table_->scrollToItem(item);
                break;
            }
        }
        pending_search_focus_path_.clear();
    }
    show_pending_upload();
}

} // namespace falcon::desktop
