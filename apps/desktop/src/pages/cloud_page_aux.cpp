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
    elevation::apply(empty_state_widget_, elevation::Level::Popover);
    auto* layout = new QVBoxLayout(empty_state_widget_);
    layout->setAlignment(Qt::AlignCenter);
    layout->setSpacing(24);

    // 云盘图标(主题感知 SVG,40px 停在 72px 图标盘上;盘底走 QSS
    // {{accent_soft}} 自动换色;icon pixmap 为渲染快照,与页内既有图标
    // 同口径,主题切换经下一轮刷新重建)
    empty_state_icon_ = new QLabel(empty_state_widget_);
    empty_state_icon_->setObjectName("emptyStateGlyph");
    empty_state_icon_->setFixedSize(72, 72);
    empty_state_icon_->setPixmap(
        icons::themed(icons::Id::Cloud, icons::ColorRole::Accent).pixmap(40, 40));
    empty_state_icon_->setAlignment(Qt::AlignCenter);
    layout->addWidget(empty_state_icon_, 0, Qt::AlignHCenter);

    // 提示文本(字号/字重由 QSS #emptyStateTitle 统一管控)
    auto* title_label = new QLabel(tr("尚未配置云存储"), empty_state_widget_);
    title_label->setObjectName("emptyStateTitle");
    title_label->setAlignment(Qt::AlignCenter);
    empty_state_title_ = title_label;
    layout->addWidget(title_label, 0, Qt::AlignHCenter);

    auto* desc_label = new QLabel(tr("添加云存储配置后即可浏览与管理远端文件。"), empty_state_widget_);
    desc_label->setObjectName("emptyStateBody");
    desc_label->setAlignment(Qt::AlignCenter);
    desc_label->setWordWrap(true);
    empty_state_desc_ = desc_label;
    desc_label->setMinimumSize(320, 40);
    layout->addWidget(desc_label, 0, Qt::AlignHCenter);

    saved_configs_scroll_ = new QScrollArea(empty_state_widget_);
    saved_configs_scroll_->setObjectName("gridScrollArea");
    saved_configs_scroll_->setFrameShape(QFrame::NoFrame);
    saved_configs_scroll_->setWidgetResizable(true);
    saved_configs_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    saved_configs_scroll_->setMaximumHeight(240);
    saved_configs_container_ = new QWidget(saved_configs_scroll_);
    saved_configs_layout_ = new QGridLayout(saved_configs_container_);
    saved_configs_layout_->setContentsMargins(4, 4, 4, 4);
    saved_configs_layout_->setHorizontalSpacing(12);
    saved_configs_layout_->setVerticalSpacing(12);
    saved_configs_layout_->setColumnStretch(0, 1);
    saved_configs_layout_->setColumnStretch(1, 1);
    saved_configs_scroll_->setWidget(saved_configs_container_);
    saved_configs_scroll_->hide();
    layout->addWidget(saved_configs_scroll_);

    layout->addSpacing(16);

    // 添加配置按钮(accent 实底主按钮;图标随 AccentText 保证实底上可读)
    empty_state_add_button_ = new QPushButton(tr("添加云存储"), empty_state_widget_);
    empty_state_add_button_->setObjectName("primaryButton");
    empty_state_add_button_->setIcon(
        icons::themed(icons::Id::FolderPlus, icons::ColorRole::AccentText));
    empty_state_add_button_->setCursor(Qt::PointingHandCursor);
    empty_state_add_button_->setMinimumWidth(200);
    connect(empty_state_add_button_, &QPushButton::clicked, this, [this]() {
        show_config_panel();
    });
    layout->addWidget(empty_state_add_button_, 0, Qt::AlignHCenter);

    layout->addStretch();
}

void CloudPage::show_empty_state()
{
    stacked_widget_->setCurrentWidget(empty_state_widget_);
}

void CloudPage::show_config_panel()
{
    stacked_widget_->setCurrentWidget(splitter_);
    // 默认显示左侧配置面板
    left_panel_->show();
    right_panel_->hide();
}

void CloudPage::show_browser_panel()
{
    stacked_widget_->setCurrentWidget(splitter_);
    // 显示完整界面
    left_panel_->show();
    right_panel_->show();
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
        card->setMinimumHeight(112);
        elevation::apply(card, elevation::Level::Card);

        auto* card_layout = new QVBoxLayout(card);
        card_layout->setContentsMargins(14, 12, 14, 12);
        card_layout->setSpacing(6);

        auto* header = new QHBoxLayout();
        auto* icon = new QLabel(card);
        icon->setPixmap(icons::themed(icons::Id::Cloud, icons::ColorRole::Accent)
                            .pixmap(18, 18));
        auto* name = new QLabel(config.name, card);
        name->setObjectName("sectionTitle");
        header->addWidget(icon);
        header->addWidget(name, 1);
        auto* saved_label = new QLabel(tr("已保存"), card);
        saved_label->setObjectName("cardInfoLabel");
        header->addWidget(saved_label);
        card_layout->addLayout(header);

        auto* endpoint = new QLabel(
            QStringLiteral("%1 · %2")
                .arg(config.protocol.toUpper(), config.endpoint),
            card);
        endpoint->setObjectName("cardInfoLabel");
        endpoint->setTextInteractionFlags(Qt::TextSelectableByMouse);
        card_layout->addWidget(endpoint);

        auto* actions = new QHBoxLayout();
        actions->addStretch();
        auto* connect_button = new QPushButton(tr("连接"), card);
        connect_button->setObjectName("primaryButton");
        connect_button->setCursor(Qt::PointingHandCursor);
        actions->addWidget(connect_button);
        card_layout->addLayout(actions);
        connect(connect_button, &QPushButton::clicked, this,
                [this, config]() { open_storage_config(config); });

        saved_configs_layout_->addWidget(card, i / 2, i % 2);
    }

    const bool has_saved_configs = !saved_configs_.isEmpty();
    empty_state_icon_->setVisible(!has_saved_configs);
    empty_state_title_->setText(has_saved_configs ? tr("已保存的云存储")
                                                  : tr("尚未配置云存储"));
    empty_state_desc_->setText(
        has_saved_configs
            ? tr("选择一个存储节点连接并浏览远端文件。")
            : tr("添加云存储配置后即可浏览与管理远端文件。"));
    saved_configs_scroll_->setVisible(has_saved_configs);
    empty_state_add_button_->setVisible(!has_saved_configs);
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
    auto* name_item = file_table_->item(row, 0);
    auto* size_item = file_table_->item(row, 1);
    auto* date_item = file_table_->item(row, 2);
    auto* type_item = file_table_->item(row, 3);

    if (!name_item) {
        return;
    }

    QString name = name_item->text();
    QString size = size_item ? size_item->text() : "-";
    QString date = date_item ? date_item->text() : "-";
    QString type = type_item ? type_item->text() : "-";

    // 判断是文件还是文件夹
    bool is_folder = (type == tr("文件夹"));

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

    auto* name_item = file_table_->item(row, 0);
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
            auto* item = file_table_->item(row, 0);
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
