#pragma once

#include "services/media_catalog.hpp"

#include <QWidget>

class QButtonGroup;
class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QVBoxLayout;

namespace falcon::desktop::ui { class ElidedLabel; }
namespace falcon::desktop::proto {
class CinemaCover;

class CinemaPage final : public QWidget {
    Q_OBJECT
public:
    explicit CinemaPage(media::Catalog* catalog, QWidget* parent = nullptr);
    ~CinemaPage() override;

signals:
    void back_requested();
    void play_requested(const QString& path);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void change_filter();
    void rebuild();
    void layout_tiles();
    void refresh_state();
    void refresh_libraries();
    void show_settings();
    void open_details(const QList<media::Entry>& files);
    void load_art();
    media::Catalog* catalog_;
    QButtonGroup* filters_ = nullptr;
    QComboBox* library_ = nullptr;
    QLineEdit* search_ = nullptr;
    ui::ElidedLabel* state_ = nullptr;
    QPushButton* scan_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    QVBoxLayout* content_ = nullptr;
    QGridLayout* tiles_ = nullptr;
    QList<CinemaCover*> covers_;
    QHash<QString, QImage> art_;
    std::shared_ptr<std::atomic<bool>> cancelled_;
    int columns_ = 0;
    int page_ = 0;
};

} // namespace falcon::desktop::proto
