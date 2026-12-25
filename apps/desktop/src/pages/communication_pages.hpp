#pragma once

class QCheckBox;
class QComboBox;
class QLabel;

#include <QWidget>
#include <QMap>
#include <QVariant>
#include <QSet>
#include "services/account_client.hpp"
#include "services/nearby_browser.hpp"
#include "services/local_store.hpp"
#include <QVector>

class QButtonGroup;
class QVBoxLayout;
class QPlainTextEdit;
class QLineEdit;
class QPushButton;

namespace falcon::desktop {
class MessagesPage final : public QWidget {
    Q_OBJECT
public:
    explicit MessagesPage(QWidget* parent = nullptr);
    void set_contacts(const QList<FriendUser>& users);
    /// Set explicitly offline friends returned by cloud friends_loaded (local friends with online=false excluded)
    void set_offline_known_ids(const QSet<QString>& ids);
    QList<FriendUser> contacts() const { return users_; }
    void select_contact(const QString& id);
    void receive(const QString& id, const QString& text);
    void set_account_state(bool enabled, bool signed_in);
    void show_system();
    void show_friends();
    void record_event(const QString& title, const QString& detail, bool error = false);
    void record_download_error(const QString& name, const QString& reason);
    void reset();
    /// Currently open conversation (UIP-052)
    QString current_contact_id() const { return current_; }
signals:
    /// Send file entry carries the open conversation so the Airdrop page can
    /// preselect the matching paired receiver (UIP-052)
    void transfer_requested(const QString& contact_id, const QString& contact_name);
    void unread_changed(int count);
    /// Conversation avatar click: open the contact's profile (UIP-054)
    void profile_requested(const QString& id);
    void login_requested();
    void friends_requested();
    /// 好友消息提示条「管理同步设备」→ 跨设备页
    void cross_device_requested();
private:
    void refresh_events();
    void update_unread();
    void save_events();
    QButtonGroup* tabs_;
    QWidget *events_frame_, *friends_frame_, *sync_notice_ = nullptr;
    QVBoxLayout* event_rows_;
    QPushButton* read_all_;
    QVariantList events_;
    bool signed_in_ = false;
    struct Message { QString text; bool mine; QString time; };
    void refresh_list();
    void refresh_thread();
    void showEvent(QShowEvent* event) override;
    QVBoxLayout *contacts_, *thread_;
    QPlainTextEdit* editor_;
    QLineEdit* search_;
    QList<FriendUser> users_;
    QSet<QString> offline_known_;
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
    /// Inject paired device list (daemon ledger when available; UIP-026)
    void set_paired_devices(const QVector<PairedDevice>& devices);
signals:
    void pair_requested();
    /// Unpaired compatible row Pair button: carries peer RPC endpoint address (UIP-035)
    void pair_endpoint_requested(const QString& address);
    /// Paired row Send file: carries device id (UIP-035)
    void transfer_to_requested(const QString& device_id);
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
    QVector<PairedDevice> paired_devices_;
    bool paired_devices_injected_ = false;
    QVector<PairedDevice> effective_paired_devices() const;
    NearbyBrowser* browser_;
    QComboBox* networks_;
    QCheckBox* browse_;
    QPushButton* reload_button_ = nullptr;
    QWidget* tabs_container_ = nullptr;
    QLabel* status_;
    QVBoxLayout* devices_;
    /// Discovery-off empty state: filter hidden, enable-in-place card
    void show_discovery_off_state();
    QButtonGroup* tabs_;
};
} // namespace falcon::desktop
