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
    /// Inject share-withdraw confirm stub (for UIP-058 tests; default QMessageBox::warning with default No)
    void set_confirm_withdraw_for_test(std::function<bool(const QString& prompt)> handler);
    /// Visitor preview mode: 0 = own view, 1 = stranger, 2 = local friend (UIP-063)
    void set_visitor_mode(int mode);

signals:
    void download_requested(const QString& url);
    void locate_requested(const QString& path);
    void counts_changed(int following, int favorites);
    void route_changed(const QString& route);
    /// Header cross-route request (UIP-047: routed to MainWindow::open_workspace_page for unified login guard)
    void navigate_requested(const QString& route, const QString& author, int section);
    /// Other's profile "message" entry carries the author id (UIP-053)
    void chat_requested(const QString& author_id);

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
    int visitor_ = 0;
};

} // namespace falcon::desktop
