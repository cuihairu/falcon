/**
 * @file toast_host.hpp
 * @brief 应用内 toast（ui-next 两层通知模型的前台层）
 *
 * 前台 → 仅应用内 toast（主窗底部居中浮层，自动消隐）；
 * 后台 / 托盘 → 系统通知（MainWindow 按设置裁决后调用本组件）。
 * 中性深色卡片 + 语义色侧条，两主题下都可读，不随主题令牌重渲。
 *
 * @author Falcon Team
 * @date 2026-12-23
 */

#pragma once

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

namespace falcon::desktop {

class ToastHost final : public QWidget
{
public:
    explicit ToastHost(QWidget* parent)
        : QWidget(parent)
    {
        setObjectName("toastHost");
        setAttribute(Qt::WA_StyledBackground, true);
        setCursor(Qt::PointingHandCursor);
        auto* row = new QHBoxLayout(this);
        row->setContentsMargins(12, 10, 16, 10);
        row->setSpacing(10);
        bar_ = new QFrame(this);
        bar_->setFixedSize(3, 30);
        row->addWidget(bar_, 0, Qt::AlignVCenter);
        auto* labels = new QVBoxLayout;
        labels->setSpacing(2);
        title_ = new QLabel(this);
        title_->setStyleSheet(QStringLiteral(
            "color: #f5f5f4; font-size: 12px; font-weight: 700; background: transparent;"));
        message_ = new QLabel(this);
        message_->setStyleSheet(QStringLiteral(
            "color: #d6d3d1; font-size: 12px; background: transparent;"));
        message_->setWordWrap(true);
        labels->addWidget(title_);
        labels->addWidget(message_);
        row->addLayout(labels, 1);
        hide_timer_.setSingleShot(true);
        connect(&hide_timer_, &QTimer::timeout, this, &QWidget::hide);
        hide();
    }

    /// 弹出一条 toast（底部居中；新消息替换旧消息并重计消隐时间）
    void show_toast(const QString& title, const QString& message, bool error = false)
    {
        title_->setText(title);
        message_->setText(message);
        bar_->setStyleSheet(QStringLiteral("background: %1; border-radius: 1px;")
                                .arg(error ? QStringLiteral("#e5484d")
                                           : QStringLiteral("#46a758")));
        setStyleSheet(QStringLiteral(
            "#toastHost { background: rgba(38, 38, 38, 242); border: 1px solid rgba(255,255,255,28);"
            "  border-radius: 10px; }"));
        adjustSize();
        setFixedWidth(qMin(qMax(width(), 260), 420));
        reposition();
        show();
        raise();
        hide_timer_.start(error ? 6000 : 3500);
    }

    /// 父窗口尺寸变化时重定位（MainWindow::resizeEvent 调用）
    void reposition()
    {
        if (!parentWidget()) return;
        move((parentWidget()->width() - width()) / 2,
             parentWidget()->height() - height() - 64);
    }

protected:
    void mousePressEvent(QMouseEvent*) override { hide(); }  // 点击即消隐

private:
    QFrame* bar_ = nullptr;
    QLabel* title_ = nullptr;
    QLabel* message_ = nullptr;
    QTimer hide_timer_;
};

} // namespace falcon::desktop
