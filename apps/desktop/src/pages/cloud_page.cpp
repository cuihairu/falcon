/**
 * @file cloud_page.cpp
 * @brief 云盘资源浏览页面实现
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "cloud_page.hpp"
#include "../services/storage_service.hpp"
#include "../utils/elevation.hpp"
#include "../utils/icon_utils.hpp"
#include "../utils/format_utils.hpp"
#include "../widgets/ui_components.hpp"
#include <falcon/storage/resource_browser.hpp>
#include <falcon/storage/storage_presets.hpp>

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QFileDialog>
#include <QMessageBox>
#include <QMenu>
#include <QPointer>
#include <QStyle>
#include <QFileInfo>
#include <QDir>
#include <QSettings>

namespace falcon::desktop {


CloudPage::CloudPage(QWidget* parent)
    : CloudPage(parent, {}) {}

CloudPage::CloudPage(QWidget* parent, QSharedPointer<StorageService> storage_service)
    : QWidget(parent)
    , empty_state_widget_(nullptr)
    , stacked_widget_(nullptr)
    , left_panel_(nullptr)
    , right_panel_(nullptr)
    , storage_service_(storage_service ? storage_service
                                       : QSharedPointer<StorageService>(new StorageService(this))) {
    setup_ui();
    load_configs();  // 加载已保存的配置

    // 连接 StorageService 信号
    connect(storage_service_.get(), &StorageService::connected,
            this, &CloudPage::on_storage_connected);
    connect(storage_service_.get(), &StorageService::disconnected,
            this, &CloudPage::on_storage_disconnected);
    connect(storage_service_.get(), &StorageService::error,
            this, &CloudPage::on_storage_error);
    connect(storage_service_.get(), &StorageService::directory_loaded,
            this, &CloudPage::on_directory_loaded);

    // 连接下载请求信号到主窗口（假设主窗口会处理）
    connect(storage_service_.get(), &StorageService::download_requested,
            this, [this](const QString& url, const QString& local_path) {
                emit download_requested(url, local_path);
            });
}

CloudPage::~CloudPage()
{
    if (remote_search_cancel_) remote_search_cancel_->store(true);
}

QList<RemoteResourceInfo> CloudPage::search_loaded_entries(const QString& keyword) const
{
    QList<RemoteResourceInfo> matches;
    const QString needle = keyword.trimmed();
    if (!is_connected_ || needle.isEmpty() || !file_table_) {
        return matches;
    }
    if (remote_search_complete_ && remote_search_keyword_ == needle) {
        return remote_search_results_;
    }
    for (int row = 0; row < file_table_->rowCount(); ++row) {
        const auto* item = file_table_->item(row, kFileColumnName);
        if (item && (item->text().contains(needle, Qt::CaseInsensitive) ||
                     item->data(Qt::UserRole).toString().contains(needle,
                                                                  Qt::CaseInsensitive))) {
            RemoteResourceInfo entry;
            entry.name = item->text();
            entry.path = item->data(Qt::UserRole).toString();
            if (entry.path.isEmpty()) {
                entry.path = QDir::cleanPath(current_path_ + QLatin1Char('/') + entry.name);
            }
            entry.type = item->data(Qt::UserRole + 1).toString();
            entry.size = item->data(Qt::UserRole + 2).toLongLong();
            matches.append(entry);
        }
    }
    return matches;
}

void CloudPage::search_remote_tree(const QString& keyword)
{
    const QString needle = keyword.trimmed();
    if (needle.isEmpty()) {
        return;
    }
    cancel_remote_search();
    const quint64 generation = remote_search_generation_;
    remote_search_keyword_ = needle;
    remote_search_results_.clear();
    remote_search_complete_ = false;

    if (!is_connected_ || current_config_name_.isEmpty()) {
        emit remote_search_finished(needle, false,
                                   tr("请先连接云盘，再搜索远端目录。"));
        return;
    }

    status_label_->setText(tr("正在搜索已连接云盘，目录较多时需要一些时间…"));
    const QPointer<CloudPage> page_guard(this);
    remote_search_cancel_ = storage_service_->search_directory_tree(
        current_config_name_, QStringLiteral("/"), needle,
        [page_guard, generation, needle](const QList<RemoteResourceInfo>& results,
                                         bool truncated, const QString& error) {
            if (!page_guard) return;
            QMetaObject::invokeMethod(
                page_guard.data(),
                [page_guard, generation, needle, results, truncated, error]() {
                    if (!page_guard ||
                        page_guard->remote_search_generation_ != generation) {
                        return;
                    }
                    page_guard->remote_search_results_ = results;
                    page_guard->remote_search_complete_ = true;
                    page_guard->status_label_->setText(
                        error.isEmpty()
                            ? QObject::tr("云盘搜索完成：找到 %1 项%2")
                                  .arg(results.size())
                                  .arg(truncated ? QObject::tr("（搜索范围或结果显示已达上限）")
                                                 : QString())
                            : QObject::tr("云盘搜索完成，但部分目录不可访问。"));
                    emit page_guard->remote_search_finished(needle, truncated, error);
                },
                Qt::QueuedConnection);
        });
}

void CloudPage::cancel_remote_search()
{
    ++remote_search_generation_;
    if (remote_search_cancel_) remote_search_cancel_->store(true);
    remote_search_complete_ = false;
}

void CloudPage::focus_search_result(const QString& path)
{
    if (!is_connected_ || path.isEmpty()) return;
    pending_search_focus_path_ = path;
    QString parent_path = QFileInfo(path).path();
    if (parent_path.isEmpty()) parent_path = QStringLiteral("/");
    update_file_list(QDir::cleanPath(parent_path));
}

void CloudPage::setup_ui()
{
    auto* main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(24, 22, 24, 24);
    main_layout->setSpacing(14);

    // 页面 hero(标题 + 描述,与其余页面同一套 #downloadHero 结构)
    auto* hero = new QWidget(this);
    hero->setObjectName("cloudPageHeader");
    auto* hero_layout = new QHBoxLayout(hero);
    hero_layout->setContentsMargins(0, 0, 0, 0);
    hero_layout->setSpacing(14);
    auto* hero_text = new QVBoxLayout();
    hero_text->setSpacing(0);

    auto* hero_title = new QLabel(tr("云盘空间"), hero);
    hero_title->setObjectName("pageTitle");
    hero_text->addWidget(hero_title);

    hero->setFixedHeight(42);
    hero_layout->addLayout(hero_text, 1);
    auto* add_storage = new QPushButton(tr("添加云存储"), hero);
    add_storage->setObjectName("primaryButton");
    add_storage->setIcon(icons::themed(icons::Id::Plus, icons::ColorRole::AccentText));
    connect(add_storage, &QPushButton::clicked, this, &CloudPage::show_config_panel);
    hero_layout->addWidget(add_storage);

    main_layout->addWidget(hero);

    // 创建堆叠窗口用于视图切换
    stacked_widget_ = new QStackedWidget(this);

    // 创建空状态视图
    create_empty_state();
    stacked_widget_->addWidget(empty_state_widget_);

    // 创建左侧面板（存储配置）
    create_storage_selector();
    stacked_widget_->addWidget(left_panel_);

    // 创建右侧面板（文件浏览器）
    create_file_browser();
    right_panel_->hide();

    saved_configs_page_ = new QWidget(stacked_widget_);
    saved_configs_page_layout_ = new QVBoxLayout(saved_configs_page_);
    saved_configs_page_layout_->setContentsMargins(0, 0, 0, 0);
    saved_configs_page_layout_->setSpacing(12);
    saved_configs_page_layout_->setAlignment(Qt::AlignTop);
    saved_configs_scroll_ = new QScrollArea(saved_configs_page_);
    saved_configs_scroll_->setObjectName("gridScrollArea");
    saved_configs_scroll_->setFrameShape(QFrame::NoFrame);
    saved_configs_scroll_->setWidgetResizable(true);
    saved_configs_scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    saved_configs_scroll_->setMaximumHeight(176);
    saved_configs_scroll_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    saved_configs_scroll_->viewport()->installEventFilter(this);
    saved_configs_container_ = new QWidget(saved_configs_scroll_);
    saved_configs_layout_ = new QGridLayout(saved_configs_container_);
    saved_configs_layout_->setContentsMargins(4, 4, 4, 4);
    saved_configs_layout_->setHorizontalSpacing(12);
    saved_configs_layout_->setVerticalSpacing(12);
    saved_configs_scroll_->setWidget(saved_configs_container_);
    saved_configs_page_layout_->addWidget(saved_configs_scroll_);
    right_panel_->setParent(saved_configs_page_);
    saved_configs_page_layout_->addWidget(right_panel_, 1);
    stacked_widget_->addWidget(saved_configs_page_);

    main_layout->addWidget(stacked_widget_, 1);

    // 初始显示空状态
    show_empty_state();
}

void CloudPage::create_storage_selector()
{
    left_panel_ = new QWidget(this);
    auto* page_layout = new QVBoxLayout(left_panel_);
    page_layout->setContentsMargins(0, 0, 0, 0);
    auto* form_card = new QFrame(left_panel_);
    form_card->setObjectName("summaryCard");
    form_card->setFixedWidth(700);
    elevation::apply(form_card, elevation::Level::Card);
    page_layout->addWidget(form_card, 0, Qt::AlignHCenter | Qt::AlignTop);
    page_layout->addStretch(1);

    auto* layout = new QVBoxLayout(form_card);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(12);

    // Title and node-list return action.
    auto* title_row = new QHBoxLayout();
    auto* title_label = new QLabel(tr("存储配置"), left_panel_);
    title_label->setObjectName("sectionTitle");
    title_row->addWidget(title_label, 1);
    back_to_nodes_button_ = new QPushButton(tr("返回节点"), left_panel_);
    back_to_nodes_button_->setObjectName("secondaryButton");
    back_to_nodes_button_->hide();
    connect(back_to_nodes_button_, &QPushButton::clicked,
            this, &CloudPage::show_empty_state);
    title_row->addWidget(back_to_nodes_button_);
    layout->addLayout(title_row);

    // 连接预设（厂商模板一键回填；首项为自定义）
    auto* preset_layout = new QHBoxLayout();
    auto* preset_label = new QLabel(tr("预设:"), left_panel_);
    preset_label->setFixedWidth(120);
    preset_combo_ = new QComboBox(left_panel_);
    preset_combo_->addItem(tr("自定义（手填全部字段）"), QString());
    QString last_category;
    for (const auto& preset : falcon::storage_presets()) {
        const QString category =
            preset.category == "s3" ? tr("对象存储") : tr("网盘");
        if (category != last_category) {
            preset_combo_->insertSeparator(preset_combo_->count());
            last_category = category;
        }
        preset_combo_->addItem(QString("%1 · %2").arg(category,
                                  QString::fromStdString(preset.display_name)),
                               QString::fromStdString(preset.id));
    }
    connect(preset_combo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &CloudPage::apply_preset);
    preset_layout->addWidget(preset_label);
    preset_layout->addWidget(preset_combo_);
    layout->addLayout(preset_layout);

    // 存储类型选择
    auto* type_layout = new QHBoxLayout();
    auto* type_label = new QLabel(tr("类型:"), left_panel_);
    type_label->setFixedWidth(120);
    storage_type_combo_ = new QComboBox(left_panel_);
    for (const auto& browser : falcon::BrowserFactory::available_browsers()) {
        storage_type_combo_->addItem(
            QString::fromStdString(browser.display_name),
            QString::fromStdString(browser.protocol));
    }
    type_layout->addWidget(type_label);
    type_layout->addWidget(storage_type_combo_);
    layout->addLayout(type_layout);

    // 端点
    auto* endpoint_layout = new QHBoxLayout();
    auto* endpoint_label = new QLabel(tr("Endpoint:"), left_panel_);
    endpoint_label->setFixedWidth(120);
    endpoint_edit_ = new QLineEdit(left_panel_);
    endpoint_edit_->setPlaceholderText("s3.amazonaws.com");
    endpoint_layout->addWidget(endpoint_label);
    endpoint_layout->addWidget(endpoint_edit_);
    layout->addLayout(endpoint_layout);

    // 预设说明（所选厂商的鉴权形态/边界一句话）
    preset_hint_label_ = new QLabel(left_panel_);
    preset_hint_label_->setWordWrap(true);
    preset_hint_label_->setObjectName("heroDescription");
    layout->addWidget(preset_hint_label_);

    // 访问密钥
    auto* access_key_layout = new QHBoxLayout();
    auto* access_key_label = new QLabel("Access Key:", left_panel_);
    access_key_label->setFixedWidth(120);
    access_key_edit_ = new QLineEdit(left_panel_);
    access_key_edit_->setEchoMode(QLineEdit::Password);
    access_key_layout->addWidget(access_key_label);
    access_key_layout->addWidget(access_key_edit_);
    layout->addLayout(access_key_layout);

    // 密钥
    auto* secret_key_layout = new QHBoxLayout();
    auto* secret_key_label = new QLabel("Secret Key:", left_panel_);
    secret_key_label->setFixedWidth(120);
    secret_key_edit_ = new QLineEdit(left_panel_);
    secret_key_edit_->setEchoMode(QLineEdit::Password);
    secret_key_layout->addWidget(secret_key_label);
    secret_key_layout->addWidget(secret_key_edit_);
    layout->addLayout(secret_key_layout);

    // 区域
    auto* region_layout = new QHBoxLayout();
    auto* region_label = new QLabel(tr("区域:"), left_panel_);
    region_label->setFixedWidth(120);
    region_edit_ = new QLineEdit(left_panel_);
    region_edit_->setPlaceholderText("us-east-1");
    region_layout->addWidget(region_label);
    region_layout->addWidget(region_edit_);
    layout->addLayout(region_layout);

    // 存储桶
    auto* bucket_layout = new QHBoxLayout();
    auto* bucket_label = new QLabel(tr("Bucket:"), left_panel_);
    bucket_label->setFixedWidth(120);
    bucket_edit_ = new QLineEdit(left_panel_);
    bucket_layout->addWidget(bucket_label);
    bucket_layout->addWidget(bucket_edit_);
    layout->addLayout(bucket_layout);

    connect_button_ = new QPushButton(tr("连接"), left_panel_);
    connect_button_->setIcon(icons::themed(icons::Id::CheckCircle, icons::ColorRole::Accent));
    connect_button_->setCursor(Qt::PointingHandCursor);
    disconnect_button_ = new QPushButton(tr("断开"), left_panel_);
    disconnect_button_->setEnabled(false);
    disconnect_button_->setIcon(icons::themed(icons::Id::X, icons::ColorRole::TextSecondary));
    disconnect_button_->setCursor(Qt::PointingHandCursor);
    save_config_button_ = new QPushButton(tr("保存配置"), left_panel_);
    save_config_button_->setObjectName("primaryButton");
    save_config_button_->setIcon(icons::themed(icons::Id::File, icons::ColorRole::TextSecondary));
    save_config_button_->setCursor(Qt::PointingHandCursor);
    auto* actions_layout = new QHBoxLayout();
    actions_layout->addStretch(1);
    actions_layout->addWidget(connect_button_);
    actions_layout->addWidget(disconnect_button_);
    actions_layout->addWidget(save_config_button_);
    layout->addLayout(actions_layout);

    // 连接信号
    connect(connect_button_, &QPushButton::clicked, this, &CloudPage::connect_to_storage);
    connect(disconnect_button_, &QPushButton::clicked, this, &CloudPage::disconnect_storage);
    connect(save_config_button_, &QPushButton::clicked, this, &CloudPage::save_config);

    // 连接状态
    connection_status_label_ = new QLabel(tr("未连接"), left_panel_);
    connection_status_label_->setObjectName("cardInfoLabel");
    layout->addWidget(connection_status_label_);
    apply_preset(preset_combo_->currentIndex());
}

void CloudPage::open_preset(const QString& id)
{
    const int index = preset_combo_->findData(id);
    if (index < 0) return;
    if (index != preset_combo_->currentIndex()) {
        access_key_edit_->clear();
        secret_key_edit_->clear();
        preset_combo_->setCurrentIndex(index);
    }
    show_config_panel();
}

void CloudPage::apply_preset(int index)
{
    const QString preset_id = preset_combo_->itemData(index).toString();
    if (preset_id.isEmpty()) {
        const int s3_index = storage_type_combo_->findData(QStringLiteral("s3"));
        if (s3_index >= 0) {
            storage_type_combo_->setCurrentIndex(s3_index);
        }
        // Restore the default S3 placeholders and generic hint.
        endpoint_edit_->setPlaceholderText("s3.amazonaws.com");
        region_edit_->setPlaceholderText("us-east-1");
        access_key_edit_->setPlaceholderText(QString());
        secret_key_edit_->setPlaceholderText(QString());
        preset_hint_label_->setText(
            tr("手动填写端点、密钥与区域；类型决定底层协议客户端。"));
        return;
    }

    const auto* preset =
        falcon::find_storage_preset(preset_id.toStdString());
    if (!preset) {
        return;
    }

    // 类型跟随预设（工厂协议键）
    const QString protocol =
        QString::fromStdString(preset->browser_protocol);
    const int type_index = storage_type_combo_->findData(protocol);
    if (type_index >= 0) {
        storage_type_combo_->setCurrentIndex(type_index);
    }

    // 端点/区域模板回填（<...> 占位段由用户替换）
    endpoint_edit_->setText(
        QString::fromStdString(preset->endpoint_template));
    endpoint_edit_->setPlaceholderText(
        preset->endpoint_template.empty()
            ? tr("自定义端点，如 http://nas:9000")
            : QString::fromStdString(preset->endpoint_template));
    region_edit_->setText(
        QString::fromStdString(preset->region_default));

    // 凭据字段占位按预设提示（S3：Access/Secret；网盘：用户名/密码）
    if (preset->category == "webdav") {
        access_key_edit_->setPlaceholderText(
            QString::fromStdString(preset->username_hint));
        secret_key_edit_->setPlaceholderText(tr("密码 / 应用密码"));
    } else {
        access_key_edit_->setPlaceholderText(
            QString::fromStdString(preset->username_hint));
        secret_key_edit_->setPlaceholderText(tr("Secret Access Key"));
    }

    preset_hint_label_->setText(
        QString::fromStdString(preset->description));
}

void CloudPage::create_file_browser()
{
    right_panel_ = new QWidget(this);
    auto* layout = new QVBoxLayout(right_panel_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    // 工具栏
    auto* toolbar = create_toolbar();
    layout->addWidget(toolbar);

    // 路径栏
    auto* path_layout = new QHBoxLayout();
    auto* path_label = new QLabel(tr("路径:"), right_panel_);
    current_path_edit_ = new QLineEdit(right_panel_);
    current_path_edit_->setReadOnly(true);
    current_path_edit_->setText("/");
    path_layout->addWidget(path_label);
    path_layout->addWidget(current_path_edit_);
    layout->addLayout(path_layout);

    // Browse scope heading: the <h3 id="cloudScope"> the prototype puts above
    // the file table, reusing the app's existing section title style.
    scope_label_ = new QLabel(right_panel_);
    scope_label_->setObjectName("sectionTitle");
    layout->addWidget(scope_label_);
    set_browse_scope();

    // 文件列表
    file_table_ = new QTableWidget(right_panel_);
    file_table_->setColumnCount(kFileColumnCount);
    // 与下载/发现/回收站同款 #taskTable 卡面：原型 cloud 屏文件表也包在
    // .table-wrap（白卡 + 描边 + 11px 圆角）里；无 objectName 时走通用
    // QTableWidget 规则=透明无描边，文件表裸贴在页面底色上。
    file_table_->setObjectName("taskTable");
    file_table_->setHorizontalHeaderLabels({
        tr("文件名"), tr("大小"), tr("存储位置"), tr("上传时间"), tr("操作")
    });

    file_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    file_table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    file_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    file_table_->horizontalHeader()->setStretchLastSection(false);
    file_table_->setContextMenuPolicy(Qt::CustomContextMenu);

    // 设置列宽（列序与表头一致：文件名/大小/存储位置/上传时间/操作）
    file_table_->setColumnWidth(kFileColumnName, 300);      // 文件名
    file_table_->setColumnWidth(kFileColumnSize, 100);      // 大小
    file_table_->setColumnWidth(kFileColumnLocation, 180);  // 存储位置
    file_table_->setColumnWidth(kFileColumnModified, 150);  // Upload time
    file_table_->setColumnWidth(kFileColumnAction, 120);    // Action

    layout->addWidget(file_table_);

    // 状态栏
    create_status_bar();
    layout->addWidget(status_label_);

    // 连接信号
    connect(file_table_, &QTableWidget::cellDoubleClicked, this, &CloudPage::enter_directory);
    connect(file_table_, &QTableWidget::customContextMenuRequested, this, &CloudPage::show_context_menu);
}

QWidget* CloudPage::create_toolbar()
{
    auto* toolbar = new QWidget(right_panel_);
    auto* layout = new QHBoxLayout(toolbar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 导航按钮
    up_button_ = new QPushButton(tr("上级"), toolbar);
    up_button_->setEnabled(false);
    up_button_->setIcon(icons::themed(icons::Id::ArrowUp, icons::ColorRole::TextSecondary));
    up_button_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(up_button_);

    home_button_ = new QPushButton(tr("根目录"), toolbar);
    home_button_->setEnabled(false);
    home_button_->setIcon(icons::themed(icons::Id::Folder, icons::ColorRole::TextSecondary));
    home_button_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(home_button_);

    refresh_button_ = new QPushButton(tr("刷新"), toolbar);
    refresh_button_->setEnabled(false);
    refresh_button_->setIcon(icons::themed(icons::Id::Refresh, icons::ColorRole::TextSecondary));
    refresh_button_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(refresh_button_);

    layout->addStretch();

    // 操作按钮
    upload_button_ = new QPushButton(tr("上传"), toolbar);
    upload_button_->setEnabled(false);
    upload_button_->setIcon(icons::themed(icons::Id::Upload, icons::ColorRole::TextSecondary));
    upload_button_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(upload_button_);

    download_button_ = new QPushButton(tr("下载"), toolbar);
    download_button_->setEnabled(false);
    download_button_->setIcon(icons::themed(icons::Id::Download, icons::ColorRole::TextSecondary));
    download_button_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(download_button_);

    new_folder_button_ = new QPushButton(tr("新建文件夹"), toolbar);
    new_folder_button_->setEnabled(false);
    new_folder_button_->setIcon(icons::themed(icons::Id::FolderPlus, icons::ColorRole::TextSecondary));
    new_folder_button_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(new_folder_button_);

    delete_button_ = new QPushButton(tr("删除"), toolbar);
    delete_button_->setEnabled(false);
    delete_button_->setIcon(icons::themed(icons::Id::Trash, icons::ColorRole::TextSecondary));
    delete_button_->setCursor(Qt::PointingHandCursor);
    layout->addWidget(delete_button_);

    // 连接信号
    connect(up_button_, &QPushButton::clicked, this, &CloudPage::go_up);
    connect(home_button_, &QPushButton::clicked, this, &CloudPage::go_home);
    connect(refresh_button_, &QPushButton::clicked, this, &CloudPage::refresh_directory);
    connect(upload_button_, &QPushButton::clicked, this, &CloudPage::upload_file);
    connect(download_button_, &QPushButton::clicked, this, &CloudPage::download_file);
    connect(new_folder_button_, &QPushButton::clicked, this, &CloudPage::create_folder);
    connect(delete_button_, &QPushButton::clicked, this, &CloudPage::delete_selected);

    return toolbar;
}

void CloudPage::create_status_bar()
{
    status_label_ = new QLabel(QString(), right_panel_);
}

void CloudPage::connect_to_storage()
{
    // 收集配置信息
    current_config_.protocol = storage_type_combo_->currentData().toString();
    current_config_.endpoint = endpoint_edit_->text();
    current_config_.access_key = access_key_edit_->text();
    current_config_.secret_key = secret_key_edit_->text();
    current_config_.region = region_edit_->text();
    current_config_.bucket = bucket_edit_->text();

    // 生成配置名称
    const QString protocol_name = storage_type_combo_->currentText();
    current_config_.name = QString("%1 (%2)").arg(protocol_name, current_config_.endpoint);
    current_config_name_ = current_config_.name;
    set_browse_scope();

    // 使用 StorageService 连接
    if (storage_service_->connect_storage(current_config_)) {
        status_label_->setText(tr("连接中..."));
    }
}

void CloudPage::disconnect_storage()
{
    ++remote_search_generation_;
    if (remote_search_cancel_) remote_search_cancel_->store(true);
    remote_search_complete_ = false;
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
    set_browse_scope();

    // 返回空状态
    show_empty_state();
}

void CloudPage::refresh_directory()
{
    if (!is_connected_ || current_config_name_.isEmpty()) {
        return;
    }

    status_label_->setText(tr("加载中..."));

    storage_service_->list_directory(current_config_name_, current_path_, nullptr);
}

void CloudPage::reset_browse_scope()
{
    if (scope_label_) {
        scope_label_->setText(tr("全部存储"));
    }
}

void CloudPage::set_browse_scope()
{
    if (!scope_label_) {
        return;
    }
    if (is_connected_ && !current_config_name_.isEmpty()) {
        scope_label_->setText(
            QStringLiteral("%1 · %2").arg(current_config_name_, current_path_));
    } else {
        reset_browse_scope();
    }
}

void CloudPage::update_file_list(const QString& path)
{
    // 这个方法现在只更新路径，实际数据通过 list_directory 回调获取
    current_path_ = path;
    current_path_edit_->setText(path);
    set_browse_scope();
    refresh_directory();
}

void CloudPage::update_file_list_with_data(const QList<RemoteResourceInfo>& resources)
{
    file_table_->setRowCount(0);

    for (const auto& resource : resources) {
        int row = file_table_->rowCount();
        file_table_->insertRow(row);

        // 名称
        auto* name_item = new QTableWidgetItem(resource.name);
        const QString resource_path = resource.path.isEmpty()
            ? QDir::cleanPath(current_path_ + QLatin1Char('/') + resource.name)
            : resource.path;
        name_item->setData(Qt::UserRole, resource_path);
        name_item->setData(kFileTypeRole, resource.type);
        name_item->setData(Qt::UserRole + 2, resource.size);
        if (resource.type == "directory") {
            name_item->setIcon(icons::themed(icons::Id::Folder, icons::ColorRole::TextSecondary));
        } else {
            name_item->setIcon(icons::themed(icons::Id::File, icons::ColorRole::TextSecondary));
        }
        file_table_->setItem(row, kFileColumnName, name_item);

        // size: non-directory rows formatted in human-readable bytes
        QString size_str = resource.type == "directory"
            ? QStringLiteral("-")
            : fmt::bytes(static_cast<std::uint64_t>(qMax<qint64>(0, resource.size)));
        file_table_->setItem(row, kFileColumnSize, new QTableWidgetItem(size_str));

        // 存储位置：当前连接的配置名（真实数据）
        const QString location = current_config_name_.isEmpty()
                                     ? QStringLiteral("—") : current_config_name_;
        file_table_->setItem(row, kFileColumnLocation, new QTableWidgetItem(location));

        // 上传时间（远端文件时间戳；原型「上传时间」无需 tooltip 兜类型——类型在文件名格数据位）
        file_table_->setItem(row, kFileColumnModified, new QTableWidgetItem(resource.modified_time));

        // action column (UIP-007): non-directory row gets Download to local smButton; click selects row and runs existing download flow
        if (resource.type != "directory") {
            auto* cell = new QWidget(file_table_);
            auto* cell_layout = new QHBoxLayout(cell);
            cell_layout->setContentsMargins(4, 2, 4, 2);
            auto* download_btn = ui::button(tr("下载回本地"), cell, "smButton");
            cell_layout->addWidget(download_btn);
            file_table_->setCellWidget(row, kFileColumnAction, cell);
            connect(download_btn, &QPushButton::clicked, this, [this, row]() {
                file_table_->selectRow(row);
                download_file();
            });
        }
    }

    status_label_->setText(tr("共 %1 项。").arg(resources.size()));
}

void CloudPage::enter_directory(int row)
{
    if (!is_connected_) {
        return;
    }

    auto* name_item = file_table_->item(row, kFileColumnName);
    QString name = name_item->text();

    // 检查是否为文件夹
    if (name_item->data(kFileTypeRole).toString() == "directory") {
        QString new_path = current_path_;
        if (!new_path.endsWith("/")) {
            new_path += "/";
        }
        new_path += name;

        update_file_list(new_path);
    } else {
        // 文件，触发下载
        download_file();
    }
}

void CloudPage::go_up()
{
    if (!is_connected_ || current_path_ == "/") {
        return;
    }

    QString new_path = current_path_;
    qsizetype last_slash = new_path.lastIndexOf('/');
    if (last_slash > 0) {
        new_path = new_path.left(last_slash);
    } else {
        new_path = "/";
    }

    update_file_list(new_path);
}

void CloudPage::go_home()
{
    if (!is_connected_) {
        return;
    }

    update_file_list("/");
}

void CloudPage::download_file()
{
    auto selected = file_table_->selectedItems();
    if (selected.isEmpty()) {
        QMessageBox::warning(this, tr("提示"), tr("请选择要下载的文件。"));
        return;
    }

    int row = selected.first()->row();
    auto* name_item = file_table_->item(row, kFileColumnName);

    if (!name_item) {
        return;
    }

    // 检查是否为文件夹
    if (name_item->data(kFileTypeRole).toString() == "directory") {
        QMessageBox::information(this, tr("提示"), tr("文件夹不能直接下载。"));
        return;
    }

    QString file_name = name_item->text();
    QString remote_path = current_path_;
    if (!remote_path.endsWith("/")) {
        remote_path += "/";
    }
    remote_path += file_name;

    // 选择保存位置
    QString save_path = QFileDialog::getSaveFileName(
        this, tr("保存文件"),
        QDir::homePath() + "/" + file_name,
        tr("所有文件 (*.*)")
    );

    if (save_path.isEmpty()) {
        return;
    }

    // 发起下载请求
    storage_service_->request_download(current_config_name_, remote_path, save_path);

    status_label_->setText(tr("正在下载: %1").arg(file_name));
}

void CloudPage::upload_file()
{
    if (!is_connected_ || current_config_name_.isEmpty()) {
        QMessageBox::warning(this, tr("提示"), tr("尚未连接到任何存储。"));
        return;
    }

    if (!pending_upload_path_.isEmpty()) {
        const auto source = pending_upload_path_;
        const auto destination = current_config_name_;
        const auto directory = current_path_;
        const auto answer = QMessageBox::question(
            this, tr("确认上传"),
            tr("将 %1 上传到 %2 的 %3？同名文件可能被覆盖。\n"
               "选择「否」可清除待上传文件，选择「取消」可返回更改目标。")
                .arg(QFileInfo(source).fileName(), destination, directory),
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, QMessageBox::Cancel);
        if (source != pending_upload_path_ || destination != current_config_name_ ||
            directory != current_path_ || !is_connected_) {
            show_pending_upload();
            return;
        }
        if (answer == QMessageBox::Yes) {
            pending_upload_path_.clear();
            start_upload(source);
        } else if (answer == QMessageBox::No) {
            pending_upload_path_.clear();
            status_label_->clear();
        }
        return;
    }

    QString file_path = QFileDialog::getOpenFileName(
        this, tr("选择要上传的文件"),
        QDir::homePath(),
        tr("所有文件 (*.*)")
    );

    if (file_path.isEmpty()) {
        return;
    }

    start_upload(file_path);
}

void CloudPage::start_upload(const QString& local_path)
{
    if (!is_connected_ || current_config_name_.isEmpty()) {
        return;
    }

    const QFileInfo file_info(local_path);
    QString remote_path = current_path_;
    if (!remote_path.endsWith("/")) {
        remote_path += "/";
    }
    remote_path += file_info.fileName();

    status_label_->setText(tr("正在上传: %1").arg(file_info.fileName()));

    const auto config = current_config_name_;
    const auto directory = current_path_;
    storage_service_->upload_file(config, local_path, remote_path,
        [page = QPointer<CloudPage>(this), config, directory, file_info](bool success, const QString& message) {
            if (!page || !page->is_connected_ || config != page->current_config_name_ ||
                directory != page->current_path_) {
                return;
            }
            if (success) {
                page->status_label_->setText(tr("上传完成: %1").arg(file_info.fileName()));
                page->refresh_directory();
            } else {
                page->status_label_->setText(tr("上传失败: %1").arg(message));
            }
        });
}

void CloudPage::begin_external_upload(const QString& file_path)
{
    if (!QFileInfo(file_path).isFile()) {
        status_label_->setText(tr("找不到可上传的本地文件。"));
        return;
    }
    pending_upload_path_ = file_path;
    show_pending_upload();
}

void CloudPage::open_storage_config(const CloudStorageConfig& config)
{
    // 面板字段按配置回填：用户在浏览器面板所见即本次连接所用配置
    const int protocol_index = storage_type_combo_->findData(config.protocol);
    if (protocol_index >= 0) {
        storage_type_combo_->setCurrentIndex(protocol_index);
    }
    endpoint_edit_->setText(config.endpoint);
    access_key_edit_->setText(config.access_key);
    secret_key_edit_->setText(config.secret_key);
    region_edit_->setText(config.region);
    bucket_edit_->setText(config.bucket);

    current_config_ = config;
    current_config_name_ = config.name;

    // 连接成功回调（on_storage_connected）切浏览器面板并加载根目录；
    // 面板切换不在此处抢跑（与面板路径 connect_to_storage 行为一致）
    if (storage_service_->connect_storage(config)) {
        status_label_->setText(tr("连接中..."));
    }
}

void CloudPage::show_pending_upload()
{
    if (pending_upload_path_.isEmpty()) {
        return;
    }
    if (!is_connected_ || current_config_name_.isEmpty()) {
        status_label_->setText(tr("待上传: %1（连接存储并选择目标目录）")
                                   .arg(QFileInfo(pending_upload_path_).fileName()));
        return;
    }
    if (!storage_service_->upload_supported(current_config_name_)) {
        status_label_->setText(tr("待上传: %1（当前存储不支持上传，请连接 S3/WebDAV）")
                                   .arg(QFileInfo(pending_upload_path_).fileName()));
        return;
    }
    status_label_->setText(tr("待上传: %1（进入目标目录后点击「上传」）")
                               .arg(QFileInfo(pending_upload_path_).fileName()));
}

void CloudPage::delete_selected()
{
    if (!is_connected_ || current_config_name_.isEmpty()) {
        return;
    }

    auto selected = file_table_->selectedItems();
    if (selected.isEmpty()) {
        QMessageBox::warning(this, tr("提示"), tr("请先选择条目。"));
        return;
    }

    int row_count = file_table_->selectedItems().size() / file_table_->columnCount();
    auto reply = QMessageBox::question(
        this, tr("确认删除"),
        tr("确定删除这 %1 项吗?").arg(row_count),
        QMessageBox::Yes | QMessageBox::No
    );

    if (reply != QMessageBox::Yes) {
        return;
    }

    // 获取所有选中行的路径
    QSet<int> rows;
    for (auto* item : selected) {
        rows.insert(item->row());
    }

    // 删除每个选中的项
    for (int row : rows) {
        auto* name_item = file_table_->item(row, kFileColumnName);
        if (!name_item) {
            continue;
        }

        QString name = name_item->text();
        QString remote_path = current_path_;
        if (!remote_path.endsWith("/")) {
            remote_path += "/";
        }
        remote_path += name;

        if (!storage_service_->remove_resource(current_config_name_, remote_path, false)) {
            QMessageBox::warning(this, tr("删除失败"),
                tr("删除失败: %1").arg(name));
        }
    }

    refresh_directory();
}

void CloudPage::create_folder()
{
    if (!is_connected_ || current_config_name_.isEmpty()) {
        return;
    }

    bool ok;
    QString folder_name = QInputDialog::getText(
        this, tr("新建文件夹"),
        tr("文件夹名称:"),
        QLineEdit::Normal,
        "",
        &ok
    );

    if (!ok || folder_name.isEmpty()) {
        return;
    }

    // 验证文件夹名称
    if (folder_name.contains('/') || folder_name.contains('\\')) {
        QMessageBox::warning(this, tr("名称无效"),
            tr("文件夹名称不能包含 '/' 或 '\\'"));
        return;
    }

    QString folder_path = current_path_;
    if (!folder_path.endsWith("/")) {
        folder_path += "/";
    }
    folder_path += folder_name;

    if (storage_service_->create_directory(current_config_name_, folder_path)) {
        status_label_->setText(tr("已创建文件夹: %1").arg(folder_name));
        refresh_directory();
    } else {
        QMessageBox::warning(this, tr("创建失败"),
            tr("创建文件夹失败: %1").arg(folder_name));
    }
}

void CloudPage::show_context_menu(const QPoint& pos)
{
    if (!is_connected_) {
        return;
    }

    QMenu menu(this);

    auto* download_action = menu.addAction(tr("下载"));
    auto* rename_action = menu.addAction(tr("重命名"));
    auto* delete_action = menu.addAction(tr("删除"));
    menu.addSeparator();
    auto* properties_action = menu.addAction(tr("属性"));

    QAction* action = menu.exec(file_table_->mapToGlobal(pos));

    if (action == download_action) {
        download_file();
    } else if (action == rename_action) {
        const auto selected = file_table_->selectedItems();
        if (!selected.isEmpty()) {
            rename_item(selected.first()->row());
        }
    } else if (action == delete_action) {
        delete_selected();
    } else if (action == properties_action) {
        const auto selected = file_table_->selectedItems();
        if (!selected.isEmpty()) {
            show_file_properties(selected.first()->row());
        }
    }
}

} // namespace falcon::desktop
