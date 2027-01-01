#pragma once
#include "services/media_catalog.hpp"

#include <QDialog>

class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTextBrowser;

namespace falcon::desktop {

class MediaDetailsDialog final : public QDialog {
    Q_OBJECT
public:
    MediaDetailsDialog(QList<media::Entry> files, media::Catalog* catalog, QWidget* parent = nullptr);

signals:
    void play_requested(const QString& path);

private:
    bool edit_metadata(const media::Entry& file);
    bool match_online(const media::Entry& file);
    void refresh_list();
    void refresh_detail();
    const media::Entry* selected() const;

    QList<media::Entry> files_;
    media::Catalog* catalog_;
    QComboBox* seasons_ = nullptr;
    QComboBox* subtitles_ = nullptr;
    QListWidget* versions_ = nullptr;
    QLabel* heading_ = nullptr;
    QLabel* path_ = nullptr;
    QLabel* source_ = nullptr;
    QTextBrowser* summary_ = nullptr;
    QPushButton* play_ = nullptr;
    QPushButton* locate_ = nullptr;
    QPushButton* favorite_ = nullptr;
    QPushButton* match_ = nullptr;
};
} // namespace falcon::desktop
