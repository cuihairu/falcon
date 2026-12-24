#pragma once

#include <functional>
#include <QWidget>
#include <QVariantMap>
#include <functional>

class QComboBox;
class QLineEdit;
class QVBoxLayout;

namespace falcon::desktop {

class LibraryPage final : public QWidget {
    Q_OBJECT
public:
    explicit LibraryPage(QWidget* parent = nullptr);
    void set_identity(const QString& id, const QString& name);
    void open(const QString& route, const QString& author = {}, int section = 0);
    void publish(const QString& path);
    void refresh_counts();
    /// 注入「撤销分享」二次确认桩（UIP-058 测试用；默认 QMessageBox::warning 默认 No）
    void set_confirm_withdraw_for_test(std::function<bool(const QString& prompt)> handler);

signals:
    void download_requested(const QString& url);
    void locate_requested(const QString& path);
    void counts_changed(int following, int favorites);
    void route_changed(const QString& route);
    /// 页头跨路由请求（UIP-047：交 MainWindow::open_workspace_page 统一裁决登录守卫）
    void navigate_requested(const QString& route, const QString& author, int section);

private:
    void render();
    void edit(QVariantMap record);
    void detail(const QVariantMap& record);
    void toggle(const QString& key, const QString& value);
    void save_record(const QVariantMap& record);
    bool confirm_withdraw(const QString& prompt);
    QWidget* card(const QVariantMap& item, bool compact);
    QString scope_ = "library/guest/";
    QString name_, author_, route_;
    QVBoxLayout *root_, *list_ = nullptr;
    QLineEdit* query_ = nullptr;
    QComboBox *category_ = nullptr, *sort_ = nullptr;
    int section_ = 0;
    std::function<bool(const QString&)> confirm_withdraw_handler_;
};

} // namespace falcon::desktop
