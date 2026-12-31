#pragma once

#include <QApplication>
#include <QPointer>
#include <QProxyStyle>
#include <QStyle>
#include <QStyleFactory>
#include <QWidget>

namespace falcon::desktop {

// Qt's QStyleSheetStyle marks QComboBoxPrivateContainer as unstylable, so the
// native Fusion PE_PanelMenu draws a square frame outside the rounded
// QComboBox QAbstractItemView stylesheet. Suppressing that primitive leaves
// only the themed rounded popup border visible.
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

    static ComboPopupStyle* installed_instance() { return installed_.data(); }

    // Install once per QApplication; QStyleSheetStyle wraps qApp->style() after
    // the first stylesheet is applied, so checking qApp->style() directly would
    // repeatedly stack new proxies on every theme switch.
    static void install()
    {
        if (installed_) return;
        auto* proxy = new ComboPopupStyle(QStyleFactory::create(QStringLiteral("Fusion")));
        installed_ = proxy;
        QApplication::setStyle(proxy);
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option,
                       QPainter* painter, const QWidget* widget) const override
    {
        if (element == QStyle::PE_PanelMenu && is_combo_popup_container(widget)) {
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

private:
    static inline QPointer<ComboPopupStyle> installed_;
};

} // namespace falcon::desktop
