#pragma once

class QCheckBox;
class QComboBox;
class QLabel;

#include <QWidget>
#include <QMap>
#include "services/account_client.hpp"
#include "services/nearby_browser.hpp"

class QButtonGroup;
class QVBoxLayout;
class QPlainTextEdit;
class QLineEdit;

namespace falcon::desktop {
class MessagesPage final : public QWidget {
    Q_OBJECT
public:
    explicit MessagesPage(QWidget* parent = nullptr);
    void set_contacts(const QList<FriendUser>& users);
    void select_contact(const QString& id);
    void receive(const QString& id, const QString& text);
    void reset();
signals:
    void transfer_requested();
    void unread_changed(int count);
private:
    struct Message { QString text; bool mine; QString time; };
    void refresh_list();
    void refresh_thread();
    void showEvent(QShowEvent* event) override;
    QVBoxLayout *contacts_, *thread_;
    QPlainTextEdit* editor_;
    QLineEdit* search_;
    QList<FriendUser> users_;
    QMap<QString, QList<Message>> history_;
    QMap<QString, int> unread_;
    QMap<QString, QString> drafts_;
    QString current_;
};

class NearbyBrowser;
class NearbyPage final : public QWidget {
    Q_OBJECT
public:
    explicit NearbyPage(QWidget* parent = nullptr);
signals:
    void pair_requested();
    void add_node_requested();
    void transfer_requested();
    void storage_requested();
    /// A discovered storage candidate carries its announced service type and
    /// endpoint into the authentication dialog. Nothing is persisted here.
    void storage_candidate_requested(const NearbyDevice& candidate);
    void localsend_send_requested(const NearbyDevice& candidate);
    void candidates_changed(const QList<NearbyDevice>& candidates);
private:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void reload_interfaces();
    void refresh();
    NearbyBrowser* browser_;
    QComboBox* networks_;
    QCheckBox* browse_;
    QLabel* status_;
    QVBoxLayout* devices_;
    QButtonGroup* tabs_;
};
} // namespace falcon::desktop
