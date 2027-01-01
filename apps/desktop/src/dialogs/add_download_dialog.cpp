/**
 * @file add_download_dialog.cpp
 * @brief Add download dialog implementation
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "add_download_dialog.hpp"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QFileDialog>
#include <QGroupBox>
#include <QDialogButtonBox>
#include <QStyle>
#include <QDir>
#include <QFrame>
#include <QGuiApplication>
#include <QScreen>
#include <QScrollArea>
#include <QToolButton>

namespace falcon::desktop {

//==============================================================================
// Constructor / Destructor
//==============================================================================

AddDownloadDialog::AddDownloadDialog(const UrlInfo& url_info, QWidget* parent)
    : QDialog(parent)
    , url_info_(url_info)
    , url_label_(nullptr)
    , url_edit_(nullptr)
    , protocol_label_(nullptr)
    , file_name_edit_(nullptr)
    , save_path_edit_(nullptr)
    , browse_button_(nullptr)
    , connections_spin_(nullptr)
    , seed_ratio_spin_(nullptr)
    , seed_time_spin_(nullptr)
    , user_agent_edit_(nullptr)
    , referrer_edit_(nullptr)
    , cookies_edit_(nullptr)
    , start_button_(nullptr)
    , cancel_button_(nullptr)
{
    setup_ui();
    setWindowTitle(tr("新建下载"));
    setModal(true);

    const QScreen* screen = parentWidget() ? parentWidget()->screen()
                                           : QGuiApplication::primaryScreen();
    if (screen) {
        const int max_height = qMax(0, screen->availableGeometry().height() - 32);
        setMaximumHeight(max_height);
        resize(560, qMin(preferred_height_ > 0 ? preferred_height_ : 450,
                         max_height));
    } else {
        resize(560, 450);
    }
}

void AddDownloadDialog::enable_batch()
{
    batch_button_->show();
}

void AddDownloadDialog::set_default_save_path(const QString& path)
{
    if (save_path_edit_ && !path.trimmed().isEmpty()) {
        save_path_edit_->setText(path.trimmed());
    }
}

void AddDownloadDialog::set_default_connections(int count)
{
    if (connections_spin_) {
        connections_spin_->setValue(count);
        advanced_baseline_ = current_advanced_options();
        refresh_advanced_toggle();
    }
}

void AddDownloadDialog::set_seed_defaults(double ratio, std::size_t minutes)
{
    if (seed_ratio_spin_) {
        seed_ratio_spin_->setValue(ratio < 0.0 ? 1.0 : ratio);
    }
    if (seed_time_spin_) {
        seed_time_spin_->setValue(
            static_cast<int>(minutes > 525600 ? 525600 : minutes));
    }
    advanced_baseline_ = current_advanced_options();
    refresh_advanced_toggle();
}

//==============================================================================
// Getters
//==============================================================================

QString AddDownloadDialog::get_url() const
{
    return url_edit_->text();
}

QString AddDownloadDialog::get_save_path() const
{
    return save_path_edit_->text();
}

QString AddDownloadDialog::get_file_name() const
{
    return file_name_edit_->text();
}

int AddDownloadDialog::get_connections() const
{
    return connections_spin_->value();
}

QString AddDownloadDialog::get_user_agent() const
{
    return user_agent_edit_ ? user_agent_edit_->text().trimmed() : QString();
}

double AddDownloadDialog::get_seed_ratio() const
{
    // spinbox 范围非负；防御性钳 0（负值视为「下完即停」语义）
    const double v = seed_ratio_spin_ ? seed_ratio_spin_->value() : 1.0;
    return v < 0.0 ? 0.0 : v;
}

std::size_t AddDownloadDialog::get_seed_time_minutes() const
{
    const int v = seed_time_spin_ ? seed_time_spin_->value() : 0;
    return v > 0 ? static_cast<std::size_t>(v) : 0;
}

QString AddDownloadDialog::get_referrer() const
{
    return referrer_edit_ ? referrer_edit_->text().trimmed() : QString();
}

QString AddDownloadDialog::get_cookies() const
{
    return cookies_edit_ ? cookies_edit_->toPlainText().trimmed() : QString();
}

void AddDownloadDialog::set_request_referrer(const QString& referrer)
{
    if (referrer_edit_) {
        referrer_edit_->setText(referrer);
        advanced_baseline_ = current_advanced_options();
        refresh_advanced_toggle();
    }
}

void AddDownloadDialog::set_request_user_agent(const QString& user_agent)
{
    if (!user_agent_edit_) {
        return;
    }

    const QString trimmed = user_agent.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    user_agent_edit_->setText(trimmed);
    advanced_baseline_ = current_advanced_options();
    refresh_advanced_toggle();
}

void AddDownloadDialog::set_request_cookies(const QString& cookies)
{
    if (!cookies_edit_) {
        return;
    }
    cookies_edit_->setPlainText(cookies);
    advanced_baseline_ = current_advanced_options();
    refresh_advanced_toggle();
}

download_dialog_policy::AdvancedOptions AddDownloadDialog::current_advanced_options() const
{
    download_dialog_policy::AdvancedOptions options;
    if (connections_spin_) options.connections = connections_spin_->value();
    if (seed_ratio_spin_) options.seed_ratio = seed_ratio_spin_->value();
    if (seed_time_spin_) options.seed_time_minutes = seed_time_spin_->value();
    if (user_agent_edit_) options.user_agent = user_agent_edit_->text().toStdString();
    if (referrer_edit_) options.referrer = referrer_edit_->text().toStdString();
    if (cookies_edit_) options.cookies = cookies_edit_->toPlainText().toStdString();
    return options;
}

void AddDownloadDialog::refresh_advanced_toggle()
{
    if (!advanced_toggle_) return;
    const int changed = download_dialog_policy::changed_count(
        current_advanced_options(), advanced_baseline_);
    advanced_toggle_->setText(QString::fromStdString(
        download_dialog_policy::advanced_toggle_label(changed)));
}

//==============================================================================
// Private Slots
//==============================================================================

void AddDownloadDialog::browse_directory()
{
    QString dir = QFileDialog::getExistingDirectory(
        this,
        tr("选择保存目录"),
        save_path_edit_->text(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks
    );

    if (!dir.isEmpty()) {
        save_path_edit_->setText(dir);
    }
}

void AddDownloadDialog::start_download()
{
    // Validate inputs:URL 非空且可解析(新任务模式用户手输,格式非法
    // 不放行;解析过的只读路径重解析无损——thunder/magnet 解码态仍合法)
    if (!UrlDetector::parse_url(url_edit_->text()).is_valid) {
        url_edit_->setFocus();
        return;
    }

    if (file_name_edit_->text().isEmpty()) {
        file_name_edit_->setFocus();
        return;
    }

    if (save_path_edit_->text().isEmpty()) {
        save_path_edit_->setFocus();
        return;
    }

    accept();
}

void AddDownloadDialog::cancel_dialog()
{
    reject();
}

//==============================================================================
// Private Methods
//==============================================================================

void AddDownloadDialog::setup_ui()
{
    auto* main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(18, 18, 18, 18);
    main_layout->setSpacing(14);

    auto* scroll_area = new QScrollArea(this);
    scroll_area->setWidgetResizable(true);
    scroll_area->setFrameShape(QFrame::NoFrame);
    scroll_area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto* content = new QWidget(scroll_area);
    auto* content_layout = new QVBoxLayout(content);
    content_layout->setContentsMargins(0, 0, 0, 0);
    content_layout->setSpacing(14);
    content_layout->addWidget(create_page_hero());
    content_layout->addWidget(create_url_section_widget());
    content_layout->addWidget(create_file_section_widget());
    content_layout->addWidget(create_options_section_widget());
    content_layout->addStretch();
    scroll_area->setWidget(content);

    main_layout->addWidget(scroll_area, 1);
    QLayout* button_layout = create_button_layout();
    main_layout->addLayout(button_layout);

    // 完整高度 = 内容布局 + 主布局边距/间距 + 页脚按钮；屏幕装不下时
    // 只压缩滚动区，页脚仍保持固定高度可见
    // QSS 只在部件 polish 后计入度量（实测 QGroupBox 未润色 hint 91、
    // 润色后渲染盒 115）：先对整棵子树 ensurePolished 再测量，否则
    // preferred_height_ 偏小，弹层一打开就进滚动态、尾部字段被裁。
    // 高度取 sizeHint 与 minimumSizeHint 的较大者——QGroupBox 的
    // sizeHint 不含 QSS 内边距，minimumSizeHint（布局逐级汇总）才含；
    // QScrollArea 也按后者决定是否出滚动条，用它才是无裁切真实高度
    for (QWidget* child : findChildren<QWidget*>()) {
        child->ensurePolished();
    }
    const QMargins margins = main_layout->contentsMargins();
    preferred_height_ =
        qMax(content->sizeHint().height(),
             content->minimumSizeHint().height()) +
        margins.top() + margins.bottom() + main_layout->spacing() +
        button_layout->sizeHint().height();
}

QWidget* AddDownloadDialog::create_page_hero()
{
    auto* hero = new QWidget(this);
    hero->setObjectName("addDownloadHeader");

    auto* layout = new QVBoxLayout(hero);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(3);

    auto* title = new QLabel(tr("新建下载"), hero);
    title->setObjectName("pageTitle");
    auto* row = new QHBoxLayout;
    row->addWidget(title, 1);
    batch_button_ = new QPushButton(tr("批量添加"), hero);
    batch_button_->setObjectName("batchAddButton");
    batch_button_->setAutoDefault(false);
    batch_button_->hide();
    row->addWidget(batch_button_);
    connect(batch_button_, &QPushButton::clicked, this, [this] { done(BatchRequested); });
    layout->addLayout(row);

    auto* desc = new QLabel(tr("粘贴下载地址或磁力链接，确认保存位置。"), hero);
    desc->setObjectName("cardInfoLabel");
    desc->setWordWrap(true);
    layout->addWidget(desc);

    return hero;
}

QWidget* AddDownloadDialog::create_url_section_widget()
{
    auto* group = new QGroupBox(tr("下载链接"), this);

    auto* layout = new QVBoxLayout(group);
    layout->setSpacing(12);

    // Protocol label
    protocol_label_ = new QLabel(
        tr("协议：%1").arg(UrlDetector::get_protocol_name(url_info_.protocol)),
        this
    );
    layout->addWidget(protocol_label_);

    // URL input:解析过的 URL(剪贴板/IPC 直达)只读展示;新建任务入口
    // (url_info 无效)允许用户直接输入,协议标签与文件名随输入联动
    url_edit_ = new QLineEdit(url_info_.decoded_url, this);
    if (url_info_.is_valid) {
        url_edit_->setReadOnly(true);
    } else {
        connect(url_edit_, &QLineEdit::textEdited,
                this, &AddDownloadDialog::on_url_edited);
    }
    layout->addWidget(url_edit_);

    return group;
}

void AddDownloadDialog::on_url_edited(const QString& text)
{
    const UrlInfo parsed = UrlDetector::parse_url(text);
    protocol_label_->setText(tr("协议：%1")
        .arg(UrlDetector::get_protocol_name(parsed.protocol)));

    // 文件名未被手改时随 URL 自动推断(末段路径;magnet 等无文件名
    // 形态推断为空则保留现状,由 start_download 校验兜底)
    if (!file_name_edited_ && parsed.is_valid && !parsed.file_name.isEmpty()) {
        file_name_edit_->setText(parsed.file_name);
    }
}

QWidget* AddDownloadDialog::create_file_section_widget()
{
    auto* group = new QGroupBox(tr("保存"), this);

    auto* layout = new QFormLayout(group);
    layout->setSpacing(12);
    layout->setLabelAlignment(Qt::AlignRight);
    layout->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);

    // File name
    auto* file_label = new QLabel(tr("文件名："), this);
    file_name_edit_ = new QLineEdit(url_info_.file_name, this);
    connect(file_name_edit_, &QLineEdit::textEdited, this, [this] {
        file_name_edited_ = true;
    });
    layout->addRow(file_label, file_name_edit_);

    // Save path
    auto* path_label = new QLabel(tr("保存路径："), this);

    auto* path_layout = new QHBoxLayout();
    path_layout->setSpacing(8);
    save_path_edit_ = new QLineEdit(QDir::homePath() + "/Downloads", this);
    path_layout->addWidget(save_path_edit_, 1);

    browse_button_ = new QPushButton(tr("浏览…"), this);
    browse_button_->setObjectName("smButton");
    browse_button_->setCursor(Qt::PointingHandCursor);
    connect(browse_button_, &QPushButton::clicked, this, &AddDownloadDialog::browse_directory);
    path_layout->addWidget(browse_button_);

    layout->addRow(path_label, path_layout);

    return group;
}

QWidget* AddDownloadDialog::create_options_section_widget()
{
    auto* group = new QWidget(this);
    group->setObjectName("advancedOptions");

    auto* layout = new QVBoxLayout(group);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto* toggle = new QToolButton(group);
    advanced_toggle_ = toggle;
    toggle->setObjectName("advancedOptionsToggle");
    toggle->setText(tr("高级选项"));
    toggle->setCheckable(true);
    toggle->setChecked(false);
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setArrowType(Qt::RightArrow);
    toggle->setCursor(Qt::PointingHandCursor);
    layout->addWidget(toggle, 0, Qt::AlignLeft);

    auto* fields = new QWidget(group);
    fields->setObjectName("advancedOptionsFields");
    auto* form = new QFormLayout(fields);
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(12);
    form->setLabelAlignment(Qt::AlignRight);
    fields->hide();
    layout->addWidget(fields);
    connect(toggle, &QToolButton::toggled, fields, &QWidget::setVisible);
    connect(toggle, &QToolButton::toggled, toggle, [toggle](bool expanded) {
        toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    });

    // Connections
    auto* conn_label = new QLabel(tr("连接数："), this);
    connections_spin_ = new QSpinBox(this);
    connections_spin_->setRange(1, 16);
    connections_spin_->setValue(4);
    form->addRow(conn_label, connections_spin_);

    // 做种策略（BitTorrent；aria2 seed-ratio / seed-time 同语义）
    auto* seed_ratio_label = new QLabel(tr("做种份额比："), this);
    seed_ratio_spin_ = new QDoubleSpinBox(this);
    seed_ratio_spin_->setRange(0.0, 999.0);
    seed_ratio_spin_->setSingleStep(0.05);
    seed_ratio_spin_->setDecimals(2);
    seed_ratio_spin_->setValue(1.0);
    seed_ratio_spin_->setToolTip(
        tr("上传量达到下载量的该倍数后停止做种；0 = 不按份额停止"));
    form->addRow(seed_ratio_label, seed_ratio_spin_);

    auto* seed_time_label = new QLabel(tr("做种时长："), this);
    seed_time_spin_ = new QSpinBox(this);
    seed_time_spin_->setRange(0, 525600);
    seed_time_spin_->setValue(0);
    seed_time_spin_->setSuffix(tr(" 分钟"));
    seed_time_spin_->setSpecialValueText(tr("不限时"));
    seed_time_spin_->setToolTip(
        tr("下载完成后持续做种的最长时间；0 = 不限时"));
    form->addRow(seed_time_label, seed_time_spin_);

    // User agent：原型是纯输入框（value="Falcon/1.0"），不挂预设下拉
    // （UI-RD-002 差异 44）
    auto* ua_label = new QLabel(tr("User Agent："), this);
    user_agent_edit_ = new QLineEdit(QStringLiteral("Falcon/1.0"), this);
    form->addRow(ua_label, user_agent_edit_);

    // Referrer
    auto* ref_label = new QLabel(tr("Referer："), this);
    referrer_edit_ = new QLineEdit(this);
    referrer_edit_->setPlaceholderText("https://example.com/");
    form->addRow(ref_label, referrer_edit_);

    // Cookies
    auto* cookie_label = new QLabel(tr("Cookies："), this);
    cookies_edit_ = new QPlainTextEdit(this);
    cookies_edit_->setPlaceholderText("name=value; ...");
    cookies_edit_->setMaximumBlockCount(50);
    cookies_edit_->setFixedHeight(72);
    form->addRow(cookie_label, cookies_edit_);

    // UI-UX-005：收起时按实际改动项数提示，不把默认值当成已改
    advanced_baseline_ = current_advanced_options();
    refresh_advanced_toggle();
    connect(connections_spin_, qOverload<int>(&QSpinBox::valueChanged),
            this, &AddDownloadDialog::refresh_advanced_toggle);
    connect(seed_ratio_spin_, qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, &AddDownloadDialog::refresh_advanced_toggle);
    connect(seed_time_spin_, qOverload<int>(&QSpinBox::valueChanged),
            this, &AddDownloadDialog::refresh_advanced_toggle);
    connect(user_agent_edit_, &QLineEdit::textChanged,
            this, &AddDownloadDialog::refresh_advanced_toggle);
    connect(referrer_edit_, &QLineEdit::textChanged,
            this, &AddDownloadDialog::refresh_advanced_toggle);
    connect(cookies_edit_, &QPlainTextEdit::textChanged,
            this, &AddDownloadDialog::refresh_advanced_toggle);

    return group;
}

QLayout* AddDownloadDialog::create_button_layout()
{
    auto* layout = new QHBoxLayout();
    layout->setSpacing(12);

    layout->addStretch();

    cancel_button_ = new QPushButton(tr("取消"), this);
    // 原型 .btn 是描边中性钮:不带 objectName 落默认 QPushButton 规则
    // (surface 底 + divider 描边);toolButton 是无边框文本钮形态,不匹配
    cancel_button_->setObjectName("cancelButton");
    cancel_button_->setCursor(Qt::PointingHandCursor);
    cancel_button_->setMinimumWidth(100);
    connect(cancel_button_, &QPushButton::clicked, this, &AddDownloadDialog::cancel_dialog);
    layout->addWidget(cancel_button_);

    start_button_ = new QPushButton(tr("开始下载"), this);
    start_button_->setObjectName("primaryButton");
    start_button_->setCursor(Qt::PointingHandCursor);
    start_button_->setMinimumWidth(100);
    start_button_->setDefault(true);
    connect(start_button_, &QPushButton::clicked, this, &AddDownloadDialog::start_download);
    layout->addWidget(start_button_);

    return layout;
}

} // namespace falcon::desktop
