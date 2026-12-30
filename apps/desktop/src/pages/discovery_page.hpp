/**
 * @file discovery_page.hpp
 * @brief 资源发现与搜索页面
 * @author Falcon Team
 * @date 2025-12-27
 */

#pragma once

#include <QWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QComboBox>
#include <QFrame>
#include <QLabel>
#include <QGridLayout>
#include <QSharedPointer>

#include "services/search_engine_catalog.hpp"
#include "services/search_service.hpp"

namespace falcon::desktop {

/**
 * @brief 发现页面 - 资源搜索与发现
 *
 * 搜索完全由 ~/.config/falcon/engines.json 配置驱动（不内置第三方
 * 站点适配器）：引擎的添加/启停在设置页「资源搜索」组或直接编辑
 * engines.json 完成；本页提供关键词搜索 + 排序/大小过滤 + 结果下载。
 */
class DiscoveryPage : public QWidget
{
    Q_OBJECT

public:
    explicit DiscoveryPage(QWidget* parent = nullptr);
    ~DiscoveryPage() override;

    /// Run a keyword search through this page's configured engines and result flow.
    void search_keyword(const QString& keyword);
    /// 把一组搜索结果写进结果表（perform_search 回调同路径；sandbox/测试
    /// 注入演示结果不跑网络搜索）
    void display_results(const QList<SearchResultItem>& results);

    /// 原型 `discovery` 屏列序：标题/大小/来源/类型/做种/下载/操作（列序
    /// 写表/读行共用同一组下标，改列序只改此处与表头）
    static constexpr int kResultColumnCount = 7;
    static constexpr int kResultTitleColumn = 0;
    static constexpr int kResultSizeColumn = 1;
    static constexpr int kResultSourceColumn = 2;
    static constexpr int kResultTypeColumn = 3;
    static constexpr int kResultSeedersColumn = 4;
    static constexpr int kResultLeechersColumn = 5;
    static constexpr int kResultActionColumn = 6;
protected:
    // 返回本页时同步 engines.json 摘要、展开列表与搜索入口
    void showEvent(QShowEvent* event) override;
    // 引擎卡网格按页宽自适应（原型 auto-fill），宽度变化时重排
    void resizeEvent(QResizeEvent* event) override;

signals:
    void configured_download_requested(const QString& url);
    void direct_download_requested(const QString& url, bool start_immediately);
    /// 「管理资源站」→ 请求宿主切到设置页的资源搜索组
    void manage_engines_requested();
    void catalog_requested();

private slots:
    // 执行搜索
    void perform_search();

    // 清空搜索
    void clear_search();

    // 下载选中项
    void download_selected();

    // 复制链接
    void copy_link();

    // 打开链接
    void open_link();

    // 显示结果详情
    void show_item_details(int row);

    // 显示上下文菜单
    void show_context_menu(const QPoint& pos);

    // 添加到下载队列
    void add_to_download_queue();

    // SearchService 回调
    void on_search_started(const QString& keyword);
    void on_search_finished(const QString& keyword, int result_count);
    void on_search_error(const QString& keyword, const QString& error);

private:
    void setup_ui();
    QWidget* create_page_hero();
    QWidget* create_search_bar();
    QWidget* create_filter_bar();
    // 原型 .segmented 分段控件：外观走 QSS（#viewSegmented / #viewSegmentButton，
    // 与设置页同款），底层仍由隐藏的 QComboBox 承载数据，下游 currentData() 不变。
    QWidget* make_segmented(QComboBox* model, const QStringList& labels);
    // 已启用资源站折叠区（原型 .engine-section）：摘要行切换展开，展开区真隐藏
    QWidget* create_engines_section();
    void refresh_engines_section();            // 从 engines.json 刷新站点清单
    void set_engines_expanded(bool expanded);  // 折叠/展开（箭头随之换向）
    void reflow_engines_grid();                // 卡宽自适应（原型 minmax(170px,1fr)）
    QWidget* create_engine_card(const CatalogEngine& engine);
    void create_results_table();
    QWidget* create_status_bar();

    void request_configured_download_for_row(int row);
    int add_selected_items(bool start_immediately);

    // 格式化数字显示
    QString format_number(int num) const;

    // 控件
    QWidget* search_bar_;
    QWidget* filter_bar_;

    // 已启用资源站折叠区（原型 .engine-section）。原型是「摘要行 + 展开区」
    // 两段式，不是 QGroupBox：checkable 组的 unchecked 只禁用子控件、不隐藏
    // 内容，照搬会把「默认折叠」做成「默认展开」。
    QWidget* engines_section_ = nullptr;
    QPushButton* engines_summary_ = nullptr;  // 摘要行（可点切换折叠）
    QLabel* engines_subtitle_ = nullptr;      // 摘要行副标题（站点数）
    QFrame* engines_ico_ = nullptr;           // 摘要行地球图标盘
    QLabel* engines_arrow_ = nullptr;         // 摘要行 chevron（随展开换向）
    QWidget* engines_detail_ = nullptr;       // 展开区（默认隐藏）
    QLabel* engines_empty_ = nullptr;         // 无启用引擎时的提示（原型无空态）
    QWidget* engines_grid_ = nullptr;         // 引擎卡容器（原型 .engine-grid）
    QGridLayout* engines_grid_layout_ = nullptr;
    int engines_grid_columns_ = 0;
    bool engines_expanded_ = false;

    // 搜索栏
    QLineEdit* search_input_;
    QPushButton* search_button_;
    QPushButton* clear_button_;
    QComboBox* sort_combo_;

    // 过滤栏
    QComboBox* size_filter_;
    QLineEdit* min_size_edit_;
    QLineEdit* max_size_edit_;

    // 结果表格
    QTableWidget* results_table_;

    // 状态栏
    QLabel* status_label_;
    QLabel* result_count_label_;

    // 当前搜索结果
    QList<SearchResultItem> current_results_;

    // 搜索设置（引擎集合由 engines.json 驱动，此处只保留本页可控项）
    struct SearchSettings {
        QString sort_by = "relevance";   // relevance, size, date, seeders
        int max_results = 50;
    } settings_;

    // 搜索服务
    QSharedPointer<SearchService> search_service_;
};

class SniffResourcesPage final : public QWidget
{
    Q_OBJECT
public:
    explicit SniffResourcesPage(QWidget* parent = nullptr);

signals:
    void direct_download_requested(const QString& url, bool start_immediately);

protected:
    void showEvent(QShowEvent* event) override;

private:
    void refresh_sniff_resources();
};

} // namespace falcon::desktop
