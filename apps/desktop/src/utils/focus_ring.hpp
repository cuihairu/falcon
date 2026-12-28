#pragma once

#include "theme_tokens.hpp"

#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRadioButton>
#include <QStyle>
#include <QStyleOptionButton>
#include <QTextEdit>

namespace falcon::desktop {

// A sibling can paint outside the control without changing its layout or shadow.
class FocusRing final : public QWidget {
public:
    static QWidget* target(QWidget* w)
    {
        if (!w || w->isWindow() || w->property("drawsOwnFocusRing").toBool()) return nullptr;
        if (qobject_cast<QLineEdit*>(w)) {
            auto* parent = w->parentWidget();
            if (qobject_cast<QAbstractSpinBox*>(parent) || qobject_cast<QComboBox*>(parent))
                return parent;
            return w;
        }
        if (qobject_cast<QComboBox*>(w) || qobject_cast<QAbstractSpinBox*>(w) ||
            qobject_cast<QTextEdit*>(w) || qobject_cast<QPlainTextEdit*>(w) ||
            qobject_cast<QCheckBox*>(w) || qobject_cast<QRadioButton*>(w))
            return w;
        const auto name = w->objectName();
        return name == "taskCard" || name == "viewSegmentButton" ||
               name == "downloadBatchButton" ? w : nullptr;
    }

    FocusRing(QWidget* control, const ThemeTokens& tokens)
        : QWidget(control->parentWidget()), control_(control), color_(tokens.accent_ring),
          radius_(control->objectName() == "taskCard" ? tokens.shape.radius_card
                                                      : tokens.shape.radius_control)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
        control->installEventFilter(this);
        connect(control, &QObject::destroyed, this, &QWidget::hide);
        align();
    }

    void retire()
    {
        if (control_) control_->removeEventFilter(this);
        hide();
        deleteLater();
    }

private:
    void align()
    {
        if (!control_ || !control_->isVisible() || control_->parentWidget() != parentWidget()) {
            hide();
            return;
        }
        QRect box = control_->rect();
        const bool radio = qobject_cast<QRadioButton*>(control_.data()) != nullptr;
        if (radio || qobject_cast<QCheckBox*>(control_.data())) {
            QStyleOptionButton option;
            option.initFrom(control_);
            box = control_->style()->subElementRect(
                radio ? QStyle::SE_RadioButtonIndicator : QStyle::SE_CheckBoxIndicator,
                &option, control_);
            radius_ = radio ? box.height() / 2 : 4;
        }
        box.translate(control_->pos());
        setGeometry(box.adjusted(-spread, -spread, spread, spread));
        show();
        raise();
    }

    bool eventFilter(QObject*, QEvent* event) override
    {
        switch (event->type()) {
        case QEvent::Move:
        case QEvent::Resize:
        case QEvent::Show:
        case QEvent::ParentChange:
        case QEvent::LayoutDirectionChange:
            align();
            break;
        case QEvent::Hide:
            hide();
            break;
        default: break;
        }
        return false;
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(color_, spread));
        constexpr qreal half = spread / 2.0;
        painter.drawRoundedRect(QRectF(rect()).adjusted(half, half, -half, -half),
                                radius_ + half, radius_ + half);
    }

    static constexpr int spread = 3;
    QPointer<QWidget> control_;
    QColor color_;
    int radius_;
};

} // namespace falcon::desktop
