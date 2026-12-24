/**
 * @file toast_host.hpp
 * @brief In-app toast stack (ui-next two-tier notification foreground layer)
 *
 * Token-styled card container docked at parent bottom-right: at most 3 cards
 * (oldest evicted first), 22x22 soft icon plate, top-right close button,
 * unified 6s lifetime with hover pause/resume and a 2px bottom progress bar.
 * Only close button, action button, or timeout closes a card (body clicks do not).
 */

#pragma once

#include "../utils/theme_tokens.hpp"

#include <QElapsedTimer>
#include <QFrame>
#include <QLabel>
#include <QProgressBar>
#include <QTimer>
#include <QVector>
#include <QWidget>

#include <functional>
#include <memory>
#include <vector>

namespace falcon::desktop {

struct ToastAction {
    QString label;
    std::function<void()> callback;
};

class ToastHost final : public QWidget
{
public:
    explicit ToastHost(QWidget* parent);
    ~ToastHost() override;

    /// Push one card (max 3 cards; oldest evicted when exceeding limit).
    void show_toast(const QString& title, const QString& message, bool error = false,
                    const QVector<ToastAction>& actions = {});

    /// Re-position container at parent bottom-right corner.
    void reposition();

    /// Apply semantic theme tokens (card/card_border/text/etc.) to all cards.
    void set_theme_tokens(const ThemeTokens& tokens);
    void apply_theme(ThemeType theme, ThemeFamily family);

    // Test/inspection helpers
    int card_count() const { return static_cast<int>(cards_.size()); }
    QWidget* card_at(int index) const;
    void set_timeout_ms_for_test(int ms) { timeout_ms_ = qMax(50, ms); }
    int timeout_ms() const { return timeout_ms_; }

protected:
    void resizeEvent(QResizeEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    struct CardState {
        QFrame* frame = nullptr;
        QLabel* title_label = nullptr;
        QProgressBar* progress = nullptr;
        QTimer* ticker = nullptr;
        QElapsedTimer running_elapsed;
        int duration_ms = 6000;
        int remaining_ms = 6000;
        bool hovered = false;
    };

    void remove_card_at(int index);
    void remove_card(QWidget* frame);
    void relayout_cards();
    void apply_styles_to(CardState& state);
    int current_elapsed_of(const CardState& state) const;
    void pause_card(CardState& state);
    void resume_card(CardState& state);

    std::vector<std::shared_ptr<CardState>> cards_;
    ThemeTokens tokens_;
    int timeout_ms_ = 6000;
};

} // namespace falcon::desktop
