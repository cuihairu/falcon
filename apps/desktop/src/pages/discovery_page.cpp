#include "widgets/ui_components.hpp"
/**
 * @file discovery_page.cpp
 * @brief 资源发现与搜索页面实现
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "discovery_page.hpp"
#include "../services/search_engine_catalog.hpp"
#include "../services/search_service.hpp"
#include "../utils/icon_utils.hpp"
#include "../utils/elevation.hpp"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QButtonGroup>
#include <QHeaderView>
#include <QResizeEvent>
#include <QMessageBox>
#include <QClipboard>
#include <QDesktopServices>
#include <QUrl>
#include <QMenu>
#include <QProgressBar>
#include <QApplication>
#include <QStringList>
#include <QStyle>
#include <QDialog>
#include <QFormLayout>
#include <QSettings>
#include <QDateTime>

#include <algorithm>
#include <QTimer>

namespace falcon::desktop {

namespace {

// 引擎卡自然高度约 118px（三行：缩写+名称/域名 / 已启用 tag+权重 / 延迟+配置钮，
// 各 12px 内边距 + 8px 行距）。网格行高可被外部布局压扁，展开后卡片内容会
// 重叠（原型 .engine-card 无此约束，QSS 没有 transform 之外的高度保护），
// 与下载页 kEmptyStateMinHeight 同因同果：给足最小高度。
constexpr int kEngineCardMinHeight = 118;

// 原型 .engine-grid：repeat(auto-fill, minmax(170px, 1fr))，gap 10px。
// 列数按「可用宽 + 间距」/「卡最小宽 + 间距」取整，与下载页任务网格同一算法。
constexpr int kEngineCardMinWidth = 170;
// 原型 .engine-detail { padding: 0 14px 14px }：网格左右各让 14px。
constexpr int kEngineDetailHMargin = 14;

constexpr char kSniffSettingsKey[] = "desktop/sniff_resources";

QString sniff_kind(const QString& name)
{
    const auto lower = name.toLower();
    const auto has = [&lower](const QStringList& suffixes) {
        return std::any_of(suffixes.cbegin(), suffixes.cend(),
                           [&lower](const QString& suffix) { return lower.endsWith(suffix); });
    };
    if (has({".mp4", ".mkv", ".webm", ".m3u8", ".mpd"})) return QObject::tr("视频");
    if (has({".mp3", ".m4a", ".flac", ".wav"})) return QObject::tr("音频");
    if (has({".jpg", ".jpeg", ".png", ".gif", ".webp"})) return QObject::tr("图片");
    if (has({".pdf", ".doc", ".docx", ".txt", ".zip"})) return QObject::tr("文档");
    return QObject::tr("其他");
}

QString sniff_row_key(const QVariantMap& entry)
{
    return entry.value(QStringLiteral("url")).toString() + QLatin1Char('|') +
           entry.value(QStringLiteral("source")).toString() + QLatin1Char('|') +
           entry.value(QStringLiteral("time")).toString();
}

QString sniff_row_key(const QTableWidgetItem* item)
{
    if (!item) return {};
    return item->data(Qt::UserRole).toString() + QLatin1Char('|') +
           item->data(Qt::UserRole + 1).toString() + QLatin1Char('|') +
           item->data(Qt::UserRole + 2).toString();
}

} // namespace

DiscoveryPage::DiscoveryPage(QWidget* parent)
    : QWidget(parent)
    , search_bar_(nullptr)
    , filter_bar_(nullptr)
    , search_service_(new SearchService(this)) {
    setup_ui();

    // 首次使用生成全 disabled 的 engines.json 示例模板（已有配置绝不覆盖）；
    // 失败静默——搜索时按无引擎路径收口
    SearchEngineCatalog::ensure_default(SearchEngineCatalog::default_path());

    // 连接 SearchService 信号
    connect(search_service_.get(), &SearchService::search_started,
            this, &DiscoveryPage::on_search_started);
    connect(search_service_.get(), &SearchService::search_finished,
            this, &DiscoveryPage::on_search_finished);
    connect(search_service_.get(), &SearchService::search_error,
            this, &DiscoveryPage::on_search_error);
}

DiscoveryPage::~DiscoveryPage() = default;

void DiscoveryPage::search_keyword(const QString& keyword)
{
    search_input_->setText(keyword.trimmed());
    perform_search();
}

void DiscoveryPage::setup_ui()
{
    auto* main_layout = new QVBoxLayout(this);
    main_layout->setContentsMargins(24, 22, 24, 24);
    main_layout->setSpacing(14);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("discoveryTabs"));

    auto* search_page = new QWidget(tabs_);
    auto* search_layout = new QVBoxLayout(search_page);
    search_layout->setContentsMargins(0, 0, 0, 0);
    search_layout->setSpacing(14);

    search_layout->addWidget(create_page_hero());

    // 搜索输入/排序与大小过滤两行同包在一张卡里（原型 ui-next .section-card：
    // 白底 + 描边 + 卡圆角，两行间距 12px）；控件本身仍分两行构建。
    // 独立 objectName 而非复用 summaryCard：后者带 :hover 提亮，原型
    // section-card 无悬停态，照搬会给整片搜索区制造原型没有的反馈。
    auto* search_card = new QWidget(search_page);
    search_card->setObjectName("searchFilterCard");
    search_card->setAttribute(Qt::WA_StyledBackground, true);
    // 原型 .section-card 带 var(--shadow)；引擎折叠区同一条规则，两卡一致
    elevation::apply(search_card, elevation::Level::Card);
    auto* search_card_layout = new QVBoxLayout(search_card);
    search_card_layout->setContentsMargins(16, 14, 16, 14);
    search_card_layout->setSpacing(12);

    search_bar_ = create_search_bar();
    search_card_layout->addWidget(search_bar_);

    filter_bar_ = create_filter_bar();
    search_card_layout->addWidget(filter_bar_);

    search_layout->addWidget(search_card);

    // 已启用资源站（默认折叠）：原型 ui-next 的引擎折叠区，展示引擎卡与延迟
    engines_section_ = create_engines_section();
    search_layout->addWidget(engines_section_);

    // 创建结果表格
    create_results_table();
    search_layout->addWidget(results_table_);

    // 创建状态栏
    auto* status_bar = create_status_bar();
    search_layout->addWidget(status_bar);

    tabs_->addTab(search_page, tr("资源搜索"));
    sniff_page_ = create_sniff_resources_page();
    tabs_->addTab(sniff_page_, tr("资源嗅探"));
    main_layout->addWidget(tabs_);

    connect(tabs_, &QTabWidget::currentChanged, this,
            [this](int index) {
                if (tabs_->widget(index) == sniff_page_) refresh_sniff_resources();
            });
}

QWidget* DiscoveryPage::create_page_hero()
{
    auto* hero = new QWidget(this);
    hero->setObjectName("discoveryPageHeader");
    hero->setFixedHeight(42);

    auto* layout = new QHBoxLayout(hero);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);

    auto* title = new QLabel(tr("资源发现"), hero);
    title->setObjectName("pageTitle");
    layout->addWidget(title);
    layout->addStretch(1);
    auto* manage = new QPushButton(tr("管理资源站"), hero);
    auto* catalog = new QPushButton(tr("公开资源与用户"), hero);
    catalog->setObjectName("downloadBatchButton");
    connect(catalog, &QPushButton::clicked, this, &DiscoveryPage::catalog_requested);
    layout->insertWidget(1, catalog);
    auto* sniff = new QPushButton(tr("资源嗅探"), hero);
    sniff->setObjectName("downloadBatchButton");
    connect(sniff, &QPushButton::clicked, this, &DiscoveryPage::show_sniff_resources);
    layout->insertWidget(2, sniff);
    manage->setObjectName("downloadBatchButton");
    manage->setCursor(Qt::PointingHandCursor);
    connect(manage, &QPushButton::clicked, this,
            &DiscoveryPage::manage_engines_requested);
    layout->addWidget(manage);

    return hero;
}

void DiscoveryPage::show_sniff_resources()
{
    if (!tabs_ || !sniff_page_) return;
    tabs_->setCurrentWidget(sniff_page_);
    refresh_sniff_resources();
}

QWidget* DiscoveryPage::create_sniff_resources_page()
{
    auto* page = new QWidget(tabs_);
    page->setObjectName(QStringLiteral("sniffResourcesPage"));
    auto* root = new QVBoxLayout(page);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(12);

    auto* hint = new QLabel(tr("浏览器扩展主动发送到 Falcon 的资源会保存在本机。这里的记录不包含 Cookie，也不代表任务已创建。"), page);
    hint->setObjectName(QStringLiteral("sniffHint"));
    hint->setWordWrap(true);
    root->addWidget(hint);

    auto* filters = new QHBoxLayout;
    auto* source = new QLineEdit(page);
    source->setObjectName(QStringLiteral("sniffSourceFilter"));
    source->setPlaceholderText(tr("按来源筛选"));
    auto* type = new QComboBox(page);
    type->setObjectName(QStringLiteral("sniffTypeFilter"));
    type->addItems({tr("全部类型"), tr("视频"), tr("音频"), tr("图片"), tr("文档"), tr("其他")});
    auto* min_size = new QLineEdit(page);
    min_size->setObjectName(QStringLiteral("sniffMinSize"));
    min_size->setPlaceholderText(tr("最小字节数"));
    auto* max_size = new QLineEdit(page);
    max_size->setObjectName(QStringLiteral("sniffMaxSize"));
    max_size->setPlaceholderText(tr("最大字节数"));
    filters->addWidget(source, 1);
    filters->addWidget(type);
    filters->addWidget(min_size);
    filters->addWidget(max_size);
    root->addLayout(filters);

    auto* table = new QTableWidget(page);
    table->setObjectName(QStringLiteral("sniffTable"));
    table->setColumnCount(5);
    table->setHorizontalHeaderLabels({tr("资源"), tr("来源"), tr("类型"), tr("大小"), tr("发现时间")});
    table->horizontalHeader()->setStretchLastSection(true);
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    root->addWidget(table, 1);

    auto* status = new QLabel(page);
    status->setObjectName(QStringLiteral("sniffStatus"));
    root->addWidget(status);

    const auto selected_items = [table]() {
        QList<QTableWidgetItem*> selected;
        for (const auto& index : table->selectionModel()->selectedRows(0)) {
            if (auto* item = table->item(index.row(), 0)) selected.append(item);
        }
        return selected;
    };
    const auto selected_urls = [selected_items]() {
        QStringList urls;
        for (const auto* item : selected_items()) {
            const auto url = item->data(Qt::UserRole).toString();
            if (!url.isEmpty()) urls.append(url);
        }
        return urls;
    };
    const auto selected_keys = [selected_items]() {
        QStringList keys;
        for (const auto* item : selected_items()) keys.append(sniff_row_key(item));
        return keys;
    };

    auto* actions = new QHBoxLayout;
    auto* open = new QPushButton(tr("打开资源"), page);
    open->setObjectName(QStringLiteral("sniffOpenButton"));
    auto* retry = new QPushButton(tr("重试选中项"), page);
    retry->setObjectName(QStringLiteral("sniffRetryButton"));
    auto* remove = new QPushButton(tr("清理选中项"), page);
    remove->setObjectName(QStringLiteral("sniffRemoveButton"));
    auto* clear_history = new QPushButton(tr("清空记录"), page);
    clear_history->setObjectName(QStringLiteral("sniffClearButton"));
    connect(open, &QPushButton::clicked, page, [selected_urls]() {
        const auto urls = selected_urls();
        if (!urls.isEmpty()) QDesktopServices::openUrl(QUrl(urls.first()));
    });
    connect(retry, &QPushButton::clicked, page, [this, selected_urls, status]() {
        const auto urls = selected_urls();
        for (const auto& url : urls) emit direct_download_requested(url, true);
        status->setText(tr("已重新发送 %1 项到下载").arg(urls.size()));
    });
    connect(remove, &QPushButton::clicked, page, [this, selected_keys, status]() {
        const auto keys = selected_keys();
        if (keys.isEmpty()) return;
        QSettings settings;
        QVariantList kept;
        for (const auto& value : settings.value(QLatin1String(kSniffSettingsKey)).toList()) {
            if (!keys.contains(sniff_row_key(value.toMap()))) kept.append(value);
        }
        settings.setValue(QLatin1String(kSniffSettingsKey), kept);
        status->setText(tr("已清理 %1 条记录").arg(keys.size()));
        refresh_sniff_resources();
    });
    connect(clear_history, &QPushButton::clicked, page, [this, status]() {
        QSettings().remove(QLatin1String(kSniffSettingsKey));
        status->setText(tr("已清空资源嗅探记录"));
        refresh_sniff_resources();
    });
    actions->addWidget(open);
    actions->addWidget(retry);
    actions->addWidget(remove);
    actions->addWidget(clear_history);
    actions->addStretch();
    root->addLayout(actions);

    connect(source, &QLineEdit::textChanged, this,
            [this](const QString&) { refresh_sniff_resources(); });
    connect(type, &QComboBox::currentTextChanged, this,
            [this](const QString&) { refresh_sniff_resources(); });
    connect(min_size, &QLineEdit::textChanged, this,
            [this](const QString&) { refresh_sniff_resources(); });
    connect(max_size, &QLineEdit::textChanged, this,
            [this](const QString&) { refresh_sniff_resources(); });

    refresh_sniff_resources();
    return page;
}

void DiscoveryPage::refresh_sniff_resources()
{
    auto* table = findChild<QTableWidget*>(QStringLiteral("sniffTable"));
    auto* status = findChild<QLabel*>(QStringLiteral("sniffStatus"));
    if (!table) return;

    const auto source = findChild<QLineEdit*>(QStringLiteral("sniffSourceFilter"));
    const auto type = findChild<QComboBox*>(QStringLiteral("sniffTypeFilter"));
    const auto min_size = findChild<QLineEdit*>(QStringLiteral("sniffMinSize"));
    const auto max_size = findChild<QLineEdit*>(QStringLiteral("sniffMaxSize"));
    const auto rows = QSettings().value(QLatin1String(kSniffSettingsKey)).toList();
    const auto source_text = source ? source->text().trimmed() : QString();
    const auto type_text = type ? type->currentText() : QString();
    bool min_ok = false;
    bool max_ok = false;
    const auto min = min_size ? min_size->text().toLongLong(&min_ok) : 0;
    const auto max = max_size ? max_size->text().toLongLong(&max_ok) : 0;

    table->setRowCount(0);
    for (const auto& value : rows) {
        const auto entry = value.toMap();
        const auto url = entry.value(QStringLiteral("url")).toString();
        const auto name = entry.value(QStringLiteral("filename")).toString().isEmpty()
            ? url : entry.value(QStringLiteral("filename")).toString();
        const auto kind = sniff_kind(name);
        const auto size = entry.value(QStringLiteral("size")).toLongLong();
        const auto origin = entry.value(QStringLiteral("source")).toString();
        const auto when = entry.value(QStringLiteral("time")).toString();
        if (!source_text.isEmpty() && !origin.contains(source_text, Qt::CaseInsensitive)) continue;
        if (!type_text.isEmpty() && type->currentIndex() > 0 && type_text != kind) continue;
        if (min_ok && (size < 0 || size < min)) continue;
        if (max_ok && (size < 0 || size > max)) continue;

        const int row = table->rowCount();
        table->insertRow(row);
        auto* resource_item = new QTableWidgetItem(name);
        resource_item->setData(Qt::UserRole, url);
        resource_item->setData(Qt::UserRole + 1, origin);
        resource_item->setData(Qt::UserRole + 2, when);
        table->setItem(row, 0, resource_item);
        table->setItem(row, 1, new QTableWidgetItem(origin));
        table->setItem(row, 2, new QTableWidgetItem(kind));
        table->setItem(row, 3, new QTableWidgetItem(size < 0 ? tr("未知") : QString::number(size)));
        table->setItem(row, 4, new QTableWidgetItem(when));
    }
    if (status) status->setText(tr("共 %1 条记录，显示 %2 条").arg(rows.size()).arg(table->rowCount()));
}

QWidget* DiscoveryPage::create_search_bar()
{
    auto* search_bar = new QWidget(this);
    auto* layout = new QHBoxLayout(search_bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 搜索输入框
    search_input_ = new QLineEdit(search_bar);
    search_input_->setPlaceholderText(tr("输入关键词、片名、文件名或资源描述"));
    search_input_->setMinimumWidth(150);
    search_input_->setObjectName("downloadFilter");
    search_input_->setFixedHeight(32);
    layout->addWidget(search_input_, 1);

    search_button_ = new QPushButton(tr("搜索资源站"), search_bar);
    search_button_->setCursor(Qt::PointingHandCursor);
    search_button_->setObjectName("primaryButton");
    layout->addWidget(search_button_);

    clear_button_ = new QPushButton(tr("清空"), search_bar);
    clear_button_->setCursor(Qt::PointingHandCursor);
    clear_button_->setObjectName("quietAction");
    layout->addWidget(clear_button_);

    // 排序方式：原型 .segmented 为并列分段（非下拉）。model 保留全部 4 项——
    // 原型分段只画了相关度/大小/时间三项，做种是生产多出的排序维度，
    // 不为对齐原型而丢功能，项数差异另行登记。
    sort_combo_ = new QComboBox(search_bar);
    sort_combo_->addItem(tr("相关度"), "relevance");
    sort_combo_->addItem(tr("大小"), "size");
    sort_combo_->addItem(tr("时间"), "date");
    sort_combo_->addItem(tr("做种"), "seeders");
    // 不在布局里的子控件父窗显示时仍会浮在 (0,0)，必须显式隐藏。
    sort_combo_->hide();
    layout->addWidget(make_segmented(sort_combo_,
                                    {tr("相关度"), tr("大小"), tr("时间"), tr("做种")}));

    // 连接信号
    connect(search_button_, &QPushButton::clicked, this, &DiscoveryPage::perform_search);
    connect(clear_button_, &QPushButton::clicked, this, &DiscoveryPage::clear_search);
    connect(search_input_, &QLineEdit::returnPressed, this, &DiscoveryPage::perform_search);

    return search_bar;
}

QWidget* DiscoveryPage::create_filter_bar()
{
    auto* filter_bar = new QWidget(this);
    auto* layout = new QHBoxLayout(filter_bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    // 大小过滤
    auto* size_label = new QLabel(tr("大小："), filter_bar);
    layout->addWidget(size_label);

    min_size_edit_ = new QLineEdit(filter_bar);
    min_size_edit_->setPlaceholderText(tr("最小"));
    min_size_edit_->setMaximumWidth(180);
    min_size_edit_->setFixedHeight(32);
    min_size_edit_->setObjectName("downloadFilter");
    layout->addWidget(min_size_edit_);

    // 原型连接符是长破折号，不是 ASCII 连字符。
    auto* to_label = new QLabel(tr("—"), filter_bar);
    layout->addWidget(to_label);

    max_size_edit_ = new QLineEdit(filter_bar);
    max_size_edit_->setPlaceholderText(tr("最大"));
    max_size_edit_->setMaximumWidth(180);
    max_size_edit_->setFixedHeight(32);
    max_size_edit_->setObjectName("downloadFilter");
    layout->addWidget(max_size_edit_);

    size_filter_ = new QComboBox(filter_bar);
    size_filter_->addItem(tr("MB"), "mb");
    size_filter_->addItem(tr("GB"), "gb");
    size_filter_->hide();
    layout->addWidget(make_segmented(size_filter_, {tr("MB"), tr("GB")}));

    layout->addStretch();

    return filter_bar;
}

QWidget* DiscoveryPage::make_segmented(QComboBox* model, const QStringList& labels)
{
    auto* container = new QWidget(this);
    container->setObjectName("viewSegmented");
    // 普通 QWidget 不绘制样式表背景，打开 WA_StyledBackground 才有底纹
    container->setAttribute(Qt::WA_StyledBackground, true);
    auto* box = new QHBoxLayout(container);
    box->setContentsMargins(3, 3, 3, 3);
    box->setSpacing(0);
    auto* group = new QButtonGroup(container);
    for (int i = 0; i < labels.size(); ++i) {
        auto* button = new QPushButton(labels.at(i), container);
        button->setObjectName("viewSegmentButton");
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        group->addButton(button, i);
        box->addWidget(button);
        // 外观与设置页分段一致；model 仍持有数据与 currentData()。
        connect(button, &QPushButton::clicked, this,
                [model, i]() { model->setCurrentIndex(i); });
    }
    group->button(0)->setChecked(true);
    // 反向同步：model 被程序化重置（如恢复上次搜索配置）时高亮跟随，按钮不残留旧选中。
    connect(model, &QComboBox::currentIndexChanged, this,
            [group](int index) {
                if (auto* button = group->button(index)) {
                    button->setChecked(true);
                }
            });
    return container;
}

void DiscoveryPage::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (engines_expanded_) {
        reflow_engines_grid();
    }
}

QWidget* DiscoveryPage::create_engines_section()
{
    // 原型 ui-next .engine-section：.section-card 容器（padding:0）+ 摘要行
    // （地球图标 + 「已启用资源站 / N 个站点 · 搜索时并发请求」+ chevron），
    // 展开后引擎卡网格。默认折叠——原型摘要行是按钮不是勾选框，展开区
    // display:none 真隐藏（QGroupBox checkable 只禁用不隐藏，故不用它）。
    auto* section = new QWidget(this);
    section->setObjectName("engineSection");
    section->setAttribute(Qt::WA_StyledBackground, true);
    // The section hugs its content vertically: it stays one summary row tall
    // while collapsed and grows with the engine grid when expanded, without
    // absorbing the leftover vertical space of the page layout.
    section->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    // 原型 .section-card 带 var(--shadow)，与搜索区那张卡同一条规则
    elevation::apply(section, elevation::Level::Card);

    auto* section_layout = new QVBoxLayout(section);
    section_layout->setContentsMargins(0, 0, 0, 0);
    section_layout->setSpacing(0);

    // 摘要行：整行可点，切换折叠（原型 button.engine-summary）。
    // 图标/副标题走子标签而非 QPush 属性——Qt 按钮的 icon slot 会把整枚图标
    // 缩放到 iconSize，18px 地球配 34px slot 会失衡；且 chevron 要落在行右端，
    // icon slot 在左端，两码事。
    engines_summary_ = new QPushButton(section);
    engines_summary_->setObjectName("engineSummary");
    engines_summary_->setCursor(Qt::PointingHandCursor);
    engines_summary_->setCheckable(true);
    engines_summary_->setChecked(false);


    auto* summary_layout = new QHBoxLayout(engines_summary_);
    // Layout margins are the row's padding (the matching QSS rule sets
    // padding: 0, since Qt ignores QSS padding in a QPushButton sizeHint).
    summary_layout->setContentsMargins(14, 12, 14, 12);
    summary_layout->setSpacing(11);

    // 地球图标落在 accent-soft 圆角盘（原型 .es-ico 34×34 r9）
    engines_ico_ = new QFrame(engines_summary_);
    engines_ico_->setObjectName("engineSummaryIco");
    engines_ico_->setFixedWidth(34);
    engines_ico_->setFixedHeight(34);
    engines_ico_->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* ico_layout = new QVBoxLayout(engines_ico_);
    ico_layout->setContentsMargins(0, 0, 0, 0);
    ico_layout->setSpacing(0);
    auto* globe = new QLabel(engines_ico_);
    globe->setObjectName("engineSummaryGlyph");
    globe->setPixmap(icons::themed(icons::Id::Globe, icons::ColorRole::Accent)
        .pixmap(QSize(18, 18)));
    globe->setFixedSize(18, 18);
    globe->setAlignment(Qt::AlignCenter);
    ico_layout->addWidget(globe, 0, Qt::AlignCenter);
    summary_layout->addWidget(engines_ico_);

    auto* text_box = new QWidget(engines_summary_);
    // 摘要行的子控件不拦鼠标，点击任一位置都落到按钮上（整行可点）
    text_box->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* text_layout = new QVBoxLayout(text_box);
    text_layout->setContentsMargins(0, 0, 0, 0);
    text_layout->setSpacing(2);
    auto* title = new QLabel(tr("已启用资源站"), text_box);
    title->setObjectName("engineSummaryTitle");
    engines_subtitle_ = new QLabel(text_box);
    engines_subtitle_->setObjectName("engineSummarySubtitle");
    text_layout->addWidget(title);
    text_layout->addWidget(engines_subtitle_);
    summary_layout->addWidget(text_box, 1);

    // chevron 在摘要行右端，展开时旋转 90°（原型 .engine-section.expanded
    // .es-arrow；QSS 不支持 transform，用两套图标实现）
    engines_arrow_ = new QLabel(engines_summary_);
    engines_arrow_->setObjectName("engineSummaryArrow");
    engines_arrow_->setAttribute(Qt::WA_TransparentForMouseEvents);
    engines_arrow_->setFixedSize(16, 16);
    engines_arrow_->setAlignment(Qt::AlignCenter);
    engines_arrow_->setPixmap(icons::themed(icons::Id::ChevronRight,
        icons::ColorRole::TextSecondary).pixmap(QSize(16, 16)));
    summary_layout->addWidget(engines_arrow_);

    // 展开区：默认隐藏。含一行「已启用资源站 / 来自 engines.json… 管理资源站」
    // 与引擎卡网格（原型 .engine-detail）。
    engines_detail_ = new QWidget(section);
    engines_detail_->setObjectName("engineDetail");
    engines_detail_->setAttribute(Qt::WA_StyledBackground, true);
    engines_detail_->hide();
    auto* detail_layout = new QVBoxLayout(engines_detail_);
    detail_layout->setContentsMargins(14, 12, 14, 14);
    detail_layout->setSpacing(12);

    auto* detail_header = new QWidget(engines_detail_);
    auto* detail_header_layout = new QHBoxLayout(detail_header);
    detail_header_layout->setContentsMargins(0, 0, 0, 0);
    detail_header_layout->setSpacing(8);
    auto* detail_title_box = new QWidget(detail_header);
    auto* detail_title_layout = new QVBoxLayout(detail_title_box);
    detail_title_layout->setContentsMargins(0, 0, 0, 0);
    detail_title_layout->setSpacing(2);
    auto* detail_title = new QLabel(tr("已启用资源站"), detail_title_box);
    detail_title->setObjectName("engineDetailTitle");
    auto* detail_subtitle = new QLabel(tr("来自 engines.json · 搜索时并发请求以下站点"),
                                       detail_title_box);
    detail_subtitle->setObjectName("engineDetailSubtitle");
    detail_subtitle->setWordWrap(true);
    detail_title_layout->addWidget(detail_title);
    detail_title_layout->addWidget(detail_subtitle);
    detail_header_layout->addWidget(detail_title_box, 1);
    detail_layout->addWidget(detail_header);

    engines_grid_ = new QWidget(engines_detail_);
    engines_grid_->setObjectName("engineGrid");
    engines_grid_layout_ = new QGridLayout(engines_grid_);
    engines_grid_layout_->setContentsMargins(0, 0, 0, 0);
    engines_grid_layout_->setHorizontalSpacing(10);
    engines_grid_layout_->setVerticalSpacing(10);
    detail_layout->addWidget(engines_grid_);

    // 无启用引擎时的空态提示（原型无此态，生产必需——否则展开后一片空白）
    engines_empty_ = new QLabel(engines_detail_);
    engines_empty_->setObjectName("engineEmptyState");
    engines_empty_->setWordWrap(true);
    engines_empty_->hide();
    detail_layout->addWidget(engines_empty_);

    section_layout->addWidget(engines_summary_);
    section_layout->addWidget(engines_detail_);

    connect(engines_summary_, &QPushButton::toggled, this,
            &DiscoveryPage::set_engines_expanded);

    engines_section_ = section;
    refresh_engines_section();
    return section;
}

void DiscoveryPage::set_engines_expanded(bool expanded)
{
    if (engines_expanded_ == expanded) {
        return;
    }
    engines_expanded_ = expanded;
    if (engines_detail_) {
        engines_detail_->setVisible(expanded);
    }
    // 原型 .es-arrow 随展开旋转 90°；QSS 不支持 transform，用两套图标实现
    if (engines_arrow_) {
        engines_arrow_->setPixmap(icons::themed(
            expanded ? icons::Id::ChevronDown : icons::Id::ChevronRight,
            icons::ColorRole::TextSecondary).pixmap(QSize(16, 16)));
    }
    if (expanded) {
        // 展开当帧 detail 刚被 show，布局链尚未重排，engines_grid_ 宽度还是 0，
        // 按它算列数会落回 1 列、卡片整宽堆叠。要连本页自身布局一起 activate
        // ——只 activate 折叠区的布局取不到自己的宽度（父链还没下发），
        // 宽度仍是 0。展开是同步收口：activate 后立刻按折叠区实测宽度重排。
        if (layout()) {
            layout()->activate();
        }
        if (engines_section_ && engines_section_->layout()) {
            engines_section_->layout()->activate();
        }
        if (engines_detail_ && engines_detail_->layout()) {
            engines_detail_->layout()->activate();
        }
        reflow_engines_grid();
    }
}

void DiscoveryPage::reflow_engines_grid()
{
    if (!engines_grid_ || !engines_grid_layout_) {
        return;
    }
    // 原型 .engine-grid：repeat(auto-fill, minmax(170px, 1fr))——按可用宽度定列数。
    // 宽度不取网格自身：展开当帧父链还没把宽度分配下来，engines_grid_ 会报
    // 出 72 这种无意义值，列数落回 1、卡片整宽堆叠。改以折叠区实测宽度减
    // 展开区左右内边距为准——那才是网格真正会被分配的宽度。
    int width = engines_section_ ? engines_section_->width() - 2 * kEngineDetailHMargin
                                 : 0;
    if (width <= 0) {
        width = engines_grid_->width();
    }
    if (width <= 0) {
        return;
    }
    const int gap = engines_grid_layout_->horizontalSpacing();
    const int columns = std::max(1, (width + gap) / (kEngineCardMinWidth + gap));
    if (columns != engines_grid_columns_) {
        QList<QWidget*> cards;
        while (auto* item = engines_grid_layout_->takeAt(0)) {
            if (auto* card = item->widget()) {
                cards.append(card);
            }
            delete item;
        }
        engines_grid_columns_ = columns;
        for (int i = 0; i < cards.size(); ++i) {
            engines_grid_layout_->addWidget(cards.at(i), i / columns, i % columns);
        }
    }
}

void DiscoveryPage::refresh_engines_section()
{
    if (!engines_section_ || !engines_grid_) {
        return;
    }
    SearchEngineCatalog catalog;
    const bool loaded = catalog.load();
    const auto& all = catalog.engines();
    int enabled = 0;
    for (const auto& engine : all) {
        if (engine.enabled) ++enabled;
    }
    // 摘要行副标题：原型「5 个站点 · 搜索时并发请求」
    if (engines_subtitle_) {
        engines_subtitle_->setText(loaded
            ? tr("%1 个站点 · 搜索时并发请求").arg(enabled)
            : tr("配置不可读"));
    }

    // 清空网格
    while (auto* item = engines_grid_layout_->takeAt(0)) {
        if (auto* card = item->widget()) {
            card->hide();
            card->deleteLater();
        }
        delete item;
    }
    engines_grid_columns_ = 0;

    if (!loaded || enabled == 0) {
        if (engines_grid_) engines_grid_->hide();
        if (engines_empty_) {
            engines_empty_->setText(tr("未启用任何资源站。请在设置页「资源搜索」组添加并启用搜索引擎。"));
            engines_empty_->show();
        }
        return;
    }
    if (engines_empty_) engines_empty_->hide();
    engines_grid_->show();
    int row = 0;
    for (const auto& engine : all) {
        if (!engine.enabled) continue;
        engines_grid_layout_->addWidget(create_engine_card(engine), row, 0);
        ++row;
    }
    if (engines_expanded_) {
        reflow_engines_grid();
    }
}

QWidget* DiscoveryPage::create_engine_card(const CatalogEngine& engine)
{
    // 原型 .engine-card：缩写图标 + 名称 + 域名 + 已启用 tag + 权重 + 延迟 +
    // 配置钮
    auto* card = new QWidget(engines_grid_);
    card->setObjectName("engineCard");
    card->setMinimumHeight(kEngineCardMinHeight);
    // 原型 .engine-card 带 var(--shadow)——与下载页/云盘页卡片同款
    elevation::apply(card, elevation::Level::Card);

    auto* card_layout = new QVBoxLayout(card);
    card_layout->setContentsMargins(12, 12, 12, 12);
    card_layout->setSpacing(8);

    // 顶部：缩写图标 + 名称 + 域名
    auto* top = new QWidget(card);
    auto* top_layout = new QHBoxLayout(top);
    top_layout->setContentsMargins(0, 0, 0, 0);
    top_layout->setSpacing(9);
    // 缩写图标：原型徽标是两字母（TG/PB/EZ）。原型各卡缩写互不一致
    // （1337x→1x、ThePirateBay→PB 并非同一规则），这里取名称前两个
    // 字母数字字符大写——确定性规则，不与任何具体站点硬编码绑定。
    const QString engine_name = QString::fromStdString(engine.name);
    QString abbr;
    for (const QChar ch : engine_name) {
        if (ch.isLetterOrNumber()) {
            abbr += ch.toUpper();
        }
        if (abbr.size() == 2) {
            break;
        }
    }
    auto* badge = new QLabel(abbr.isEmpty() ? tr("·") : abbr, top);
    badge->setObjectName("engineCardBadge");
    badge->setFixedSize(34, 34);
    badge->setAlignment(Qt::AlignCenter);
    top_layout->addWidget(badge);
    auto* name_box = new QWidget(top);
    auto* name_layout = new QVBoxLayout(name_box);
    name_layout->setContentsMargins(0, 0, 0, 0);
    name_layout->setSpacing(2);
    auto* name_label = new QLabel(engine_name, name_box);
    name_label->setObjectName("engineCardName");
    auto* url = new QLabel(QString::fromStdString(engine.base_url), name_box);
    url->setObjectName("engineCardUrl");
    // 原型 .engine-card 在网格里定宽（minmax(170px,1fr)），长域名不撑宽列。
    // QLabel 的 minimumSizeHint 默认按整段文本算，长 base_url 会把列最小宽
    // 顶到几百 px 打散网格——横向 Ignored 让布局可压，完整文本挂 tooltip。
    for (QLabel* label : {name_label, url}) {
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        label->setToolTip(label->text());
    }
    name_layout->addWidget(name_label);
    name_layout->addWidget(url);
    top_layout->addWidget(name_box, 1);
    card_layout->addWidget(top);

    // 中部：已启用 tag + 权重
    auto* meta = new QWidget(card);
    auto* meta_layout = new QHBoxLayout(meta);
    meta_layout->setContentsMargins(0, 0, 0, 0);
    meta_layout->setSpacing(6);
    auto* tag = new QLabel(tr("已启用"), meta);
    tag->setObjectName("engineCardTag");
    meta_layout->addWidget(tag);
    auto* weight = new QLabel(tr("权重 %1").arg(engine.weight, 0, 'f', 1), meta);
    weight->setObjectName("engineCardWeight");
    meta_layout->addWidget(weight);
    meta_layout->addStretch(1);
    card_layout->addWidget(meta);

    // bottom: anti-ban request interval + config button (UIP-009: delay_ms is not network latency)
    auto* foot = new QWidget(card);
    auto* foot_layout = new QHBoxLayout(foot);
    foot_layout->setContentsMargins(0, 0, 0, 0);
    foot_layout->setSpacing(6);
    auto* delay = new QLabel(tr("请求间隔 %1ms").arg(engine.delay_ms), foot);
    delay->setObjectName("engineCardDelay");
    foot_layout->addWidget(delay);
    foot_layout->addStretch(1);
    auto* config_btn = new QPushButton(tr("配置"), foot);
    config_btn->setObjectName("downloadBatchButton");
    config_btn->setCursor(Qt::PointingHandCursor);
    connect(config_btn, &QPushButton::clicked, this,
            &DiscoveryPage::manage_engines_requested);
    foot_layout->addWidget(config_btn);
    card_layout->addWidget(foot);

    return card;
}

void DiscoveryPage::create_results_table()
{
    results_table_ = new QTableWidget(this);
    results_table_->setColumnCount(kResultColumnCount);
    // 与下载/回收站同款 #taskTable 卡面：原型每张表都包在 .table-wrap
    // （白卡 + 描边 + 11px 圆角）里；无 objectName 时走通用 QTableWidget
    // 规则=透明无描边，结果表裸贴在页面底色上，与原型及兄弟页都不一致。
    results_table_->setObjectName("taskTable");
    results_table_->setHorizontalHeaderLabels({
        tr("标题"),
        tr("大小"),
        tr("来源"),
        tr("类型"),
        tr("做种"),
        tr("下载"),
        tr("操作")
    });

    results_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    results_table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    results_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    results_table_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    results_table_->horizontalHeader()->setStretchLastSection(false);
    results_table_->setContextMenuPolicy(Qt::CustomContextMenu);
    results_table_->setAlternatingRowColors(false);
    results_table_->verticalHeader()->hide();
    results_table_->verticalHeader()->setDefaultSectionSize(48);
    results_table_->setShowGrid(false);
    new ui::TableCorners(results_table_);

    // 列宽:标题列弹性伸缩跟随窗口,其余列固定内容宽
    results_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    results_table_->setColumnWidth(1, 100);  // 大小
    results_table_->setColumnWidth(2, 120);  // 来源
    results_table_->setColumnWidth(3, 80);   // 类型
    results_table_->setColumnWidth(4, 80);   // 种子数
    results_table_->setColumnWidth(5, 80);   // 下载中
    results_table_->setColumnWidth(6, 120);  // 操作

    // 连接信号
    connect(results_table_, &QTableWidget::cellDoubleClicked, this, &DiscoveryPage::show_item_details);
    connect(results_table_, &QTableWidget::customContextMenuRequested, this, &DiscoveryPage::show_context_menu);
}

QWidget* DiscoveryPage::create_status_bar()
{
    auto* status_bar = new QWidget(this);
    auto* layout = new QHBoxLayout(status_bar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    status_label_ = new QLabel(QString(), status_bar);
    layout->addWidget(status_label_);

    layout->addStretch();

    result_count_label_ = new QLabel("", status_bar);
    layout->addWidget(result_count_label_);

    return status_bar;
}

void DiscoveryPage::perform_search()
{
    refresh_engines_section();  // 设置页可能改过引擎启停，搜索前同步折叠区
    QString keyword = search_input_->text().trimmed();
    if (keyword.isEmpty()) {
        QMessageBox::warning(this, tr("提示"), tr("请输入关键词。"));
        return;
    }

    // 无启用引擎直接在状态栏提示（不打断弹窗）；Service 内同门禁兜底
    // 设置页切换与本页搜索的竞态窗口
    SearchEngineCatalog catalog;
    if (!catalog.load() || !catalog.has_enabled()) {
        results_table_->setRowCount(0);
        current_results_.clear();
        status_label_->setText(
            tr("未启用任何搜索引擎，请在设置页「资源搜索」组启用（engines.json）。"));
        result_count_label_->clear();
        return;
    }

    settings_.sort_by = sort_combo_->currentData().toString();

    // 清空当前结果
    results_table_->setRowCount(0);
    current_results_.clear();

    status_label_->setText(tr("搜索中..."));

    // 使用 SearchService 执行搜索
    SearchOptions options;
    options.sort_by = settings_.sort_by;
    options.min_size = min_size_edit_->text().toDouble(); // 空/非法回落 0 = 不限
    options.max_size = max_size_edit_->text().toDouble();
    options.size_unit = size_filter_->currentData().toString();

    search_service_->search(keyword, options, [this](const QList<SearchResultItem>& results) {
        current_results_ = results;
        display_results(results);
    });
}

void DiscoveryPage::display_results(const QList<SearchResultItem>& results)
{
    current_results_ = results;

    for (const auto& item : results) {
        int row = results_table_->rowCount();
        results_table_->insertRow(row);

        results_table_->setItem(row, kResultTitleColumn, new QTableWidgetItem(item.title));
        results_table_->setItem(row, kResultSizeColumn, new QTableWidgetItem(item.size));
        results_table_->setItem(row, kResultSourceColumn, new QTableWidgetItem(item.source));
        results_table_->setItem(row, kResultTypeColumn, new QTableWidgetItem(item.type));

        if (item.seeders > 0) {
            results_table_->setItem(row, kResultSeedersColumn,
                                    new QTableWidgetItem(format_number(item.seeders)));
            results_table_->setItem(row, kResultLeechersColumn,
                                    new QTableWidgetItem(format_number(item.leechers)));
        } else {
            results_table_->setItem(row, kResultSeedersColumn, new QTableWidgetItem("-"));
            results_table_->setItem(row, kResultLeechersColumn, new QTableWidgetItem("-"));
        }

        // 操作列添加按钮
        auto* operation_widget = new QWidget(this);
        auto* op_layout = new QHBoxLayout(operation_widget);
        op_layout->setContentsMargins(5, 2, 5, 2);
        op_layout->setSpacing(5);

        auto* download_btn = new QPushButton(tr("下载"), operation_widget);
        download_btn->setCursor(Qt::PointingHandCursor);
        download_btn->setObjectName("primaryButton");
        auto* copy_btn = new QPushButton(tr("复制"), operation_widget);
        copy_btn->setCursor(Qt::PointingHandCursor);
        copy_btn->setObjectName("toolButton");

        op_layout->addWidget(download_btn);
        op_layout->addWidget(copy_btn);
        op_layout->addStretch();

        results_table_->setCellWidget(row, kResultActionColumn, operation_widget);

        // 连接按钮信号（使用行号标识）
        connect(download_btn, &QPushButton::clicked, this, [this, row]() {
            if (row < current_results_.size()) {
                request_configured_download_for_row(row);
            }
        });

        connect(copy_btn, &QPushButton::clicked, this, [this, row]() {
            if (row < current_results_.size()) {
                QApplication::clipboard()->setText(current_results_[row].url);
                status_label_->setText(tr("已复制到剪切板。"));
            }
        });
    }

    status_label_->setText(tr("搜索完成，共 %1 条结果。").arg(results.size()));
    result_count_label_->setText(tr("共 %1 条结果。").arg(results.size()));
}

void DiscoveryPage::clear_search()
{
    search_input_->clear();
    results_table_->setRowCount(0);
    current_results_.clear();
    status_label_->setText(tr("就绪"));
    result_count_label_->clear();
}

void DiscoveryPage::download_selected()
{
    auto selected_rows = results_table_->selectionModel()->selectedRows();
    if (selected_rows.isEmpty()) {
        QMessageBox::warning(this, tr("提示"), tr("请先选择条目。"));
        return;
    }

    const int added = add_selected_items(true);
    if (added > 0) {
        QMessageBox::information(this, tr("下载"), tr("已加入 %1 个下载任务。").arg(added));
    }
}

void DiscoveryPage::copy_link()
{
    auto selected_rows = results_table_->selectionModel()->selectedRows();
    if (selected_rows.isEmpty()) {
        return;
    }

    int row = selected_rows.first().row();
    if (row < current_results_.size()) {
        QApplication::clipboard()->setText(current_results_[row].url);
        status_label_->setText(tr("已复制到剪切板。"));
    }
}

void DiscoveryPage::open_link()
{
    auto selected_rows = results_table_->selectionModel()->selectedRows();
    if (selected_rows.isEmpty()) {
        return;
    }

    int row = selected_rows.first().row();
    if (row < current_results_.size()) {
        QDesktopServices::openUrl(QUrl(current_results_[row].url));
    }
}

void DiscoveryPage::show_item_details(int row)
{
    if (row >= current_results_.size()) {
        return;
    }

    const auto& item = current_results_[row];

    QString details = tr(
        "标题: %1\n"
        "大小: %2\n"
        "来源: %3\n"
        "类型: %4\n"
        "日期: %5\n"
        "链接: %6"
    ).arg(item.title)
     .arg(item.size)
     .arg(item.source)
     .arg(item.type)
     .arg(item.date)
     .arg(item.url);

    if (item.seeders > 0) {
        details += QString("\n%1: %2\n%3: %4")
            .arg(tr("做种"), format_number(item.seeders), tr("下载"), format_number(item.leechers));
    }

    QMessageBox::information(this, tr("详情"), details);
}

void DiscoveryPage::show_context_menu(const QPoint& pos)
{
    QMenu menu(this);

    auto* download_action = menu.addAction(
        icons::themed(icons::Id::Download, icons::ColorRole::TextSecondary), tr("下载"));
    auto* copy_action = menu.addAction(
        icons::themed(icons::Id::Link, icons::ColorRole::TextSecondary), tr("复制链接"));
    auto* open_action = menu.addAction(
        icons::themed(icons::Id::File, icons::ColorRole::TextSecondary), tr("在浏览器打开"));
    menu.addSeparator();
    auto* queue_action = menu.addAction(
        icons::themed(icons::Id::List, icons::ColorRole::TextSecondary), tr("加入队列"));

    QAction* action = menu.exec(results_table_->mapToGlobal(pos));

    if (action == download_action) {
        download_selected();
    } else if (action == copy_action) {
        copy_link();
    } else if (action == open_action) {
        open_link();
    } else if (action == queue_action) {
        add_to_download_queue();
    }
}

void DiscoveryPage::add_to_download_queue()
{
    auto selected_rows = results_table_->selectionModel()->selectedRows();
    if (selected_rows.isEmpty()) {
        QMessageBox::warning(this, tr("提示"), tr("请先选择条目。"));
        return;
    }

    const int added = add_selected_items(false);
    if (added > 0) {
        QMessageBox::information(this, tr("队列"),
            tr("已加入 %1 个任务到队列。").arg(added));
    }
}

void DiscoveryPage::request_configured_download_for_row(int row)
{
    if (row < 0 || row >= current_results_.size()) {
        return;
    }

    emit configured_download_requested(current_results_[row].url);
}

int DiscoveryPage::add_selected_items(bool start_immediately)
{
    const auto selected_rows = results_table_->selectionModel()->selectedRows();
    int added = 0;

    for (const auto& index : selected_rows) {
        const int row = index.row();
        if (row < 0 || row >= current_results_.size()) {
            continue;
        }

        emit direct_download_requested(current_results_[row].url, start_immediately);
        ++added;
    }

    return added;
}

QString DiscoveryPage::format_number(int num) const
{
    if (num >= 1000000) {
        return QString("%1M").arg(num / 1000000.0, 0, 'f', 1);
    } else if (num >= 1000) {
        return QString("%1K").arg(num / 1000.0, 0, 'f', 1);
    }
    return QString::number(num);
}

// ============================================================================
// SearchService 回调实现
// ============================================================================

void DiscoveryPage::on_search_started(const QString& keyword) {
    status_label_->setText(tr("正在搜索: %1...").arg(keyword));
    search_button_->setEnabled(false);
}

void DiscoveryPage::on_search_finished(const QString& keyword, int result_count) {
    status_label_->setText(tr("搜索完成，「%2」共 %1 条结果。").arg(result_count).arg(keyword));
    search_button_->setEnabled(true);
}

void DiscoveryPage::on_search_error(const QString& keyword, const QString& error) {
    status_label_->setText(tr("搜索失败: %1").arg(error));
    QMessageBox::warning(this, tr("搜索出错"),
        tr("搜索「%1」失败: %2").arg(keyword, error));
    search_button_->setEnabled(true);
}

} // namespace falcon::desktop
