#pragma once

#include <QDialog>

class QListWidget;
class QCheckBox;

namespace falcon::desktop {
namespace media { class Catalog; }

class MediaSettingsDialog final : public QDialog {
    Q_OBJECT
public:
    explicit MediaSettingsDialog(media::Catalog* catalog, QWidget* parent = nullptr);

private:
    media::Catalog* catalog_;
    QListWidget* roots_ = nullptr;
    QCheckBox* local_ = nullptr;
};
} // namespace falcon::desktop
