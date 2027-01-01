#pragma once

#include <falcon/download_options.hpp>

#include <QDialog>
#include <QList>
#include <QPointer>
#include <QStringList>

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;

namespace falcon::desktop {
class DownloadService;

class BatchDownloadDialog final : public QDialog {
    Q_OBJECT
public:
    explicit BatchDownloadDialog(DownloadService* service, falcon::DownloadOptions defaults,
                                 const QStringList& urls, QWidget* parent = nullptr);

private:
    enum class State { Ready, Rejected, Sending, Created, Failed, Unconfirmed, Skipped, };
    struct Item {
        QString url;
        QString filename;
        QString group;
        State state = State::Ready;
    };

    void preview();
    void update_count();
    void load_text();
    void start();
    void send_next();
    void complete(quint64 ticket, bool created, quint64 id, const QString& error, bool unknown);
    void reject() override;

    QPointer<DownloadService> service_;
    falcon::DownloadOptions defaults_;
    QPlainTextEdit* input_;
    QLineEdit* directory_;
    QLabel* summary_;
    QLineEdit* selected_path_;
    QPushButton* submit_;
    QPushButton* close_;
    QPushButton* load_;
    QComboBox* groups_;
    QTableWidget* table_;
    QList<Item> items_;
    QList<int> queue_;
    int active_ = -1;
    quint64 ticket_ = 0;
    bool submitted_ = false;
};
} // namespace falcon::desktop
