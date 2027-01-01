#pragma once

#include "services/media_index.hpp"

#include <QAbstractButton>

namespace falcon::desktop::proto {

// The feature banner and the portrait tiles share art, keyboard activation
// and accessible names. A missing poster never initiates a network request.
class CinemaCover final : public QAbstractButton {
public:
    CinemaCover(const media::Entry& entry, bool banner, int versions, int variant, QWidget* parent);
    void set_art(const QImage& art);
    const QString& key() const { return entry_.poster_key; }
    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent*) override;

private:
    void draw_scene(QPainter& painter, QRectF area) const;
    void draw_text(QPainter& painter, QRect area, const QString& text, int pixels,
                   const QColor& color, bool bold = false) const;
    media::Entry entry_;
    QImage art_;
    bool banner_;
    int versions_;
    int theme_;
};

} // namespace falcon::desktop::proto
