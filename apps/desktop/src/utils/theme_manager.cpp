/**
 * @file theme_manager.cpp
 * @brief 主题管理器实现
 * @author Falcon Team
 * @date 2026-09-17
 */

#include "theme_manager.hpp"

#include "theme_tokens.hpp"
#include "elevation.hpp"
#include "focus_ring.hpp"
#include "status_style.hpp"
#include "icon_utils.hpp"

#include <QApplication>
#include <QEvent>
#include <QFile>
#include <QGuiApplication>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#include <QStyleHints>
#endif

namespace falcon::desktop {

namespace {

QString load_qss(const QString& qrc_path)
{
    QFile file(qrc_path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        qWarning("ThemeManager: 无法读取样式表 %s", qPrintable(qrc_path));
        return QString();
    }
    return QString::fromUtf8(file.readAll());
}

/**
 * fluent_*.qss 是 {{token}} 占位符模板,按 token 集逐项填充为可用的
 * 样式表。占位符名与 ThemeTokens 字段的对应关系见 theme_tokens.hpp
 * 字段注释(注意:{{surface}} 是卡片底 t.card,{{card}} 是卡片描边
 * t.card_border——占位符命名沿模板改造前的任务书)。
 */
QString render_qss(QString qss, const ThemeTokens& t)
{
    auto sub = [&qss](const char* placeholder, const QColor& color) {
        qss.replace(QLatin1String(placeholder), color.name(QColor::HexRgb));
    };
    sub("{{window}}", t.window);
    sub("{{surface}}", t.card);
    {
        // UIP-005: prototype "accent 6%" tinted status-bar background,
        // color-mix(in srgb, accent 6%, window) computed in RGB space.
        const auto blend = [](int a, int b, double ratio) {
            return static_cast<int>(a * (1.0 - ratio) + b * ratio + 0.5);
        };
        const QColor status_bg(blend(t.window.red(), t.accent.red(), 0.06),
                               blend(t.window.green(), t.accent.green(), 0.06),
                               blend(t.window.blue(), t.accent.blue(), 0.06));
        sub("{{status_bg}}", status_bg);
    }
    sub("{{card}}", t.card_border);
    sub("{{text}}", t.text);
    sub("{{text_secondary}}", t.text_secondary);
    sub("{{text_disabled}}", t.text_disabled);
    sub("{{input_bg}}", t.input_bg);
    sub("{{divider}}", t.control_border);
    sub("{{divider_weak}}", t.card_border_hover);
    sub("{{surface_deep}}", t.surface_deep);
    sub("{{accent}}", t.accent);
    sub("{{accent_hover}}", t.accent_hover);
    sub("{{accent_pressed}}", t.accent_pressed);
    sub("{{accent_text}}", t.accent_text);
    sub("{{danger}}", t.danger);
    sub("{{danger_pressed}}", t.danger_pressed);
    sub("{{hover_bg}}", t.hover_bg);
    sub("{{primary_disabled_bg}}", t.primary_disabled_bg);
    sub("{{success}}", t.success);
    sub("{{warn}}", t.warn);
    sub("{{info}}", t.info);
    qss.replace(QLatin1String("{{info_soft}}"), t.info_soft.name(QColor::HexArgb));
    sub("{{card_hover}}", t.card_hover);
    sub("{{track}}", t.track);
    // rgba token: hex-argb form keeps the alpha channel through QSS.
    qss.replace(QLatin1String("{{accent_soft}}"), t.accent_soft.name(QColor::HexArgb));
    qss.replace(QLatin1String("{{success_soft}}"), t.success_soft.name(QColor::HexArgb));
    qss.replace(QLatin1String("{{warn_soft}}"), t.warn_soft.name(QColor::HexArgb));
    qss.replace(QLatin1String("{{danger_soft}}"), t.danger_soft.name(QColor::HexArgb));
    // 形状参数:数值裸替换。占位符只给数值,px 单位留在 QSS 模板侧——
    // Qt QSS 长度值必须带单位,裸数字可能解析失败,故模板写成
    // `border-radius: {{radius_card}}px`。
    auto subn = [&qss](const char* placeholder, int value) {
        qss.replace(QLatin1String(placeholder), QString::number(value));
    };
    subn("{{radius_card}}", t.shape.radius_card);
    subn("{{radius_control}}", t.shape.radius_control);
    subn("{{radius_small}}", t.shape.radius_small);
    // 排版/间距刻度:数值来自 ThemeTypography/ThemeSpacing(原型 styles.css
    // 逐值搬运),px 单位留在 QSS 模板侧。
    subn("{{font_base}}", t.type.base);
    subn("{{font_secondary}}", t.type.secondary);
    subn("{{font_caption}}", t.type.caption);
    subn("{{font_heading}}", t.type.heading);
    subn("{{font_title}}", t.type.title);
    subn("{{font_display}}", t.type.display);
    subn("{{pad_control_y}}", t.spacing.control_pad_y);
    subn("{{pad_control_x}}", t.spacing.control_pad_x);
    // 资源路径占位符:checkbox 图标按家族×主题挑选 qrc 里的预生成 SVG
    // 变体(12 枚;几何同形,着色走家族色板)。
    qss.replace(QLatin1String("{{checkbox_checked}}"), t.checkbox_checked);
    qss.replace(QLatin1String("{{checkbox_unchecked}}"), t.checkbox_unchecked);
    qss.replace(QLatin1String("{{combo_arrow}}"), t.combo_arrow);
    return qss;
}

/**
 * 未被 QSS 覆盖的原生部件(原生菜单箭头、对话框按钮、滚动细节)
 * 融合同一套 token,避免与 QSS 混绘两套配色。
 */
QPalette palette_for(const ThemeTokens& t)
{
    QPalette pal;
    pal.setColor(QPalette::Window, t.window);
    pal.setColor(QPalette::WindowText, t.text);
    pal.setColor(QPalette::Base, t.card);
    pal.setColor(QPalette::AlternateBase, t.window);
    pal.setColor(QPalette::Text, t.text);
    pal.setColor(QPalette::PlaceholderText, t.text_disabled);
    pal.setColor(QPalette::Button, t.card);
    pal.setColor(QPalette::ButtonText, t.text);
    pal.setColor(QPalette::BrightText, t.text);
    pal.setColor(QPalette::Highlight, t.accent);
    pal.setColor(QPalette::HighlightedText, t.accent_text);
    pal.setColor(QPalette::Link, t.accent);
    pal.setColor(QPalette::ToolTipBase, t.card);
    pal.setColor(QPalette::ToolTipText, t.text);
    pal.setColor(QPalette::Light, t.card);
    pal.setColor(QPalette::Midlight, t.divider);
    pal.setColor(QPalette::Mid, t.divider);
    pal.setColor(QPalette::Dark, t.divider);
    pal.setColor(QPalette::Disabled, QPalette::Window, t.window);
    pal.setColor(QPalette::Disabled, QPalette::WindowText, t.text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::Text, t.text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, t.text_disabled);
    pal.setColor(QPalette::Disabled, QPalette::Base, t.window);
    return pal;
}

} // namespace

ThemeManager::ThemeManager(QObject* parent)
    : QObject(parent)
    // 默认态 = 产品默认(Warm + 亮色):current_theme_ 与 current_mode_ 保持
    // 一致(旧值 Dark 与 Light 模式自相矛盾——全新安装未走 MainWindow
    // set_theme_mode 前,独立构造/单测的 ThemeManager 会报 Dark 主题 +
    // Light 模式)。MainWindow 构造器随后按 QSettings 重设,本默认仅作
    // 无外部设置的兜底。
    , current_theme_(ThemeType::Light)
    , current_family_(ThemeFamily::Warm)
    , current_mode_(ThemeMode::Light)
{
    // 跟随系统模式:平台主题变化经 ThemeChange 事件到达(安装在 qApp 的
    // 事件过滤器,eventFilter 只在 mode == System 时重解析,否则零开销)。
    if (QApplication* app = qApp) {
        app->installEventFilter(this);
        connect(app, &QApplication::focusChanged, this,
                [this](QWidget*, QWidget* current) { update_focus_ring(current); });
    }
}

ThemeManager::~ThemeManager()
{
    delete focus_ring_.data();
}

void ThemeManager::update_focus_ring(QWidget* focused)
{
    if (focus_ring_) {
        focus_ring_->retire();
        focus_ring_.clear();
    }
    if (auto* target = FocusRing::target(focused)) {
        focus_ring_ = new FocusRing(target, tokens_for(current_family_, current_theme_));
    }
}

void ThemeManager::set_theme(ThemeType theme)
{
    const bool changed = current_theme_ != theme;
    current_theme_ = theme;
    apply_stylesheet();
    if (changed) {
        emit theme_changed(theme);
    }
}

void ThemeManager::toggle_theme()
{
    set_theme(current_theme_ == ThemeType::Light ? ThemeType::Dark : ThemeType::Light);
}

void ThemeManager::set_theme_mode(ThemeMode mode)
{
    current_mode_ = mode;
    // 解析出目标主题;与当前主题一致时不重渲(避免跟随系统启动时重复应用)
    const ThemeType resolved =
        mode == ThemeMode::System ? detect_system_theme()
                                  : (mode == ThemeMode::Dark ? ThemeType::Dark
                                                             : ThemeType::Light);
    if (resolved != current_theme_) {
        set_theme(resolved);
    }
}

ThemeType ThemeManager::detect_system_theme()
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // Qt 6.5+ 平台 colorScheme(Windows/macOS 系统暗色开关、Linux 主题)。
    const QStyleHints* hints = QGuiApplication::styleHints();
    if (hints && hints->colorScheme() == Qt::ColorScheme::Dark) {
        return ThemeType::Dark;
    }
    return ThemeType::Light;
#else
    // Qt < 6.5 无 colorScheme:回退到系统窗口底色亮度(融合调色板形态)。
    return QApplication::palette().color(QPalette::Window).lightness() < 128
        ? ThemeType::Dark
        : ThemeType::Light;
#endif
}

bool ThemeManager::eventFilter(QObject* watched, QEvent* event)
{
    Q_UNUSED(watched)
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    // 系统主题变化:仅跟随系统模式下重解析并应用(set_theme 写入
    // current_theme_ 先于 apply_stylesheet,同值判定天然防重入)。
    if (event && event->type() == QEvent::ThemeChange &&
        current_mode_ == ThemeMode::System) {
        const ThemeType detected = detect_system_theme();
        if (detected != current_theme_) {
            set_theme(detected);
        }
    }
#endif
    return QObject::eventFilter(watched, event);
}

void ThemeManager::set_family(ThemeFamily family)
{
    const bool changed = current_family_ != family;
    if (!changed && !qApp->styleSheet().isEmpty() &&
        qApp->styleSheet() == stylesheet(current_theme_)) return;
    current_family_ = family;
    // 缓存按主题各存一份,家族切换后必须作废重渲
    light_cache_.clear();
    dark_cache_.clear();
    apply_stylesheet();
    if (changed) {
        emit family_changed(family);
    }
}

QString ThemeManager::stylesheet(ThemeType theme) const
{
    // 缓存按主题各存一份;set_family 家族切换时已作废,故缓存恒对应
    // current_family_ 当前值。
    const char* qrc_path = theme == ThemeType::Light
                               ? ":/styles/fluent_light.qss"
                               : ":/styles/fluent_dark.qss";
    QString& cache = theme == ThemeType::Light ? light_cache_ : dark_cache_;
    if (cache.isEmpty()) {
        cache = render_qss(load_qss(QLatin1String(qrc_path)), tokens_for(current_family_, theme));
    }
    return cache;
}

void ThemeManager::apply_stylesheet()
{
    switch_timer_.begin();
    // Fusion 基座:跨平台一致的控件绘制,未覆盖细节吃 QPalette(token 融合)
    // With QSS installed Qt exposes an unnamed QStyleSheetStyle proxy.
    // Reinstalling Fusion here would repolish every widget twice.
    if (qApp->styleSheet().isEmpty() &&
        qApp->style()->objectName().compare(QLatin1String("fusion"), Qt::CaseInsensitive) != 0) {
        qApp->setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    }
    const ThemeTokens tokens = tokens_for(current_family_, current_theme_);
    icons::set_current_theme(current_theme_);
    icons::set_current_family(current_family_);
    qApp->setPalette(palette_for(tokens));
    switch_timer_.mark_palette_done();
    semantic::set_current_tokens(tokens);
    const auto sheet = stylesheet(current_theme_);
    if (qApp->styleSheet() != sheet) qApp->setStyleSheet(sheet);
    switch_timer_.mark_stylesheet_done();
    // Elevation shadows live outside QSS (no box-shadow support); recolor
    // every widget registered via elevation::apply() to the new tokens.
    elevation::sync_all(tokens);
    update_focus_ring(QApplication::focusWidget());
    last_switch_timing_ = switch_timer_.finish();
}

QString ThemeManager::theme_name(ThemeType theme)
{
    switch (theme) {
        case ThemeType::Light:
            return tr("亮色");
        case ThemeType::Dark:
            return tr("暗色");
    }
    return QString();
}

QString ThemeManager::family_name(ThemeFamily family)
{
    switch (family) {
        case ThemeFamily::Warm:
            return tr("暖橙（默认）");
        case ThemeFamily::Cold:
            return tr("冷蓝");
        case ThemeFamily::Graphite:
            return tr("石墨绿");
        case ThemeFamily::Violet:
            return tr("紫罗兰");
        case ThemeFamily::Teal:
            return tr("青碧");
        case ThemeFamily::Rose:
            return tr("玫红");
        case ThemeFamily::Amber:
            return tr("琥珀");
    }
    return QString();
}

QString ThemeManager::mode_name(ThemeMode mode)
{
    switch (mode) {
        case ThemeMode::Light:
            return tr("浅色");
        case ThemeMode::Dark:
            return tr("深色");
        case ThemeMode::System:
            return tr("跟随系统");
    }
    return QString();
}

} // namespace falcon::desktop
