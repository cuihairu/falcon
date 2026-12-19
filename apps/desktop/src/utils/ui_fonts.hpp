#pragma once

#include <QApplication>
#include <QFontDatabase>

namespace falcon::desktop {

inline void install_ui_fonts(QApplication& app)
{
    const auto noto = QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/NotoSansSC-VF.ttf"));
    if (noto >= 0) {
        const auto families = QFontDatabase::applicationFontFamilies(noto);
        if (!families.isEmpty()) {
            QFont font(families.constFirst());
            // Allow DirectWrite to select antialiasing for the active display.
            font.setStyleHint(QFont::SansSerif);
            app.setFont(font);
        }
    }
    (void)QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/JetBrainsMono-VF.ttf"));
}

} // namespace falcon::desktop
