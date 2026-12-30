/**
 * @file toast_host.cpp
 * @brief Token-styled multi-card ToastHost implementation (UIP-082)
 */

#include "toast_host.hpp"

#include "utils/icon_utils.hpp"

#include <QHBoxLayout>
#include <QPushButton>
#include <QResizeEvent>
#include <QVBoxLayout>

namespace falcon::desktop {

namespace {

constexpr int kMaxCards = 3;
constexpr int kMarginRight = 24;
constexpr int kMarginBottom = 24;
constexpr int kCardWidth = 360;

// Card frame that forwards hover enter/leave without closing on body clicks.
class ToastCardFrame final : public QFrame
{
public:
    using QFrame::QFrame;
    std::function<void(bool)> hover_handler;

protected:
    void enterEvent(QEnterEvent* event) override
    {
        if (hover_handler) hover_handler(true);
        QFrame::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override
    {
        if (hover_handler) hover_handler(false);
        QFrame::leaveEvent(event);
    }
};

} // namespace

ToastHost::ToastHost(QWidget* parent)
    : QWidget(parent),
      tokens_(tokens_for(ThemeFamily::Warm, ThemeType::Light))
{
    setObjectName(QStringLiteral("toastHost"));
    setAttribute(Qt::WA_StyledBackground, true);
    setStyleSheet(QStringLiteral("background: transparent;"));
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(8);
    hide();
}

ToastHost::~ToastHost() = default;

QWidget* ToastHost::card_at(int index) const
{
    if (index < 0 || index >= static_cast<int>(cards_.size())) return nullptr;
    return cards_[index]->frame;
}

int ToastHost::current_elapsed_of(const CardState& state) const
{
    if (state.hovered) return state.remaining_ms;
    return state.remaining_ms - static_cast<int>(state.running_elapsed.elapsed());
}

void ToastHost::set_theme_tokens(const ThemeTokens& tokens)
{
    tokens_ = tokens;
    setStyleSheet(QStringLiteral("background: transparent;"));
    for (auto& s : cards_) apply_styles_to(*s);
}

void ToastHost::apply_theme(ThemeType theme, ThemeFamily family)
{
    set_theme_tokens(tokens_for(family, theme));
}

void ToastHost::apply_styles_to(CardState& s)
{
    s.frame->setStyleSheet(
        QStringLiteral("QFrame#toastCard { background-color: %1; border: 1px solid %2;"
                       " border-radius: 10px; }")
            .arg(tokens_.card.name(), tokens_.card_border.name()));
    s.title_label->setStyleSheet(
        QStringLiteral("color: %1; font-size: 12px; font-weight: 700;"
                       " background: transparent; border: none;").arg(tokens_.text.name()));
    if (auto* msg = s.frame->findChild<QLabel*>(QStringLiteral("toastMessageLabel"))) {
        msg->setStyleSheet(
            QStringLiteral("color: %1; font-size: 12px; background: transparent; border: none;")
                .arg(tokens_.text_secondary.name()));
    }
    if (auto* close = s.frame->findChild<QPushButton*>(QStringLiteral("toastCloseButton"))) {
        close->setStyleSheet(
            QStringLiteral("QPushButton#toastCloseButton { background: transparent; border: none;"
                           " color: %1; font-size: 14px; }"
                           "QPushButton#toastCloseButton:hover { color: %2; }")
                .arg(tokens_.text_secondary.name(), tokens_.text.name()));
    }
    if (s.progress) {
        s.progress->setStyleSheet(
            QStringLiteral("QProgressBar#toastCountdownBar { background: %1; border: none; border-radius: 1px; }"
                           "QProgressBar#toastCountdownBar::chunk { background: %2; border: none; border-radius: 1px; }")
                .arg(tokens_.track.name(), tokens_.accent.name()));
    }
}

void ToastHost::show_toast(const QString& title, const QString& message, bool error,
                           const QVector<ToastAction>& actions)
{
    while (static_cast<int>(cards_.size()) >= kMaxCards) {
        remove_card_at(0);  // FIFO: evict oldest card
    }

    auto state = std::make_shared<CardState>();
    auto* card = new ToastCardFrame(this);
    state->frame = card;
    card->setObjectName(QStringLiteral("toastCard"));
    card->setProperty("isToastCard", true);
    card->setFixedWidth(kCardWidth);
    card->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Maximum);
    card->setAttribute(Qt::WA_StyledBackground, true);

    auto* outer = new QVBoxLayout(card);
    outer->setContentsMargins(0, 0, 0, 2);
    outer->setSpacing(0);

    auto* body = new QHBoxLayout;
    body->setContentsMargins(12, 10, 10, 8);
    body->setSpacing(10);

    // 22x22 soft icon plate
    auto* plate = new QLabel(card);
    plate->setObjectName(QStringLiteral("toastIconPlate"));
    plate->setFixedSize(22, 22);
    plate->setAlignment(Qt::AlignCenter);
    plate->setAttribute(Qt::WA_StyledBackground, true);
    const QColor soft_bg = error ? tokens_.danger_soft : tokens_.accent_soft;
    plate->setStyleSheet(QStringLiteral("QLabel#toastIconPlate { background-color: %1; border-radius: 6px; }")
                             .arg(soft_bg.name()));
    plate->setPixmap(icons::themed(error ? icons::Id::AlertCircle : icons::Id::CheckCircle,
                                   error ? icons::ColorRole::Danger : icons::ColorRole::Accent)
                         .pixmap(14, 14));
    body->addWidget(plate, 0, Qt::AlignTop);

    auto* texts = new QVBoxLayout;
    texts->setSpacing(4);
    auto* top_line = new QHBoxLayout;
    top_line->setSpacing(6);
    state->title_label = new QLabel(title, card);
    state->title_label->setObjectName(QStringLiteral("toastTitleLabel"));
    state->title_label->setTextFormat(Qt::PlainText);
    top_line->addWidget(state->title_label, 1);

    auto* close_btn = new QPushButton(QStringLiteral("×"), card);
    close_btn->setObjectName(QStringLiteral("toastCloseButton"));
    close_btn->setFixedSize(20, 20);
    close_btn->setCursor(Qt::PointingHandCursor);
    top_line->addWidget(close_btn, 0, Qt::AlignTop);
    texts->addLayout(top_line);

    auto* msg = new QLabel(message, card);
    msg->setObjectName(QStringLiteral("toastMessageLabel"));
    msg->setWordWrap(true);
    msg->setTextFormat(Qt::PlainText);
    texts->addWidget(msg);

    if (!actions.isEmpty()) {
        auto* action_row = new QHBoxLayout;
        action_row->setSpacing(6);
        for (const auto& act : actions) {
            auto* btn = new QPushButton(act.label, card);
            btn->setObjectName(QStringLiteral("toastActionButton"));
            btn->setCursor(Qt::PointingHandCursor);
            QPointer<QFrame> guard(card);
            auto cb = act.callback;
            connect(btn, &QPushButton::clicked, card, [this, guard, cb]() {
                if (cb) cb();
                if (guard) remove_card(guard.data());
            });
            action_row->addWidget(btn);
        }
        action_row->addStretch(1);
        texts->addLayout(action_row);
    }
    body->addLayout(texts, 1);
    outer->addLayout(body);

    // 2px bottom countdown thin bar
    state->progress = new QProgressBar(card);
    state->progress->setObjectName(QStringLiteral("toastCountdownBar"));
    state->progress->setRange(0, 1000);
    state->progress->setValue(1000);
    state->progress->setTextVisible(false);
    state->progress->setFixedHeight(2);
    outer->addWidget(state->progress, 0);

    apply_styles_to(*state);
    QPointer<QFrame> guard(card);
    connect(close_btn, &QPushButton::clicked, card, [this, guard]() {
        if (guard) remove_card(guard.data());
    });

    state->duration_ms = timeout_ms_;
    state->remaining_ms = timeout_ms_;
    state->ticker = new QTimer(card);
    state->ticker->setInterval(40);
    state->ticker->setSingleShot(false);
    state->running_elapsed.start();

    connect(state->ticker, &QTimer::timeout, card, [this, state, guard]() {
        if (!guard) return;
        const int left = current_elapsed_of(*state);
        if (left <= 0) {
            remove_card(guard.data());
            return;
        }
        state->progress->setValue(qBound(0, state->duration_ms > 0
            ? (left * 1000 / state->duration_ms) : 0, 1000));
    });

    card->hover_handler = [this, state, guard](bool entered) {
        if (!guard) return;
        if (entered) {
            if (!state->hovered) pause_card(*state);
        } else {
            if (state->hovered) resume_card(*state);
        }
    };

    if (auto* v = qobject_cast<QVBoxLayout*>(layout())) v->addWidget(card);
    cards_.push_back(state);
    state->ticker->start();
    relayout_cards();
    show();
    raise();
}

void ToastHost::pause_card(CardState& state)
{
    if (state.hovered) return;
    state.hovered = true;
    state.remaining_ms = qMax(0, state.remaining_ms - static_cast<int>(state.running_elapsed.elapsed()));
    if (state.ticker) state.ticker->stop();
}

void ToastHost::resume_card(CardState& state)
{
    if (!state.hovered) return;
    state.hovered = false;
    state.running_elapsed.restart();
    if (state.remaining_ms <= 0) {
        remove_card(state.frame);
        return;
    }
    if (state.ticker) state.ticker->start();
}

void ToastHost::remove_card_at(int index)
{
    if (index < 0 || index >= static_cast<int>(cards_.size())) return;
    auto entry = cards_[index];
    cards_.erase(cards_.begin() + index);
    if (entry && entry->frame) {
        if (entry->ticker) entry->ticker->stop();
        if (auto* v = qobject_cast<QVBoxLayout*>(layout())) v->removeWidget(entry->frame);
        entry->frame->hide();
        entry->frame->deleteLater();
    }
    relayout_cards();
}

void ToastHost::remove_card(QWidget* frame)
{
    for (size_t i = 0; i < cards_.size(); ++i) {
        if (cards_[i]->frame == frame) {
            remove_card_at(static_cast<int>(i));
            return;
        }
    }
}

void ToastHost::relayout_cards()
{
    auto* v = qobject_cast<QVBoxLayout*>(layout());
    if (v) {
        for (auto& s : cards_) {
            if (s->frame && v->indexOf(s->frame) < 0) v->addWidget(s->frame);
        }
    }
    if (cards_.empty()) {
        adjustSize();
        hide();
        return;
    }
    // Lock each card to its own content height before sizing the host. A plain
    // adjustSize() lets QVBoxLayout shrink Maximum-policy cards to share the
    // previous host height, clipping wrapped text and action buttons.
    int total_height = 0;
    for (auto& s : cards_) {
        if (!s->frame) continue;
        s->frame->setFixedWidth(kCardWidth);
        if (auto* card_layout = s->frame->layout()) card_layout->activate();
        const int card_height = qMax(1, s->frame->sizeHint().height());
        s->frame->setFixedHeight(card_height);
        total_height += card_height;
    }
    const int spacing = v ? v->spacing() : 0;
    total_height += spacing * (static_cast<int>(cards_.size()) - 1);
    if (v) v->activate();
    setFixedWidth(kCardWidth);
    resize(kCardWidth, qMax(total_height, 10));
    reposition();
}

void ToastHost::reposition()
{
    QWidget* p = parentWidget();
    if (!p) return;
    const int h = height();
    move(qMax(0, p->width() - width() - kMarginRight),
         qMax(0, p->height() - h - kMarginBottom));
}

void ToastHost::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
}

void ToastHost::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
}

} // namespace falcon::desktop
