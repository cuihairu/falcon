/**
 * @file top_bar.cpp
 * @brief 顶部工具栏实现
 * @author Falcon Team
 * @date 2026-04-15
 */

#include "top_bar.hpp"

#include "utils/icon_utils.hpp"

#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QFrame>
#include <QIcon>
#include <QAction>
#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QKeyEvent>
#include <QWindow>
#include <QGuiApplication>
#include <QScreen>

namespace falcon::desktop {

namespace {
using icons::ColorRole;
using icons::Id;
constexpr int kTopBarHeight = 56;
constexpr int kToolButtonSize = 36;
constexpr int kToolIconSize = 18;
constexpr int kWindowButtonWidth = 30;
constexpr int kWindowButtonHeight = 30;
constexpr int kWindowIconSize = 12;
constexpr int kWindowButtonSpacing = 4;
constexpr int kSearchPopupWidth = 560;
constexpr int kSearchPopupMaxHeight = 420;

class BrandMark final : public QLabel {
public:
    using QLabel::QLabel;

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        icon_.paint(&painter, rect());
    }

private:
    const QIcon icon_ = icons::themed(Id::FalconGlyph, ColorRole::Accent);
};

const QList<QString>& search_category_labels()
{
    static const QList<QString> labels = {
        QObject::tr("综合"), QObject::tr("链接"), QObject::tr("云盘"),
        QObject::tr("下载"), QObject::tr("其他设备"), QObject::tr("网址收藏"),
        QObject::tr("历史记录")
    };
    return labels;
}
} // namespace

TopBar::TopBar(QWidget* parent)
    : QWidget(parent)
{
    setup_ui();
}

TopBar::~TopBar()
{
    if (qApp) qApp->removeEventFilter(this);
}

void TopBar::setup_ui()
{
    setFixedHeight(kTopBarHeight);
    setObjectName("topBar");
    // Plain QWidget does not paint stylesheet borders unless styled background
    // is enabled; the prototype's 1px topbar divider depends on this attribute.
    setAttribute(Qt::WA_StyledBackground, true);

    auto* main_layout = new QHBoxLayout(this);
    main_layout->setContentsMargins(0, 10, 12, 10);
    main_layout->setSpacing(14);

    brand_area_ = new QWidget(this);
    auto* brand_layout = new QHBoxLayout(brand_area_);
    brand_layout->setContentsMargins(18, 0, 12, 0);
    brand_layout->setSpacing(8);
    main_layout->addWidget(brand_area_);

    nav_toggle_ = new QPushButton(brand_area_);
    nav_toggle_->setObjectName("toolButton");
    nav_toggle_->setFixedSize(30, 30);
    nav_toggle_->setIcon(icons::themed(Id::Menu, ColorRole::TextSecondary));
    nav_toggle_->setIconSize(QSize(16, 16));
    connect(nav_toggle_, &QPushButton::clicked, this, &TopBar::sidebarToggled);

    // Use the Falcon bird mark in the application title bar.
    brand_mark_ = new BrandMark(brand_area_);
    brand_mark_->setObjectName("brandMark");
    brand_mark_->setFixedSize(26, 26);
    brand_layout->addWidget(brand_mark_);

    brand_title_ = new QLabel(tr("Falcon"), brand_area_);
    brand_title_->setObjectName("brandTitle");
    brand_layout->addWidget(brand_title_);

    brand_layout->addStretch();
    brand_layout->addWidget(nav_toggle_);

    auto* refresh = new QPushButton(this);
    refresh->setObjectName("toolButton");
    refresh->setFixedSize(kToolButtonSize, kToolButtonSize);
    refresh->setIcon(icons::themed(Id::Refresh, ColorRole::TextSecondary));
    refresh->setIconSize(QSize(kToolIconSize, kToolIconSize));
    refresh->setAccessibleName(tr("刷新任务"));
    refresh->setToolTip(tr("刷新任务（F5）"));
    connect(refresh, &QPushButton::clicked, this, &TopBar::refreshRequested);
    main_layout->addWidget(refresh);

    // Global search routes keywords to resource search and supported links to download confirmation.
    search_edit_ = new QLineEdit(this);
    search_edit_->setPlaceholderText(tr("搜索下载和云盘，或粘贴链接"));
    search_edit_->setObjectName("searchEdit");
    search_edit_->setClearButtonEnabled(true);
    search_edit_->addAction(icons::themed(Id::Search, ColorRole::TextSecondary),
                            QLineEdit::LeadingPosition);
    search_edit_->setFixedHeight(34);
    search_edit_->setMaximumWidth(380);
    connect(search_edit_, &QLineEdit::returnPressed, this, [this]() {
        emit searchRequested(search_edit_->text(), static_cast<int>(search_category_));
    });
    connect(search_edit_, &QLineEdit::textEdited, this, [this](const QString& text) {
        set_search_status(QString());
        show_search_popup();
        emit searchPreviewRequested(text, static_cast<int>(search_category_));
    });
    search_edit_->installEventFilter(this);
    main_layout->addWidget(search_edit_, 5);

    auto* popup = new QFrame(this, Qt::Tool | Qt::FramelessWindowHint |
                                   Qt::WindowDoesNotAcceptFocus);
    popup->setObjectName("globalSearchPopup");
    popup->setFrameShape(QFrame::StyledPanel);
    popup->setLineWidth(1);
    popup->setMinimumWidth(420);
    popup->setMaximumWidth(kSearchPopupWidth);
    popup->setAttribute(Qt::WA_StyledBackground, true);
    popup->setAttribute(Qt::WA_ShowWithoutActivating, true);
    auto* popup_layout = new QVBoxLayout(popup);
    popup_layout->setContentsMargins(10, 10, 10, 8);
    popup_layout->setSpacing(8);

    auto* category_bar = new QWidget(popup);
    auto* category_layout = new QHBoxLayout(category_bar);
    category_layout->setContentsMargins(0, 0, 0, 0);
    category_layout->setSpacing(4);
    const auto& labels = search_category_labels();
    for (int i = 0; i < labels.size(); ++i) {
        auto* button = new QPushButton(labels.at(i), category_bar);
        button->setCheckable(true);
        button->setObjectName("searchCategoryButton");
        button->setMinimumHeight(30);
        button->setFocusPolicy(Qt::NoFocus);
        button->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        category_layout->addWidget(button, 1);
        search_category_buttons_.append(button);
        connect(button, &QPushButton::clicked, this, [this, i]() {
            search_category_ = static_cast<GlobalSearchCategory>(i);
            set_search_status(QString());
            for (int j = 0; j < search_category_buttons_.size(); ++j) {
                search_category_buttons_.at(j)->setChecked(j == i);
            }
            emit searchPreviewRequested(search_edit_->text(), i);
        });
    }
    search_category_buttons_.first()->setChecked(true);
    popup_layout->addWidget(category_bar);

    search_results_ = new QListWidget(popup);
    search_results_->setObjectName("globalSearchResults");
    search_results_->setSelectionMode(QAbstractItemView::SingleSelection);
    search_results_->setFocusPolicy(Qt::NoFocus);
    search_results_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    search_results_->setMinimumHeight(210);
    search_results_->setMaximumHeight(330);
    connect(search_results_, &QListWidget::itemClicked, this,
            [this](QListWidgetItem* item) {
                if (!item) return;
                emit searchResultActivated(item->data(Qt::UserRole).toString(),
                                           item->data(Qt::UserRole + 1).toString());
                search_popup_->hide();
            });
    popup_layout->addWidget(search_results_);

    search_empty_ = new QLabel(tr("输入关键词搜索下载、云盘和设备，或粘贴下载链接"), popup);
    search_empty_->setObjectName("searchEmptyState");
    search_empty_->setAlignment(Qt::AlignCenter);
    search_empty_->setMinimumHeight(180);
    search_empty_->setWordWrap(true);
    popup_layout->addWidget(search_empty_);

    search_status_ = new QLabel(popup);
    search_status_->setObjectName("searchStatusMessage");
    search_status_->setWordWrap(true);
    popup_layout->addWidget(search_status_);
    search_status_->hide();
    // UIP-006: fixed bottom action row mirroring the prototype's
    // "在资源站搜索…" row, reusing the existing webSearchRequested path.
    web_search_action_ = new QPushButton(tr("在资源站搜索…"), popup);
    web_search_action_->setObjectName("webSearchAction");
    web_search_action_->setCursor(Qt::PointingHandCursor);
    connect(web_search_action_, &QPushButton::clicked, this, [this] {
        hide_search_popup();
        emit webSearchRequested(search_edit_->text().trimmed());
    });
    popup_layout->addWidget(web_search_action_);
    search_popup_ = popup;
    search_results_->hide();
    connect(qApp, &QApplication::focusChanged, this,
            [this](QWidget*, QWidget* now_focused) {
                if (!now_focused || now_focused == search_edit_ ||
                    (search_popup_ && search_popup_->isAncestorOf(now_focused))) {
                    return;
                }
                hide_search_popup();
            });
    qApp->installEventFilter(this);

    auto* web = search_edit_->addAction(icons::themed(Id::Globe, ColorRole::TextSecondary),
                                        QLineEdit::TrailingPosition);
    web->setToolTip(tr("搜索资源站"));
    connect(web, &QAction::triggered, this, [this] {
        hide_search_popup();
        emit webSearchRequested(search_edit_->text().trimmed());
    });

    auto* new_task = new QPushButton(tr("新建下载"), this);
    new_task->setObjectName("primaryButton");
    new_task->setProperty("topBar", true);
    new_task->setIcon(icons::themed(Id::Plus, ColorRole::AccentText));
    new_task->setIconSize(QSize(14, 14));
    new_task->setToolTip(tr("新建下载"));
    connect(new_task, &QPushButton::clicked, this, &TopBar::newTaskClicked);
    main_layout->addWidget(new_task);
    main_layout->addStretch(1);

    const auto tool = [this, main_layout](Id id, const QString& label) {
        auto* b = new QPushButton(this);
        b->setObjectName("toolButton");
        b->setFixedSize(kToolButtonSize, kToolButtonSize);
        b->setIcon(icons::themed(id, ColorRole::TextSecondary));
        b->setIconSize(QSize(kToolIconSize, kToolIconSize));
        b->setAccessibleName(label);
        b->setToolTip(label);
        main_layout->addWidget(b);
        return b;
    };
    // ui-next：插件市场前的文件夹图标直达「我的资源」（内置资源管理器）
    auto* library = tool(Id::Folder, tr("我的资源"));
    connect(library, &QPushButton::clicked, this, &TopBar::libraryClicked);
    auto* plugins = tool(Id::LayoutGrid, tr("插件市场"));
    connect(plugins, &QPushButton::clicked, this, &TopBar::pluginsClicked);
    messages_ = tool(Id::Message, tr("消息中心"));
    unread_ = new QLabel(messages_);
    unread_->setObjectName("messageBadge");
    unread_->setAlignment(Qt::AlignCenter);
    unread_->setAttribute(Qt::WA_TransparentForMouseEvents);
    set_unread_count(0);
    login_ = tool(Id::User, tr("登录"));
    connect(login_, &QPushButton::clicked, this, &TopBar::loginClicked);
    account_ = tool(Id::User, tr("我的账号"));
    account_->setObjectName("accountAvatar");
    account_->setIconSize(QSize(30, 30));
    connect(messages_, &QPushButton::clicked, this, &TopBar::messagesClicked);
    connect(account_, &QPushButton::clicked, this, &TopBar::accountClicked);
    set_account_state(true, false);
    auto* controls = new QHBoxLayout;
    controls->setSpacing(kWindowButtonSpacing);
    controls->setSizeConstraint(QLayout::SetFixedSize);
    main_layout->addLayout(controls);

    // 窗口控制按钮组(圆角胶囊按钮,与全局 8px 圆角语言一致;不再贴边直角)
    minimize_button_ = new QPushButton(this);
    minimize_button_->setObjectName("windowButton");
    minimize_button_->setFixedSize(kWindowButtonWidth, kWindowButtonHeight);
    minimize_button_->setIconSize(QSize(kWindowIconSize, kWindowIconSize));
    minimize_button_->setToolTip(tr("最小化"));
    connect(minimize_button_, &QPushButton::clicked, this, &TopBar::minimizeClicked);
    controls->addWidget(minimize_button_);

    maximize_button_ = new QPushButton(this);
    maximize_button_->setObjectName("windowButton");
    maximize_button_->setFixedSize(kWindowButtonWidth, kWindowButtonHeight);
    maximize_button_->setIconSize(QSize(kWindowIconSize, kWindowIconSize));
    maximize_button_->setToolTip(tr("最大化"));
    connect(maximize_button_, &QPushButton::clicked, this, &TopBar::maximizeClicked);
    controls->addWidget(maximize_button_);

    close_button_ = new QPushButton(this);
    close_button_->setObjectName("closeButton");
    close_button_->setFixedSize(kWindowButtonWidth, kWindowButtonHeight);
    close_button_->setIconSize(QSize(kWindowIconSize, kWindowIconSize));
    close_button_->setToolTip(tr("关闭"));
    connect(close_button_, &QPushButton::clicked, this, &TopBar::closeClicked);
    controls->addWidget(close_button_);

    update_window_button_icons();
}

void TopBar::set_maximized(bool maximized)
{
    if (maximized_ == maximized) {
        return;
    }
    maximized_ = maximized;
    update_window_button_icons();
}

void TopBar::set_sidebar_width(int width)
{
    const bool expanded = width > 0;
    brand_area_->setFixedWidth(expanded ? width : brand_area_->sizeHint().width());
    nav_toggle_->setToolTip(expanded ? tr("收起侧栏") : tr("展开侧栏"));
    nav_toggle_->setAccessibleName(nav_toggle_->toolTip());
}

void TopBar::set_account_state(bool enabled, bool signed_in)
{
    login_->setVisible(enabled && !signed_in);
    account_->setVisible(enabled && signed_in);
    // UIP-046: top bar messages button follows same rule as account entry (visible only when account feature on and signed in)
    messages_->setVisible(enabled && signed_in);
    if (!signed_in) set_avatar({});
}

void TopBar::set_avatar(const QString& name, const QString& path)
{
    const QPixmap image = path.isEmpty() ? QPixmap() : QPixmap(path);
    account_->setText(image.isNull() ? name.left(1).toUpper() : QString());
    account_->setToolTip(name.isEmpty() ? tr("我的账号") : name);
    if (image.isNull()) {
        account_->setIcon(name.isEmpty() ? icons::themed(Id::User, ColorRole::Accent) : QIcon());
        return;
    }
    QPixmap circle(90, 90);
    circle.fill(Qt::transparent);
    QPainter painter(&circle);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    QPainterPath mask;
    mask.addEllipse(QRectF(circle.rect()));
    painter.setClipPath(mask);
    const int side = qMin(image.width(), image.height());
    painter.drawPixmap(circle.rect(), image, QRect((image.width()-side)/2, (image.height()-side)/2, side, side));
    painter.end();
    circle.setDevicePixelRatio(3);
    account_->setIcon(QIcon(circle));
}

void TopBar::set_unread_count(int count)
{
    unread_->setText(count > 99 ? "99+" : QString::number(count));
    const int width = count > 9 ? 22 : 16;
    unread_->setGeometry(messages_->width() - width, 0, width, 16);
    unread_->setVisible(count > 0);
    messages_->setAccessibleName(count > 0 ? tr("消息，%1 条未读").arg(count) : tr("消息"));
}

void TopBar::set_search_results(const QList<GlobalSearchResult>& results,
                                const QString& empty_message)
{
    if (!search_results_ || !search_empty_ || !search_popup_) {
        return;
    }

    search_results_->clear();
    if (results.isEmpty()) {
        search_results_->hide();
        search_empty_->setText(empty_message.isEmpty()
                                   ? tr("没有找到匹配内容")
                                   : empty_message);
        search_empty_->show();
    } else {
        search_empty_->hide();
        search_results_->show();
        for (const auto& result : results) {
            auto* item = new QListWidgetItem(
                result.detail.isEmpty()
                    ? result.title
                    : QStringLiteral("%1\n%2").arg(result.title, result.detail),
                search_results_);
            item->setData(Qt::UserRole, result.action);
            item->setData(Qt::UserRole + 1, result.value);
            item->setSizeHint(QSize(0, 52));
            item->setToolTip(result.detail.isEmpty() ? result.title : result.detail);
        }
    }
    search_popup_->adjustSize();
    update_search_popup_position();
}

void TopBar::hide_search_popup()
{
    if (search_popup_) {
        search_popup_->hide();
    }
}

void TopBar::clear_search()
{
    if (search_edit_) search_edit_->clear();
    set_search_status(QString());
    hide_search_popup();
}

void TopBar::reopen_search_popup()
{
    show_search_popup();
}

QString TopBar::search_text() const
{
    return search_edit_ ? search_edit_->text() : QString();
}

bool TopBar::search_popup_visible() const
{
    return search_popup_ && search_popup_->isVisible();
}

void TopBar::set_search_status(const QString& message)
{
    if (!search_status_ || !search_popup_) return;
    search_status_->setText(message);
    search_status_->setVisible(!message.isEmpty());
    search_popup_->adjustSize();
    update_search_popup_position();
}

bool TopBar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == search_edit_ && event->type() == QEvent::FocusIn) {
        // UIP-006: focusing the empty search box immediately shows the popup
        // with the prototype empty-state hint instead of staying closed.
        if (search_edit_->text().isEmpty()) {
            set_search_results({},
                tr("搜索下载和云盘，或粘贴链接按回车新建下载"));
            show_search_popup();
        }
        return false;
    }
    if (search_popup_ && search_popup_->isVisible() &&
        event->type() == QEvent::MouseButtonPress) {
        auto* mouse = static_cast<QMouseEvent*>(event);
        QWidget* target = QApplication::widgetAt(mouse->globalPosition().toPoint());
        const bool in_search = target &&
            (target == search_edit_ || search_edit_->isAncestorOf(target));
        const bool in_popup = target &&
            (target == search_popup_ || search_popup_->isAncestorOf(target));
        if (!in_search && !in_popup) {
            hide_search_popup();
        }
    } else if (search_popup_ && search_popup_->isVisible() &&
               event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Escape) {
            hide_search_popup();
        }
    }
    return QWidget::eventFilter(watched, event);
}

bool TopBar::activate_first_search_result()
{
    if (!search_results_ || search_results_->count() == 0) {
        return false;
    }
    auto* item = search_results_->item(0);
    if (!item) return false;
    emit searchResultActivated(item->data(Qt::UserRole).toString(),
                               item->data(Qt::UserRole + 1).toString());
    hide_search_popup();
    return true;
}

void TopBar::show_search_popup()
{
    if (!search_popup_) {
        return;
    }
    search_popup_->adjustSize();
    update_search_popup_position();
    search_popup_->show();
    search_popup_->raise();
}

void TopBar::update_search_popup_position()
{
    if (!search_popup_ || !search_edit_) {
        return;
    }

    search_popup_->adjustSize();
    const QPoint anchor = search_edit_->mapToGlobal(QPoint(0, search_edit_->height()));
    QScreen* screen = QGuiApplication::screenAt(anchor);
    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }
    if (!screen) {
        search_popup_->move(anchor);
        return;
    }

    const QRect bounds = screen->availableGeometry();
    const int width = qMin(kSearchPopupWidth, bounds.width() - 16);
    const int height = qMin(kSearchPopupMaxHeight, search_popup_->sizeHint().height());
    int x = qBound(bounds.left() + 8, anchor.x(), bounds.right() - width - 8);
    int y = anchor.y() + 4;
    if (y + height > bounds.bottom() - 8) {
        y = qMax(bounds.top() + 8, anchor.y() - height - search_edit_->height() - 8);
    }
    search_popup_->resize(width, height);
    search_popup_->move(x, y);
}

void TopBar::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && window()->windowHandle()) {
        // 空白区/品牌区拖动;输入框与按钮自消费事件,不会到达这里
        window()->windowHandle()->startSystemMove();
        return;
    }
    QWidget::mousePressEvent(event);
}

void TopBar::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) {
        emit maximizeClicked();
        return;
    }
    QWidget::mouseDoubleClickEvent(event);
}

void TopBar::update_window_button_icons()
{
    minimize_button_->setIcon(icons::themed(Id::Minus, ColorRole::TextSecondary));
    maximize_button_->setIcon(icons::themed(maximized_ ? Id::Restore : Id::Square,
                                            ColorRole::TextSecondary));
    close_button_->setIcon(icons::themed(Id::X, ColorRole::TextSecondary));
}

} // namespace falcon::desktop
