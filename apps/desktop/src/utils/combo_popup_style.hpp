#pragma once

#include <QApplication>
#include <QEvent>
#include <QFont>
#include <QMenu>
#include <QObject>
#include <QPointer>
#include <QProxyStyle>
#include <QStyle>
#include <QStyleFactory>
#include <QWidget>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace falcon::desktop {

// Qt's QStyleSheetStyle marks QComboBoxPrivateContainer as unstylable, so the
// base Fusion style draws a square frame outside the rounded
// QComboBox QAbstractItemView stylesheet. On Windows the popup container's
// QFrame::paintEvent invokes CE_ShapedFrame, while other platforms use
// PE_PanelMenu; suppressing both primitives leaves only the themed rounded
// popup border visible. The proxy is installed between two QStyleSheetStyle
// layers so item-delegate QSS (such as rounded selected rows) still applies.
// The Windows popup filter also clears CS_DROPSHADOW for QMenu context menus,
// whose rounded QSS surface otherwise gets a square native shadow underneath.
class ComboPopupStyle final : public QProxyStyle {
public:
    explicit ComboPopupStyle(QStyle* base)
        : QProxyStyle(base)
    {
        // Keep the Fusion identity so ThemeManager does not replace this proxy
        // on subsequent apply_stylesheet() calls.
        setObjectName(QStringLiteral("fusion"));
    }

    static bool is_combo_popup_container(const QWidget* widget)
    {
        return widget && QLatin1String(widget->metaObject()->className()) ==
                             QLatin1String("QComboBoxPrivateContainer");
    }

    static bool is_menu_popup(const QWidget* widget)
    {
        return qobject_cast<const QMenu*>(widget) != nullptr;
    }

    static ComboPopupStyle* installed_instance() { return installed_.data(); }

    // Install after QApplication::setStyleSheet() has created QStyleSheetStyle.
    // Because a stylesheet is active, QApplication::setStyle(proxy) wraps the
    // proxy in an outer QStyleSheetStyle, leaving the inner QStyleSheetStyle
    // free to apply QSS to the popup's item view and delegate.
    static void install()
    {
        auto* proxy = new ComboPopupStyle(QApplication::style());
        installed_ = proxy;
        QApplication::setStyle(proxy);
        install_popup_filter();
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option,
                       QPainter* painter, const QWidget* widget) const override
    {
        if (element == QStyle::PE_PanelMenu && is_combo_popup_container(widget)) {
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

    void drawControl(ControlElement element, const QStyleOption* option,
                     QPainter* painter, const QWidget* widget) const override
    {
        // On Windows the popup container is a QFrame whose paintEvent calls
        // CE_ShapedFrame, which otherwise paints a square native panel outside
        // the rounded QComboBox QAbstractItemView stylesheet.
        if (element == QStyle::CE_ShapedFrame && is_combo_popup_container(widget)) {
            return;
        }
        QProxyStyle::drawControl(element, option, painter, widget);
    }

private:
    // On Windows, CS_DROPSHADOW on the popup's top-level window class produces
    // a rectangular shadow beneath the rounded corners of both combo popups and
    // QMenu context menus. Clearing it removes the square bottom layer without
    // changing other popup widgets. WA_TranslucentBackground is deliberately
    // avoided: it exposes gray triangular corner backing outside the rounded
    // QSS surface on Windows.
    class ShadowFilter final : public QObject {
    public:
        explicit ShadowFilter(QObject* parent = nullptr)
            : QObject(parent)
        {
        }

    protected:
        bool eventFilter(QObject* obj, QEvent* ev) override
        {
            if (ev->type() == QEvent::Show) {
                if (auto* widget = qobject_cast<QWidget*>(obj);
                    is_combo_popup_container(widget) || is_menu_popup(widget)) {
#ifdef Q_OS_WIN
                    const auto hwnd = reinterpret_cast<HWND>(widget->winId());
                    const auto style = GetClassLongPtrW(hwnd, GCL_STYLE);
                    if (style & CS_DROPSHADOW) {
                        SetClassLongPtrW(hwnd, GCL_STYLE, style & ~CS_DROPSHADOW);
                        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                                         SWP_FRAMECHANGED);
                    }
                    // QSS font-size rebuilds the menu QFont with
                    // PreferDefaultHinting, discarding the application-wide
                    // PreferFullHinting installed for crisp glyphs at fractional
                    // DPR. Restore full hinting on popup menus and request the
                    // no-subpixel strategy for engines that honor it, without
                    // changing the application-wide font rendering policy.
                    QFont font = widget->font();
                    const auto strategy = static_cast<QFont::StyleStrategy>(
                        font.styleStrategy() | QFont::NoSubpixelAntialias);
                    if (font.hintingPreference() != QFont::PreferFullHinting ||
                        font.styleStrategy() != strategy) {
                        font.setHintingPreference(QFont::PreferFullHinting);
                        font.setStyleStrategy(strategy);
                        widget->setFont(font);
                    }
#endif
                }
            }
            return QObject::eventFilter(obj, ev);
        }
    };

    static void install_popup_filter()
    {
        if (!qApp->property("falconComboShadowFilter").toBool()) {
            qApp->setProperty("falconComboShadowFilter", true);
            qApp->installEventFilter(new ShadowFilter(qApp));
        }
    }

    static inline QPointer<ComboPopupStyle> installed_;
};

} // namespace falcon::desktop
