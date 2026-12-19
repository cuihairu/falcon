#pragma once

#include "utils/status_style.hpp"

#include <QAbstractScrollArea>
#include <QButtonGroup>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QPushButton>

namespace falcon::desktop::ui {

class ElidedLabel final : public QLabel {
public:
    explicit ElidedLabel(const QString& text, QWidget* parent = nullptr) : QLabel(parent)
    {
        setTextFormat(Qt::PlainText);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        set_value(text);
    }

    void set_value(const QString& text)
    {
        value_ = text;
        setToolTip(text);
        setAccessibleName(text);
        elide();
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        elide();
    }

    void changeEvent(QEvent* event) override
    {
        QLabel::changeEvent(event);
        if (event->type() == QEvent::FontChange) elide();
    }

private:
    void elide()
    {
        setText(fontMetrics().elidedText(value_, Qt::ElideRight, contentsRect().width()));
    }
    QString value_;
};

// A QSS chunk with a 3px radius cannot round the ends of a 5px track.
// Paint both paths in logical pixels and clip short fills to the same capsule.
class ProgressBar final : public QProgressBar {
public:
    explicit ProgressBar(QWidget* parent = nullptr) : QProgressBar(parent)
    {
        setRange(0, 100);
        setTextVisible(false);
        setFixedHeight(5);
    }

    void set_status(falcon::TaskStatus status)
    {
        if (status_ == status) return;
        status_ = status;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        const auto& t = semantic::tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const qreal radius = height() / 2.0;
        QPainterPath track;
        track.addRoundedRect(QRectF(rect()), radius, radius);
        painter.fillPath(track, t.track);
        if (value() <= 0) return;
        const QColor ink = status_ == falcon::TaskStatus::Failed ? t.danger
                         : status_ == falcon::TaskStatus::Paused ? t.text_secondary : t.accent;
        const qreal length = width() * value() / 100.0;
        painter.setClipPath(track);
        painter.setBrush(ink);
        painter.setPen(Qt::NoPen);
        painter.drawRoundedRect(QRectF(0, 0, length, height()), radius, radius);
    }

private:
    falcon::TaskStatus status_ = falcon::TaskStatus::Pending;
};

// The viewport and header are children of the table. A stylesheet radius
// only clips the frame itself, leaving square header and selection corners.
class TableCorners final : public QObject {
public:
    explicit TableCorners(QAbstractScrollArea* table) : QObject(table)
    {
        table->installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* object, QEvent* event) override
    {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show) {
            auto* table = static_cast<QAbstractScrollArea*>(object);
            QPainterPath path;
            path.addRoundedRect(QRectF(table->rect()), 12, 12);
            table->setMask(QRegion(path.toFillPolygon().toPolygon()));
        }
        return false;
    }
};

inline QPushButton* button(const QString& text, QWidget* parent,
                           const char* style = "downloadBatchButton")
{
    auto* result = new QPushButton(text, parent);
    result->setObjectName(style);
    result->setCursor(Qt::PointingHandCursor);
    result->setAutoDefault(false);
    return result;
}

inline QLabel* label(const QString& text, QWidget* parent, const char* style = "bodyText")
{
    auto* result = new QLabel(text, parent);
    result->setTextFormat(Qt::PlainText);
    result->setObjectName(style);
    return result;
}

inline QLineEdit* search_field(const QString& hint, QWidget* parent)
{
    auto* search = new QLineEdit(parent);
    search->setPlaceholderText(hint);
    search->setAccessibleName(hint);
    search->setClearButtonEnabled(true);
    search->setObjectName("downloadFilter");
    search->setFixedHeight(32);
    return search;
}

inline QHBoxLayout* page_header(const QString& title, QWidget* parent)
{
    auto* row = new QHBoxLayout;
    row->setSpacing(10);
    auto* heading = label(title, parent, "pageTitle");
    heading->setMinimumHeight(36);
    row->addWidget(heading);
    row->addStretch();
    return row;
}

inline QWidget* tabs(QButtonGroup* group, const QStringList& labels, QWidget* parent,
                     bool segmented = false)
{
    auto* host = new QWidget(parent);
    auto* layout = new QHBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    if (segmented) {
        host->setObjectName("viewSegmented");
        layout->setContentsMargins(3, 3, 3, 3);
        layout->setSpacing(0);
    }
    for (int i = 0; i < labels.size(); ++i) {
        auto* item = button(labels.at(i), host, segmented ? "viewSegmentButton" : "downloadState");
        item->setCheckable(true);
        group->addButton(item, i);
        item->setChecked(i == 0);
        layout->addWidget(item);
    }
    return host;
}

inline QLabel* file_mark(const QString& suffix, QWidget* parent, int size = 40)
{
    auto* mark = label(suffix.isEmpty() ? QObject::tr("文件") : suffix.left(4).toUpper(),
                       parent, "cardExtension");
    mark->setAlignment(Qt::AlignCenter);
    mark->setFixedSize(size, size);
    return mark;
}

inline void clear_layout(QLayout* layout)
{
    while (auto* item = layout->takeAt(0)) {
        if (auto* child = item->widget()) {
            child->hide();
            child->deleteLater();
        } else if (auto* nested = item->layout()) {
            clear_layout(nested);
        }
        delete item;
    }
}

} // namespace falcon::desktop::ui
