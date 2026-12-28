#pragma once

#include <QEvent>
#include <QPainter>
#include <QAbstractTextDocumentLayout>
#include <QMimeData>
#include <QScrollBar>
#include <QTextEdit>
#include <QTextDocumentFragment>
#include <QRegularExpression>
#include <QSyntaxHighlighter>
#include <QTextBlock>

namespace falcon::desktop::ui {

class JsonHighlighter final : public QSyntaxHighlighter {
public:
    explicit JsonHighlighter(QTextEdit* view)
        : QSyntaxHighlighter(view->document()), view_(view) {}

private:
    void highlightBlock(const QString& line) override
    {
        static const QRegularExpression tokens(QStringLiteral(
            R"json(("(?:\\.|[^"\\])*")(?=\s*:)|("(?:\\.|[^"\\])*")|(-?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?|true|false|null))json"));
        const bool dark = view_->palette().color(QPalette::Base).lightness() < 128;
        auto matches = tokens.globalMatch(line);
        while (matches.hasNext()) {
            const auto match = matches.next();
            const auto color = match.capturedStart(1) >= 0 ? (dark ? 0x91caff : 0x175ca6)
                             : match.capturedStart(2) >= 0 ? (dark ? 0x8edbb2 : 0x126644)
                                                           : (dark ? 0xe6b4ff : 0x803ca2);
            setFormat(match.capturedStart(), match.capturedLength(), QColor::fromRgb(color));
        }
    }

    QTextEdit* view_;
};

// The gutter is a sibling of the text viewport. Neither selection nor copy
// ever sees the line numbers.
class McpConfigPreview final : public QTextEdit {
public:
    explicit McpConfigPreview(QWidget* parent, bool fit_content = false) : QTextEdit(parent)
    {
        setReadOnly(true);
        setAcceptRichText(false);
        setStyleSheet(QStringLiteral(
            "QTextEdit { font-family: 'Cascadia Mono', 'Consolas', 'Menlo', 'DejaVu Sans Mono', monospace;"
            " font-size: 15px; padding: 4px; }"));
        document()->setDocumentMargin(14);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        gutter_ = new QWidget(this);
        gutter_->setAttribute(Qt::WA_TransparentForMouseEvents);
        gutter_->installEventFilter(this);
        connect(verticalScrollBar(), &QScrollBar::valueChanged, gutter_, [this] { gutter_->update(); });
        connect(document(), &QTextDocument::blockCountChanged, this, [this] { layout_gutter(); });
        connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
                this, [this, fit_content](const QSizeF& size) {
                    if (fit_content) setFixedHeight(qCeil(size.height()) + 2 * frameWidth() + 12);
                    gutter_->update();
                });
        layout_gutter();
    }

    void set_config(const QString& text, bool json)
    {
        if (json && !highlight_) highlight_ = new JsonHighlighter(this);
        if (!json && highlight_) {
            delete highlight_;
            highlight_ = nullptr;
        }
        if (text == toPlainText()) return;
        setPlainText(text);
        QTextCursor cursor(document());
        cursor.select(QTextCursor::Document);
        QTextBlockFormat lines;
        lines.setLineHeight(150, QTextBlockFormat::ProportionalHeight);
        cursor.mergeBlockFormat(lines);
        moveCursor(QTextCursor::Start);
    }

protected:
    QMimeData* createMimeDataFromSelection() const override
    {
        auto* mime = new QMimeData;
        mime->setText(textCursor().selection().toPlainText());
        return mime;
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QTextEdit::resizeEvent(event);
        layout_gutter();
    }

    void changeEvent(QEvent* event) override
    {
        QTextEdit::changeEvent(event);
        if (event->type() == QEvent::PaletteChange && highlight_) highlight_->rehighlight();
        if (event->type() == QEvent::FontChange && gutter_) layout_gutter();
    }

    bool eventFilter(QObject* obj, QEvent* event) override
    {
        if (obj != gutter_ || event->type() != QEvent::Paint)
            return QTextEdit::eventFilter(obj, event);
        QPainter p(gutter_);
        p.setPen(palette().color(QPalette::Mid));
        p.drawLine(gutter_->width() - 1, 0, gutter_->width() - 1, gutter_->height());
        p.setFont(font());
        p.setPen(palette().color(QPalette::PlaceholderText));
        for (auto block = cursorForPosition(QPoint(0, 0)).block(); block.isValid(); block = block.next()) {
            const auto y = cursorRect(QTextCursor(block)).top();
            if (y >= gutter_->height()) break;
            p.drawText(QRectF(0, y, gutter_->width() - 12, fontMetrics().height()),
                       Qt::AlignRight | Qt::AlignVCenter, QString::number(block.blockNumber() + 1));
        }
        return true;
    }

private:
    void layout_gutter()
    {
        const int w = fontMetrics().horizontalAdvance(QLatin1Char('9')) *
                      qMax(2, int(QString::number(document()->blockCount()).size())) + 24;
        if (viewportMargins().left() != w) setViewportMargins(w, 0, 0, 0);
        const auto area = viewport()->geometry();
        gutter_->setGeometry(area.left() - w, area.top(), w, area.height());
    }

    QWidget* gutter_ = nullptr;
    JsonHighlighter* highlight_ = nullptr;
};

} // namespace falcon::desktop::ui
