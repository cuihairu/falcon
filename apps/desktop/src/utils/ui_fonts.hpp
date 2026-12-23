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
    // 150% 等分数缩放下 Qt Widgets 走分数 DPR，字形以分数像素尺寸光栅化、
    // 字干不对齐像素网格，表现为发虚/彩色描边。FullHinting 让 DirectWrite
    // 按 GDI 经典度量吸附字干，显著改善分数 DPR 下的文字锐度。
    QFont win_font = app.font();
    win_font.setHintingPreference(QFont::PreferFullHinting);
    app.setFont(win_font);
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
