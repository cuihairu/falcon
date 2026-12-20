#pragma once

#include <QApplication>
#include <QFontDatabase>

namespace falcon::desktop {

inline void install_ui_fonts(QApplication& app)
{
#ifdef Q_OS_WIN
    // ui-next is authored against Windows' system UI font stack. Loading the
    // bundled Noto variable font here changes glyph widths and DirectWrite
    // rasterization, which makes the desktop layout drift from the prototype.
    // Let Qt select Segoe UI / Microsoft YaHei through the system font instead.
    Q_UNUSED(app);
#else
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
#endif
    (void)QFontDatabase::addApplicationFont(QStringLiteral(":/fonts/JetBrainsMono-VF.ttf"));
}

} // namespace falcon::desktop
