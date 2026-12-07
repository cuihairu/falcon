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

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QButtonGroup>
#include <QGroupBox>
#include <QHeaderView>
#include <QMessageBox>
#include <QClipboard>
#include <QDesktopServices>
#include <QUrl>
#include <QMenu>
#include <QProgressBar>
#include <QApplication>
#include <QStringList>
#include <QStyle>

namespace falcon::desktop {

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
    main_layout->setContentsMargins(18, 18, 18, 18);
    main_layout->setSpacing(14);

    main_layout->addWidget(create_page_hero());

    // 搜索输入/排序与大小过滤两行同包在一张卡里（原型 ui-next .section-card：
    // 白底 + 描边 + 卡圆角，两行间距 12px）；控件本身仍分两行构建。
    // 独立 objectName 而非复用 summaryCard：后者带 :hover 提亮，原型
    // section-card 无悬停态，照搬会给整片搜索区制造原型没有的反馈。
    auto* search_card = new QWidget(this);
    search_card->setObjectName("searchFilterCard");
    search_card->setAttribute(Qt::WA_StyledBackground, true);
    auto* search_card_layout = new QVBoxLayout(search_card);
    search_card_layout->setContentsMargins(16, 14, 16, 14);
    search_card_layout->setSpacing(12);

    search_bar_ = create_search_bar();
    search_card_layout->addWidget(search_bar_);

    filter_bar_ = create_filter_bar();
    search_card_layout->addWidget(filter_bar_);

    main_layout->addWidget(search_card);

    // 已启用资源站（默认折叠）：原型 ui-next 要求展示引擎与其延迟
    engines_box_ = create_engines_box();
    main_layout->addWidget(engines_box_);

    // 创建结果表格
    create_results_table();
    main_layout->addWidget(results_table_);

    // 创建状态栏
    auto* status_bar = create_status_bar();
    main_layout->addWidget(status_bar);
}

QWidget* DiscoveryPage::create_page_hero()
{
    auto* hero = new QWidget(this);
    hero->setObjectName("downloadHero");

    auto* layout = new QVBoxLayout(hero);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(4);

    auto* title = new QLabel(tr("资源发现"), hero);
    title->setObjectName("heroTitle");
    layout->addWidget(title);

    auto* desc = new QLabel(tr("按关键词搜索 engines.json 中启用的资源站，一键加入下载队列。"), hero);
    desc->setObjectName("heroDescription");
    desc->setWordWrap(true);
    layout->addWidget(desc);

    return hero;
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
    search_input_->setMinimumWidth(400);
    layout->addWidget(search_input_, 1);

    search_button_ = new QPushButton(tr("搜索"), search_bar);
    search_button_->setCursor(Qt::PointingHandCursor);
    search_button_->setObjectName("primaryButton");
    layout->addWidget(search_button_);

    clear_button_ = new QPushButton(tr("清空"), search_bar);
    clear_button_->setCursor(Qt::PointingHandCursor);
    clear_button_->setObjectName("toolButton");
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
    min_size_edit_->setMaximumWidth(80);
    layout->addWidget(min_size_edit_);

    // 原型连接符是长破折号，不是 ASCII 连字符。
    auto* to_label = new QLabel(tr("—"), filter_bar);
    layout->addWidget(to_label);

    max_size_edit_ = new QLineEdit(filter_bar);
    max_size_edit_->setPlaceholderText(tr("最大"));
    max_size_edit_->setMaximumWidth(80);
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

QGroupBox* DiscoveryPage::create_engines_box()
{
    // 可折叠区：标题实时显示「已启用资源站 · N 个站点 · 搜索时并发请求」
    auto* box = new QGroupBox(this);
    box->setCheckable(true);
    box->setChecked(false);  // 默认折叠（原型行为）
    box->setObjectName("enginesBox");

    auto* box_layout = new QVBoxLayout(box);
    box_layout->setContentsMargins(12, 8, 12, 10);
    box_layout->setSpacing(6);

    engines_detail_ = new QLabel(box);
    engines_detail_->setWordWrap(true);
    engines_detail_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    box_layout->addWidget(engines_detail_);

    auto* manage_btn = new QPushButton(tr("管理资源站"), box);
    manage_btn->setObjectName("toolButton");
    manage_btn->setCursor(Qt::PointingHandCursor);
    connect(manage_btn, &QPushButton::clicked, this,
            &DiscoveryPage::manage_engines_requested);
    box_layout->addWidget(manage_btn, 0, Qt::AlignLeft);

    // 先设为成员再刷新（refresh 依赖 engines_box_ 非空）
    engines_box_ = box;
    refresh_engines_box();
    return box;
}

void DiscoveryPage::refresh_engines_box()
{
    if (!engines_box_ || !engines_detail_) {
        return;
    }
    SearchEngineCatalog catalog;
    const bool loaded = catalog.load();
    const auto& all = catalog.engines();
    int enabled = 0;
    for (const auto& engine : all) {
        if (engine.enabled) ++enabled;
    }
    engines_box_->setTitle(loaded
        ? tr("已启用资源站 · %1 个站点 · 搜索时并发请求").arg(enabled)
        : tr("已启用资源站 · 配置不可读"));

    if (!loaded || enabled == 0) {
        engines_detail_->setText(tr("未启用任何资源站。请在设置页「资源搜索」组添加并启用搜索引擎。"));
        return;
    }
    QStringList lines;
    lines << tr("来自 engines.json · 搜索时并发请求以下站点：");
    for (const auto& engine : all) {
        if (!engine.enabled) continue;
        const QString name = QString::fromStdString(engine.name);
        const QString url = QString::fromStdString(engine.base_url);
        const QString delay = QString::number(engine.delay_ms) + tr(" ms");
        lines << QStringLiteral("• %1 — %2 · %3").arg(name, url, delay);
    }
    engines_detail_->setText(lines.join(QLatin1Char('\n')));
}

void DiscoveryPage::create_results_table()
{
    results_table_ = new QTableWidget(this);
    results_table_->setColumnCount(7);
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
    results_table_->setAlternatingRowColors(true);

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
    refresh_engines_box();  // 设置页可能改过引擎启停，搜索前同步折叠区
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

        results_table_->setItem(row, 0, new QTableWidgetItem(item.title));
        results_table_->setItem(row, 1, new QTableWidgetItem(item.size));
        results_table_->setItem(row, 2, new QTableWidgetItem(item.source));
        results_table_->setItem(row, 3, new QTableWidgetItem(item.type));

        if (item.seeders > 0) {
            results_table_->setItem(row, 4, new QTableWidgetItem(format_number(item.seeders)));
            results_table_->setItem(row, 5, new QTableWidgetItem(format_number(item.leechers)));
        } else {
            results_table_->setItem(row, 4, new QTableWidgetItem("-"));
            results_table_->setItem(row, 5, new QTableWidgetItem("-"));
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

        results_table_->setCellWidget(row, 6, operation_widget);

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
