#pragma once

#include <QWidget>
#include <QVariantMap>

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

signals:
    void download_requested(const QString& url);
    void locate_requested(const QString& path);
    void counts_changed(int following, int favorites);
    void route_changed(const QString& route);

private:
    void render();
    void edit(QVariantMap record);
    void detail(const QVariantMap& record);
    void toggle(const QString& key, const QString& value);
    void save_record(const QVariantMap& record);
    QWidget* card(const QVariantMap& item, bool compact);
    QString scope_ = "library/guest/";
    QString name_, author_, route_;
    QVBoxLayout *root_, *list_ = nullptr;
    QLineEdit* query_ = nullptr;
    QComboBox *category_ = nullptr, *sort_ = nullptr;
    int section_ = 0;
};

} // namespace falcon::desktop
