/**
 * @file top_bar.hpp
 * @brief 顶部工具栏组件(Fluent 风格,兼作无边框窗口拖动区)
 * @author Falcon Team
 * @date 2026-04-15
 */

#pragma once

#include <QWidget>
#include <QPushButton>
#include <QLineEdit>
#include <QLabel>
#include <QList>

#include "../services/global_search_service.hpp"

class QListWidget;
class QLabel;

namespace falcon::desktop {

/**
 * @brief 顶部工具栏
 *
 * 包含:
 * - 品牌标识 + 搜索框
 * - 导航、登录、消息和账号
 * - 窗口控制按钮(最小化、最大化/还原、关闭,SVG 图标)
 *
 * 空白区左键拖动移动窗口,双击切换最大化(QLineEdit/QPushButton
 * 自消费鼠标事件,天然不冲突)。
 */
class TopBar : public QWidget {
    Q_OBJECT

public:
    explicit TopBar(QWidget* parent = nullptr);
    ~TopBar() override;

    /** 窗口最大化状态变化时由 MainWindow 同步(切换最大化/还原图标) */
    void set_maximized(bool maximized);

    void set_account_state(bool enabled, bool signed_in);
    void set_avatar(const QString& name, const QString& path = {});
    void set_unread_count(int count);
    void set_sidebar_width(int width);
    void set_search_results(const QList<GlobalSearchResult>& results,
                            const QString& empty_message = QString());
    void hide_search_popup();
    /// Clear search input and close popup (UIP-006)
    void clear_search();
    void reopen_search_popup();
    bool activate_first_search_result();
    QString search_text() const;
    GlobalSearchCategory search_category() const { return search_category_; }
    bool search_popup_visible() const;
    void set_search_status(const QString& message);

signals:
    void newTaskClicked();
    /// Submit a global keyword search or a supported download link.
    void searchRequested(const QString& text, int category);
    void searchPreviewRequested(const QString& text, int category);
    void searchResultActivated(const QString& action, const QString& value);
    void webSearchRequested(const QString& text);
    void sidebarToggled();
    void refreshRequested();
    void loginClicked();
    void accountClicked();
    void messagesClicked();
    void pluginsClicked();
    /// 顶栏文件夹图标：直达「我的资源」（内置资源管理器），位于插件市场前
    void libraryClicked();
    void minimizeClicked();
    void maximizeClicked();
    void closeClicked();

protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void setup_ui();
    void update_window_button_icons();
    void show_search_popup();
    void update_search_popup_position();

    QWidget* brand_area_ = nullptr;
    QLabel* brand_mark_ = nullptr;
    QLabel* brand_title_ = nullptr;
    // 搜索相关
    QLineEdit* search_edit_ = nullptr;
    QPushButton* nav_toggle_ = nullptr;
    QPushButton* login_ = nullptr;
    QPushButton* account_ = nullptr;
    QPushButton* messages_ = nullptr;
    QLabel* unread_ = nullptr;
    QWidget* search_popup_ = nullptr;
    QListWidget* search_results_ = nullptr;
    QLabel* search_empty_ = nullptr;
    QPushButton* web_search_action_ = nullptr;
    QLabel* search_status_ = nullptr;
    QList<QPushButton*> search_category_buttons_;
    GlobalSearchCategory search_category_ = GlobalSearchCategory::All;

    // 窗口控制
    QPushButton* minimize_button_ = nullptr;
    QPushButton* maximize_button_ = nullptr;
    QPushButton* close_button_ = nullptr;

    bool maximized_ = false;
};

} // namespace falcon::desktop
