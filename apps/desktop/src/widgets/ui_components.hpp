#pragma once

#include "utils/status_style.hpp"

#include <QAbstractScrollArea>
#include <QButtonGroup>
#include <QCheckBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QEvent>
#include <QFocusEvent>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QPushButton>
#include <QTableView>

namespace falcon::desktop::ui {

/**
 * @brief iOS 风格胶囊开关（原型 .switch），是 QCheckBox 的直接替换：
 * 成员类型/信号/isChecked/setChecked 全部兼容，仅外观改为
 * 「轨道 + 圆形拨钮」。颜色取自 widget 调色板（应用主题映射
 * Highlight=accent、HighlightedText=accent_text、WindowText=关态拨钮），
 * 主题切换经 PaletteChange 自动重绘。
 */
class SwitchButton final : public QCheckBox {
public:
    explicit SwitchButton(const QString& text = {}, QWidget* parent = nullptr)
        : QCheckBox(text, parent)
    {
        setProperty("drawsOwnFocusRing", true);
        setCursor(Qt::PointingHandCursor);
    }

    explicit SwitchButton(QWidget* parent)
        : SwitchButton(QString(), parent) {}

    QSize sizeHint() const override
    {
        const int text_w = text().isEmpty()
            ? 0
            : fontMetrics().horizontalAdvance(text()) + 8;
        return {kIndicatorW + text_w, qMax(kTrackH + 2 * kFocusMargin, fontMetrics().height())};
    }

    QSize minimumSizeHint() const override { return sizeHint(); }

protected:
    bool hitButton(const QPoint& pos) const override { return rect().contains(pos); }

    void focusInEvent(QFocusEvent* event) override
    {
        keyboard_focus_ = event->reason() == Qt::TabFocusReason ||
                          event->reason() == Qt::BacktabFocusReason ||
                          event->reason() == Qt::ShortcutFocusReason;
        QCheckBox::focusInEvent(event);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        keyboard_focus_ = false;
        update();
        QCheckBox::mousePressEvent(event);
    }

    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const qreal top = (height() - kTrackH) / 2.0;
        const QRectF track(kFocusMargin, top, kTrackW, kTrackH);
        const auto accent = palette().color(QPalette::Highlight);
        const auto accent_text = palette().color(QPalette::HighlightedText);
        const auto ink = palette().color(QPalette::WindowText);
        p.save();
        if (!isEnabled()) p.setOpacity(0.55);
        // 关态用文字色的浅底和描边，避免卡片色与分隔线色过近时拨钮消失。
        QColor fill = ink;
        fill.setAlphaF(0.09f);
        QColor outline = ink;
        outline.setAlphaF(0.55f);
        p.setPen(isChecked() ? QPen(Qt::NoPen) : QPen(outline, 1));
        p.setBrush(isChecked() ? accent : fill);
        const auto body = isChecked() ? track : track.adjusted(0.5, 0.5, -0.5, -0.5);
        p.drawRoundedRect(body, body.height() / 2, body.height() / 2);
        // 拨钮（右 = 开，左 = 关）
        const qreal d = kTrackH - 6;
        const qreal x = isChecked() ? track.right() - d - 3 : track.left() + 3;
        p.setPen(Qt::NoPen);
        p.setBrush(isChecked() ? accent_text : ink);
        p.drawEllipse(QRectF(x, top + 3, d, d));
        p.restore();
        // 为键盘焦点环预留完整空间，避免外扩的圆弧被控件边缘裁成四段。
        if (hasFocus() && keyboard_focus_) {
            p.setPen(QPen(palette().color(QPalette::Highlight), 1));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(track.adjusted(-2, -2, 2, 2),
                              kTrackH / 2.0 + 2, kTrackH / 2.0 + 2);
        }
        // 文本
        if (!text().isEmpty()) {
            p.setPen(palette().color(isEnabled() ? QPalette::WindowText
                                                 : QPalette::PlaceholderText));
            p.drawText(QRect(kIndicatorW + 8, 0, width() - kIndicatorW - 8, height()),
                       Qt::AlignVCenter | Qt::AlignLeft, text());
        }
    }

private:
    bool keyboard_focus_ = false;
    static constexpr int kTrackW = 38;
    static constexpr int kTrackH = 20;
    static constexpr int kFocusMargin = 3;
    static constexpr int kIndicatorW = kTrackW + 2 * kFocusMargin;
};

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
            // 表头会以自己的矩形背景盖住表格上方的圆角（实测：上两角呈直角、
            // 下两角正常），给水平表头单独套「仅上方两角圆角」的遮罩
            if (auto* view = qobject_cast<QTableView*>(object)) {
                if (auto* header = view->horizontalHeader()) {
                    constexpr qreal r = 12;
                    const QRectF hr(header->rect());
                    QPainterPath hp;
                    hp.moveTo(hr.left(), hr.bottom());
                    hp.lineTo(hr.left(), hr.top() + r);
                    hp.arcTo(hr.left(), hr.top(), 2 * r, 2 * r, 180, -90);
                    hp.lineTo(hr.right() - r, hr.top());
                    hp.arcTo(hr.right() - 2 * r, hr.top(), 2 * r, 2 * r, 90, -90);
                    hp.lineTo(hr.right(), hr.bottom());
                    hp.closeSubpath();
                    header->setMask(QRegion(hp.toFillPolygon().toPolygon()));
                }
            }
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
                     bool segmented = false, const char* host_name = nullptr,
                     const char* button_name = nullptr)
{
    auto* host = new QWidget(parent);
    auto* layout = new QHBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    if (host_name) {
        host->setObjectName(host_name);
        host->setAttribute(Qt::WA_StyledBackground, true);
    }
    if (segmented) {
        host->setObjectName("viewSegmented");
        // 普通 QWidget 不绘制样式表背景，必须显式打开 WA_StyledBackground
        // （否则分段选择器没有底纹，只剩几个透明按钮）
        host->setAttribute(Qt::WA_StyledBackground, true);
        layout->setContentsMargins(3, 3, 3, 3);
        layout->setSpacing(0);
    }
    for (int i = 0; i < labels.size(); ++i) {
        auto* item = button(labels.at(i), host,
                            button_name ? button_name
                                        : (segmented ? "viewSegmentButton" : "downloadState"));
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
