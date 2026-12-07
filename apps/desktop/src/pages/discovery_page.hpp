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
#include <QGroupBox>
#include <QLabel>
#include <QTabWidget>
#include <QSharedPointer>

#include "../services/search_service.hpp"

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

signals:
    void configured_download_requested(const QString& url);
    void direct_download_requested(const QString& url, bool start_immediately);
    /// 「管理资源站」→ 请求宿主切到设置页的资源搜索组
    void manage_engines_requested();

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
    QGroupBox* create_engines_box();   // 已启用资源站（可折叠）
    void refresh_engines_box();        // 从 engines.json 刷新站点清单
    void create_results_table();
    QWidget* create_status_bar();

    // 解析并显示搜索结果
    void display_results(const QList<SearchResultItem>& results);
    void request_configured_download_for_row(int row);
    int add_selected_items(bool start_immediately);

    // 格式化数字显示
    QString format_number(int num) const;

    // 控件
    QWidget* search_bar_;
    QWidget* filter_bar_;
    QGroupBox* engines_box_ = nullptr;   // 已启用资源站折叠区
    QLabel* engines_detail_ = nullptr;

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

} // namespace falcon::desktop
