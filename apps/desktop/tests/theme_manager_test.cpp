/**
 * @file theme_manager_test.cpp
 * @brief ThemeManager 家族切换回归测试
 *
 * 钉住 set_family() 的完整契约（todo UI 层）：QSS / QPalette / 图标 token
 * （checkbox 家族变体）/ 悬浮速度窗随家族一致变化 + 样式表缓存失效 +
 * family_changed 信号语义（实际变化才发、与 theme_changed 正交）。
 *
 * 断言色值全部取自 theme_tokens.hpp 的 tokens_for()（家族×主题唯一事实源），
 * 不手抄 hex——token 表改动自动跟随，测试只锁「家族间必须互斥」的语义。
 *
 * 自定义 main（QApplication 级，无 gtest_main）；与 clipboard 测试同口径：
 * 无显示环境自动回落 offscreen（QPalette/QStyle/QSS 渲染均可用）。
 */

#include "utils/icon_utils.hpp"
#include "utils/theme_manager.hpp"
#include "utils/theme_tokens.hpp"
#include "utils/elevation.hpp"
#include "utils/status_style.hpp"
#include "widgets/proto_widgets.hpp"
#include "widgets/speed_float_widget.hpp"
#include "utils/ui_fonts.hpp"
#include <QWindow>
#include <QScreen>

#include <QApplication>
#include <QEnterEvent>
#include <QCursor>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QProgressBar>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QFile>
#include <QLabel>
#include <QFont>
#include <QPalette>
#include <QPushButton>
#include <QStyle>
#include <QToolButton>
#include <QVariant>
#include <gtest/gtest.h>

#include <memory>

#include <QString>

namespace falcon::desktop {
namespace {

const ThemeFamily kAllFamilies[] = {ThemeFamily::Warm, ThemeFamily::Cold,
                                    ThemeFamily::Graphite};

QString family_key(ThemeFamily family)
{
    return family == ThemeFamily::Warm   ? QStringLiteral("warm")
           : family == ThemeFamily::Cold ? QStringLiteral("cold")
                                        : QStringLiteral("graphite");
}

TEST(SpeedFloatWidgetTest, CapsuleAndDetailHaveIndependentSurfacesAndSizes)
{
    SpeedFloatWidget widget;
    auto* compact = widget.findChild<QToolButton*>("floatCompactButton");
    auto* collapse = widget.findChild<QToolButton*>("floatCollapseButton");
    auto* card = widget.findChild<QFrame*>("speedFloatCard");
    auto* down = widget.findChild<QLabel*>("floatDownload");
    auto* up = widget.findChild<QLabel*>("floatUpload");
    auto* progress = widget.findChild<QProgressBar*>("floatProgressBar");
    auto* open = widget.findChild<QPushButton*>("floatOpenMainButton");
    ASSERT_TRUE(compact && collapse && card && down && up && progress && open);
    EXPECT_EQ(compact->parentWidget(), &widget);
    EXPECT_EQ(card->parentWidget(), &widget);
    SpeedFloatWidget::Stats stats;
    stats.download_speed = 3880000;
    stats.upload_speed = 1258291;
    stats.active_tasks = 4;
    stats.overall_progress = 0.57;
    widget.update_stats(stats);
    widget.move(30, 30);
    widget.show();
    qApp->processEvents();
    EXPECT_TRUE(widget.is_compact());
    EXPECT_TRUE(compact->isVisible());
    EXPECT_FALSE(card->isVisible());
    EXPECT_FALSE(progress->isVisible());
    EXPECT_EQ(compact->height(), 52);
    EXPECT_LT(compact->width(), 160);
    EXPECT_TRUE(compact->accessibleName().contains("3.7 MB/s"));
    const auto capsule = widget.size();
    const auto start = widget.pos();
    compact->click();
    const QPoint speed(compact->width() - 20, compact->height() / 2);
    for (auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, speed, compact->mapToGlobal(speed), Qt::LeftButton,
                          type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                          Qt::NoModifier);
        QApplication::sendEvent(compact, &event);
    }
    qApp->processEvents();
    EXPECT_FALSE(widget.is_compact());
    EXPECT_FALSE(compact->isVisible());
    EXPECT_TRUE(card->isVisible());
    EXPECT_EQ(card->width(), 240);
    EXPECT_GT(widget.width(), capsule.width());
    EXPECT_GT(widget.height(), capsule.height());
    EXPECT_TRUE(down->text().contains("3.7 MB/s"));
    EXPECT_TRUE(up->text().contains("1.2 MB/s"));
    EXPECT_TRUE(open->text().contains("4"));
    EXPECT_TRUE(progress->isVisible());
    EXPECT_EQ(progress->value(), 57);
    widget.set_show_total_progress(false);
    widget.set_show_active_tasks(false);
    EXPECT_FALSE(progress->isVisible());
    EXPECT_FALSE(open->text().contains("4"));
    bool opened = false;
    QObject::connect(&widget, &SpeedFloatWidget::open_main_requested, [&] { opened = true; });
    open->click();
    EXPECT_TRUE(opened);
    collapse->click();
    qApp->processEvents();
    EXPECT_TRUE(widget.is_compact());
    EXPECT_EQ(widget.size(), capsule);
    EXPECT_EQ(widget.pos(), start);
    widget.set_show_total_progress(true);
    widget.set_show_active_tasks(true);
    for (const auto preset : {SpeedFloatWidget::SizePreset::Small,
                              SpeedFloatWidget::SizePreset::Medium,
                              SpeedFloatWidget::SizePreset::Large}) {
        widget.set_size_preset(preset);
        const auto size = widget.size();
        for (int i = 0; i < 5; ++i) {
            widget.setCompact(false);
            ASSERT_TRUE(QMetaObject::invokeMethod(widget.windowHandle(), "screenChanged",
                        Qt::DirectConnection, Q_ARG(QScreen*, widget.screen())));
            widget.update_stats(stats);
            widget.setCompact(true);
            qApp->processEvents();
            EXPECT_EQ(widget.size(), size);
            EXPECT_FALSE(card->isVisible());
        }
    }
}

// UIP-033: detail form pops the same hover detail; rows carry percent and a
// total row.
TEST(SpeedFloatWidgetTest, HoverDetailShowsPercentAndTotalRowInDetailForm)
{
    falcon::desktop::SpeedFloatWidget widget;
    widget.set_hover_detail_enabled(true);
    widget.setCompact(false);
    falcon::desktop::SpeedFloatWidget::TaskDetail first;
    first.file_name = QStringLiteral("ubuntu-24.04.iso");
    first.progress = 0.57;
    first.speed = 11200000;
    falcon::desktop::SpeedFloatWidget::TaskDetail second;
    second.file_name = QStringLiteral("movie.mkv");
    second.progress = 0.30;
    second.speed = 3000000;
    widget.update_task_list({first, second});
    widget.move(40, 40);
    widget.show();
    QApplication::processEvents();

    QEnterEvent enter(QPointF(5, 5), QPointF(5, 5), QPointF(45, 45));
    QApplication::sendEvent(&widget, &enter);
    QApplication::processEvents();

    QWidget* popup = nullptr;
    for (auto* candidate : QApplication::topLevelWidgets()) {
        if (candidate->objectName() == QStringLiteral("speedFloatHoverPopup"))
            popup = candidate;
    }
    ASSERT_NE(popup, nullptr) << "详情态也应弹出悬停明细";
    EXPECT_TRUE(popup->isVisible());
    const auto right_labels = popup->findChildren<QLabel*>(QStringLiteral("floatUpload"));
    ASSERT_EQ(right_labels.size(), 2);
    EXPECT_TRUE(right_labels.at(0)->text().startsWith(QStringLiteral("57% · ")))
        << right_labels.at(0)->text().toStdString();
    EXPECT_TRUE(right_labels.at(0)->text().endsWith(QStringLiteral("MB/s")))
        << right_labels.at(0)->text().toStdString();
    auto* total = popup->findChild<QLabel*>(QStringLiteral("floatHoverTotal"));
    ASSERT_NE(total, nullptr);
    EXPECT_TRUE(total->text().contains(QStringLiteral("合计"))) << total->text().toStdString();
    EXPECT_TRUE(total->text().contains(QStringLiteral("2 个下载中任务")))
        << total->text().toStdString();
}

TEST(SpeedFloatWidgetTest, DraggingCapsuleNeverExpandsIt)
{
    SpeedFloatWidget widget;
    widget.move(50, 50);
    widget.show();
    qApp->processEvents();
    auto* button = widget.findChild<QToolButton*>("floatCompactButton");
    ASSERT_NE(button, nullptr);
    int saved = 0;
    QObject::connect(&widget, &SpeedFloatWidget::position_changed, [&](const QPoint&) { ++saved; });
    const auto start = button->mapToGlobal(button->rect().center());
    const auto send = [&](QEvent::Type type, const QPoint& global) {
        QMouseEvent event(type, button->mapFromGlobal(global), global,
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          Qt::NoModifier);
        QApplication::sendEvent(button, &event);
    };
    send(QEvent::MouseButtonPress, start);
    send(QEvent::MouseMove, start + QPoint(48, 45));
    send(QEvent::MouseButtonRelease, start + QPoint(48, 45));
    EXPECT_TRUE(widget.is_compact());
    EXPECT_EQ(saved, 1);
    send(QEvent::MouseButtonPress, start + QPoint(48, 45));
    send(QEvent::MouseButtonRelease, start + QPoint(48, 45));
    EXPECT_TRUE(button->isChecked());
    EXPECT_EQ(saved, 1);
}

class ThemeManagerTest : public ::testing::Test {
protected:
    void SetUp() override { manager_ = std::make_unique<ThemeManager>(); }

    void TearDown() override
    {
        // 清掉 apply_stylesheet 打到 qApp 的全局样式，防渗到同进程其他用例
        manager_.reset();
        qApp->setStyleSheet(QString());
    }

    std::unique_ptr<ThemeManager> manager_;
};

// QSS 随家族一致变化：每个家族的亮/暗样式表都必须命中本家族的
// window/accent token 与 checkbox 图标家族变体，且不得混入其他家族的
// window/accent（Cold/Graphite 切换后混合主题正是本回归的靶点）。
TEST_F(ThemeManagerTest, StylesheetFollowsFamily)
{
    for (const ThemeFamily family : kAllFamilies) {
        manager_->set_family(family);
        const QString light = manager_->stylesheet(ThemeType::Light);
        const QString dark = manager_->stylesheet(ThemeType::Dark);

        const ThemeTokens light_tokens = tokens_for(family, ThemeType::Light);
        const ThemeTokens dark_tokens = tokens_for(family, ThemeType::Dark);

        // 本家族 token 全命中（QSS 底色 + 强调色 + 图标 token 家族变体路径）
        EXPECT_TRUE(light.contains(light_tokens.window.name()))
            << "light QSS misses " << family_key(family).toStdString() << " window "
            << light_tokens.window.name().toStdString();
        EXPECT_TRUE(light.contains(light_tokens.accent.name()))
            << "light QSS misses " << family_key(family).toStdString() << " accent";
        EXPECT_TRUE(light.contains(QStringLiteral(":/icons/checkbox-checked-%1-light.svg")
                                       .arg(family_key(family))))
            << "light QSS misses " << family_key(family).toStdString() << " checkbox variant";
        EXPECT_TRUE(dark.contains(dark_tokens.window.name()))
            << "dark QSS misses " << family_key(family).toStdString() << " window "
            << dark_tokens.window.name().toStdString();
        EXPECT_TRUE(dark.contains(dark_tokens.accent.name()))
            << "dark QSS misses " << family_key(family).toStdString() << " accent";
        EXPECT_TRUE(dark.contains(QStringLiteral(":/icons/checkbox-checked-%1-dark.svg")
                                       .arg(family_key(family))))
            << "dark QSS misses " << family_key(family).toStdString() << " checkbox variant";

        // 其他家族 token 不得泄漏（模板已核实不含这些 hex 字面量）
        for (const ThemeFamily other : kAllFamilies) {
            if (other == family) {
                continue;
            }
            EXPECT_FALSE(light.contains(tokens_for(other, ThemeType::Light).window.name()))
                << family_key(family).toStdString() << " light QSS leaks " << family_key(other).toStdString() << " window";
            EXPECT_FALSE(light.contains(tokens_for(other, ThemeType::Light).accent.name()))
                << family_key(family).toStdString() << " light QSS leaks " << family_key(other).toStdString() << " accent";
            EXPECT_FALSE(dark.contains(tokens_for(other, ThemeType::Dark).window.name()))
                << family_key(family).toStdString() << " dark QSS leaks " << family_key(other).toStdString() << " window";
            EXPECT_FALSE(dark.contains(tokens_for(other, ThemeType::Dark).accent.name()))
                << family_key(family).toStdString() << " dark QSS leaks " << family_key(other).toStdString() << " accent";
        }
    }
}

TEST_F(ThemeManagerTest, PrototypePaletteKeysAndResources)
{
    struct Sample { const char* key; const char* light; const char* dark; };
    const Sample added[] = {
        {"violet", "#6d38bd", "#c7a6ff"}, {"teal", "#006b76", "#52d9e5"},
        {"rose", "#ac205d", "#ff96be"}, {"amber", "#895500", "#ffca63"}
    };
    EXPECT_EQ(theme_family_count, 7);
    EXPECT_EQ(theme_family_from_key("unknown"), ThemeFamily::Warm);
    manager_->set_family(ThemeFamily::Warm);
    QPointer<QStyle> style = qApp->style();
    for (const auto& sample : added) {
        const auto family = theme_family_from_key(QLatin1String(sample.key));
        EXPECT_STREQ(theme_family_keys[static_cast<int>(family)], sample.key);
        manager_->set_family(family);
        for (auto mode : {ThemeType::Light, ThemeType::Dark}) {
            manager_->set_theme(mode);
            const auto tokens = tokens_for(family, mode);
            const QString accent = QString::fromLatin1(
                mode == ThemeType::Light ? sample.light : sample.dark);
            EXPECT_EQ(tokens.accent.name(), accent);
            EXPECT_TRUE(qApp->styleSheet().contains(accent));
            EXPECT_EQ(qApp->palette().color(QPalette::Highlight).name(), accent);
            EXPECT_TRUE(QFile::exists(tokens.checkbox_checked));
            EXPECT_TRUE(QFile::exists(tokens.checkbox_unchecked));
            EXPECT_EQ(style.data(), qApp->style());
        }
    }
}

// 缓存失效：set_family 必须作废两份主题缓存。回归点在「切回原家族」——
// 若漏清缓存，切回 Warm 后 stylesheet(Light) 会返回上次 Cold 渲染串。
TEST_F(ThemeManagerTest, SetFamilyInvalidatesCache)
{
    // 预热缓存（默认 Warm）：两份主题各渲染一次
    const QString warm_light = manager_->stylesheet(ThemeType::Light);
    manager_->set_theme(ThemeType::Dark);
    const QString warm_dark = manager_->stylesheet(ThemeType::Dark);
    manager_->set_theme(ThemeType::Light);

    // 切到 Cold：缓存必须重渲为 Cold 家族
    manager_->set_family(ThemeFamily::Cold);
    const QString cold_light = manager_->stylesheet(ThemeType::Light);
    const QString cold_dark = manager_->stylesheet(ThemeType::Dark);
    EXPECT_NE(cold_light, warm_light);
    EXPECT_NE(cold_dark, warm_dark);
    EXPECT_TRUE(cold_light.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).window.name()));
    EXPECT_TRUE(cold_dark.contains(tokens_for(ThemeFamily::Cold, ThemeType::Dark).window.name()));

    // 切回 Warm：Cold 渲染串不得从缓存复活
    manager_->set_family(ThemeFamily::Warm);
    const QString back_light = manager_->stylesheet(ThemeType::Light);
    EXPECT_TRUE(back_light.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).window.name()));
    EXPECT_FALSE(back_light.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).window.name()));
    EXPECT_EQ(back_light, warm_light);
}

// 信号契约：family_changed 仅在实际变化时发射、载荷为新家族；
// 同值幂等；家族切换不得触碰 theme_changed（正交）。
TEST_F(ThemeManagerTest, FamilyChangedSignalContract)
{
    int family_changes = 0;
    ThemeFamily last_payload = manager_->family();
    QObject::connect(manager_.get(), &ThemeManager::family_changed,
                     [&](ThemeFamily family) {
                         ++family_changes;
                         last_payload = family;
                     });
    int theme_changes = 0;
    QObject::connect(manager_.get(), &ThemeManager::theme_changed,
                     [&](ThemeType) { ++theme_changes; });

    manager_->set_family(ThemeFamily::Cold);
    EXPECT_EQ(family_changes, 1);
    EXPECT_EQ(last_payload, ThemeFamily::Cold);
    EXPECT_EQ(manager_->family(), ThemeFamily::Cold);

    // 同家族重设：幂等，不重发
    manager_->set_family(ThemeFamily::Cold);
    EXPECT_EQ(family_changes, 1);

    manager_->set_family(ThemeFamily::Warm);
    EXPECT_EQ(family_changes, 2);
    EXPECT_EQ(last_payload, ThemeFamily::Warm);

    // 家族切换不动主题类型：全程无 theme_changed
    EXPECT_EQ(theme_changes, 0);
}

// QPalette 融合随家族一致变化：apply_stylesheet 后应用调色板的
// Window/Highlight/Text 必须等于当前家族×主题的 token。
TEST_F(ThemeManagerTest, PaletteFollowsFamily)
{
    // QColor 经 name() 比对（gtest 无法流式打印 QColor，QString 可）
    manager_->set_theme(ThemeType::Light);

    manager_->set_family(ThemeFamily::Cold);
    EXPECT_EQ(QApplication::palette().color(QPalette::Window).name(),
              tokens_for(ThemeFamily::Cold, ThemeType::Light).window.name());
    EXPECT_EQ(QApplication::palette().color(QPalette::Highlight).name(),
              tokens_for(ThemeFamily::Cold, ThemeType::Light).accent.name());

    manager_->set_family(ThemeFamily::Graphite);
    EXPECT_EQ(QApplication::palette().color(QPalette::Window).name(),
              tokens_for(ThemeFamily::Graphite, ThemeType::Light).window.name());
    EXPECT_EQ(QApplication::palette().color(QPalette::Text).name(),
              tokens_for(ThemeFamily::Graphite, ThemeType::Light).text.name());

    // 暗色主题同轨：palette 与 QSS 同源 token
    manager_->set_theme(ThemeType::Dark);
    EXPECT_EQ(QApplication::palette().color(QPalette::Window).name(),
              tokens_for(ThemeFamily::Graphite, ThemeType::Dark).window.name());
    EXPECT_EQ(QApplication::palette().color(QPalette::Highlight).name(),
              tokens_for(ThemeFamily::Graphite, ThemeType::Dark).accent.name());

    // Fusion 基座（token 融合的载体）：app QSS 生效期间 qApp->style() 是
    // QStyleSheetStyle 包装层（objectName 为空），清掉后暴露的基样式
    // 必须是 Fusion
    qApp->setStyleSheet(QString());
    EXPECT_EQ(QString::compare(qApp->style()->objectName(), QStringLiteral("fusion"),
                               Qt::CaseInsensitive),
              0);
}

// 悬浮速度窗随家族一致变化：按生产接线（main_window_runtime.cpp：
// family_changed → apply_family）连接后，浮窗局部 QSS 的强调色/分隔线
// 必须逐家族切换，且不串入其他家族或另一主题的强调色。
TEST_F(ThemeManagerTest, FloatWidgetFollowsFamily)
{
    SpeedFloatWidget float_widget;
    float_widget.apply_theme(ThemeType::Light);
    QObject::connect(manager_.get(), &ThemeManager::family_changed, &float_widget,
                     &SpeedFloatWidget::apply_family);

    manager_->set_family(ThemeFamily::Warm);
    QString sheet = float_widget.styleSheet();
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).accent.name()));
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).divider.name()));

    manager_->set_family(ThemeFamily::Cold);
    sheet = float_widget.styleSheet();
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).accent.name()));
    EXPECT_FALSE(sheet.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).accent.name()));

    manager_->set_family(ThemeFamily::Graphite);
    sheet = float_widget.styleSheet();
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Graphite, ThemeType::Light).accent.name()));
    EXPECT_FALSE(sheet.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).accent.name()));
    // 家族切换不动主题类型：Light 主题下浮窗不得串入 Dark 家族强调色
    EXPECT_FALSE(sheet.contains(tokens_for(ThemeFamily::Graphite, ThemeType::Dark).accent.name()));
}

// 迟到控件必须显式读当前家族：family_changed 在控件创建/连接之前发射时
// （MainWindow 构造期 set_family 先于 setup_speed_float），信号不会回溯投递，
// 新控件 family_ 恒为默认 Warm。模拟该时序：先 set_family(Cold) 再建浮窗、
// 仅按生产路径喂 apply_theme + apply_family(manager->family())，浮窗必须显示
// Cold 强调色而非 Warm——钉住「初始化须显式喂当前家族」这条不变量，防回归成
// 永远暖橙的悬浮窗（本仓 2026-12-01 实证缺陷）。
TEST_F(ThemeManagerTest, LateWidgetReadsCurrentFamily)
{
    // 构造期家族已是 Cold（信号已发射，此刻无浮窗接收）
    manager_->set_theme(ThemeType::Light);
    manager_->set_family(ThemeFamily::Cold);

    // 生产接线顺序：apply_theme 后补 apply_family(manager->family())
    SpeedFloatWidget float_widget;
    float_widget.apply_theme(ThemeType::Light);
    float_widget.apply_family(manager_->family());

    const QString sheet = float_widget.styleSheet();
    EXPECT_TRUE(sheet.contains(tokens_for(ThemeFamily::Cold, ThemeType::Light).accent.name()))
        << "float stuck at default Warm family";
    EXPECT_FALSE(sheet.contains(tokens_for(ThemeFamily::Warm, ThemeType::Light).accent.name()));
}

// 家族×主题×模式名映射：非空且两两互异（设置页下拉唯一文案）
TEST_F(ThemeManagerTest, NameMappingsDistinct)
{
    for (const ThemeFamily family : kAllFamilies) {
        EXPECT_FALSE(ThemeManager::family_name(family).isEmpty());
    }
    EXPECT_NE(ThemeManager::family_name(ThemeFamily::Warm),
              ThemeManager::family_name(ThemeFamily::Cold));
    EXPECT_NE(ThemeManager::family_name(ThemeFamily::Cold),
              ThemeManager::family_name(ThemeFamily::Graphite));
    EXPECT_NE(ThemeManager::theme_name(ThemeType::Light),
              ThemeManager::theme_name(ThemeType::Dark));
    EXPECT_NE(ThemeManager::mode_name(ThemeMode::Light),
              ThemeManager::mode_name(ThemeMode::Dark));
    EXPECT_NE(ThemeManager::mode_name(ThemeMode::Dark),
              ThemeManager::mode_name(ThemeMode::System));
}

// set_theme_mode 解析语义：显式浅色/深色直接生效，跟随系统按
// detect_system_theme() 解析（环境无关地与探测结果对账）。
TEST_F(ThemeManagerTest, SetThemeModeResolves)
{
    int theme_changes = 0;
    QObject::connect(manager_.get(), &ThemeManager::theme_changed,
                     [&](ThemeType) { ++theme_changes; });

    manager_->set_theme_mode(ThemeMode::Dark);
    EXPECT_EQ(manager_->mode(), ThemeMode::Dark);
    EXPECT_EQ(manager_->current_theme(), ThemeType::Dark);
    EXPECT_EQ(theme_changes, 1);

    manager_->set_theme_mode(ThemeMode::Light);
    EXPECT_EQ(manager_->mode(), ThemeMode::Light);
    EXPECT_EQ(manager_->current_theme(), ThemeType::Light);
    EXPECT_EQ(theme_changes, 2);

    manager_->set_theme_mode(ThemeMode::System);
    EXPECT_EQ(manager_->mode(), ThemeMode::System);
    EXPECT_EQ(manager_->current_theme(), ThemeManager::detect_system_theme());
}

// toggle_theme 翻转 + theme_changed 每次实际翻转都发射
TEST_F(ThemeManagerTest, ToggleThemeEmitsOnChange)
{
    manager_->set_theme(ThemeType::Light);
    int theme_changes = 0;
    ThemeType last_payload = manager_->current_theme();
    QObject::connect(manager_.get(), &ThemeManager::theme_changed,
                     [&](ThemeType theme) {
                         ++theme_changes;
                         last_payload = theme;
                     });

    manager_->toggle_theme();
    EXPECT_EQ(manager_->current_theme(), ThemeType::Dark);
    EXPECT_EQ(theme_changes, 1);
    EXPECT_EQ(last_payload, ThemeType::Dark);

    manager_->toggle_theme();
    EXPECT_EQ(manager_->current_theme(), ThemeType::Light);
    EXPECT_EQ(theme_changes, 2);
}

// Elevation shadow tokens (UI-ELEVATION-001, third-round visibility
// retune): values mirror the styles.css --shadow/--shadow-pop custom
// properties — dark card alpha is per family (0.35/0.4/0.45) with pop
// 0.6 everywhere; light card alpha is the two-layer --shadow composite
// 1-(1-0.07)(1-0.04)≈0.107 on the family neutral tint (the literal 0.07
// was invisible under Qt blur in the screenshot review) with pop at
// 0.18/0.18/0.2; raised is a constant 0.16 (.modal condensed);
// alpha always ramps Card < Raised < Popover within a set.
TEST_F(ThemeManagerTest, ShadowTokensVaryByModeAndFamily)
{
    for (const ThemeFamily family : kAllFamilies) {
        const ThemeTokens light = tokens_for(family, ThemeType::Light);
        const ThemeTokens dark = tokens_for(family, ThemeType::Dark);

        // Dark mode: pure black tint, pop alpha 0.6*255=153 everywhere.
        for (const QColor* shadow : {&dark.shadow_card, &dark.shadow_raised,
                                     &dark.shadow_pop}) {
            EXPECT_EQ(shadow->red(), 0);
            EXPECT_EQ(shadow->green(), 0);
            EXPECT_EQ(shadow->blue(), 0);
        }
        EXPECT_EQ(dark.shadow_pop.alpha(), 153);
        const int dark_card_alpha = family == ThemeFamily::Warm   ? 89
                                    : family == ThemeFamily::Cold ? 102
                                                                  : 115;
        EXPECT_EQ(dark.shadow_card.alpha(), dark_card_alpha);

        // Light mode: family-specific tint, card alpha 0.107*255=27.
        const QColor warm_tint(41, 37, 36);
        const QColor cold_tint(30, 37, 44);
        const QColor graphite_tint(27, 35, 31);
        const QColor expected_tint = family == ThemeFamily::Warm   ? warm_tint
                                     : family == ThemeFamily::Cold ? cold_tint
                                                                   : graphite_tint;
        EXPECT_EQ(light.shadow_card.red(), expected_tint.red());
        EXPECT_EQ(light.shadow_card.green(), expected_tint.green());
        EXPECT_EQ(light.shadow_card.blue(), expected_tint.blue());
        EXPECT_EQ(light.shadow_card.alpha(), 27);

        // Popover alpha per family: 0.18*255=46 (warm/cold), 0.2*255=51
        // (graphite, rounded).
        const int light_pop_alpha = family == ThemeFamily::Graphite ? 51 : 46;
        EXPECT_EQ(light.shadow_pop.alpha(), light_pop_alpha);

        // Alpha ramps with tier on both modes.
        EXPECT_LT(light.shadow_card.alpha(), light.shadow_raised.alpha());
        EXPECT_LT(light.shadow_raised.alpha(), light.shadow_pop.alpha());
        EXPECT_LT(dark.shadow_card.alpha(), dark.shadow_raised.alpha());
        EXPECT_LT(dark.shadow_raised.alpha(), dark.shadow_pop.alpha());

        // Mode separation: dark shadows never equal their light twin.
        EXPECT_NE(light.shadow_card, dark.shadow_card);
        EXPECT_NE(light.shadow_pop, dark.shadow_pop);
    }

    // Family tints are mutually exclusive in light mode.
    const ThemeTokens warm = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    const ThemeTokens cold = tokens_for(ThemeFamily::Cold, ThemeType::Light);
    const ThemeTokens graphite = tokens_for(ThemeFamily::Graphite, ThemeType::Light);
    EXPECT_NE(warm.shadow_card, cold.shadow_card);
    EXPECT_NE(warm.shadow_card, graphite.shadow_card);
    EXPECT_NE(cold.shadow_card, graphite.shadow_card);
}


// Second-pass prototype carry-over (2026-12-05): --card-hover/--track/
// --logo/--info/--accent-ring/--err values moved verbatim from
// styles.css into ThemeTokens, plus the warm-family light retune and
// the --divider vs --border role split (card border = --border now).
TEST_F(ThemeManagerTest, PrototypeTokensCarriedIntoHeader)
{
    struct Combo {
        ThemeFamily family;
        QColor card_hover_light;
        QColor card_hover_dark;
        QColor track_light;
        QColor track_dark;
    };
    const QList<Combo> combos = {
        {ThemeFamily::Warm, QColor(0xfa, 0xf8, 0xf5), QColor(0x2d, 0x26, 0x20),
         QColor(0xec, 0xea, 0xe6), QColor(0x31, 0x2a, 0x24)},
        {ThemeFamily::Cold, QColor(0xf8, 0xfa, 0xfc), QColor(0x22, 0x26, 0x2d),
         QColor(0xe6, 0xeb, 0xf0), QColor(0x26, 0x2b, 0x33)},
        {ThemeFamily::Graphite, QColor(0xf8, 0xfa, 0xf9), QColor(0x1d, 0x23, 0x26),
         QColor(0xe4, 0xeb, 0xe7), QColor(0x22, 0x2a, 0x2d)},
    };
    for (const Combo& combo : combos) {
        const ThemeTokens light = tokens_for(combo.family, ThemeType::Light);
        const ThemeTokens dark = tokens_for(combo.family, ThemeType::Dark);
        EXPECT_EQ(light.card_hover, combo.card_hover_light);
        EXPECT_EQ(dark.card_hover, combo.card_hover_dark);
        EXPECT_EQ(light.track, combo.track_light);
        EXPECT_EQ(dark.track, combo.track_dark);
        // Card border carries the prototype --border role in both modes
        // (distinct from --divider used by separators/control borders).
        EXPECT_NE(light.card_border, light.control_border);
        EXPECT_NE(dark.card_border, dark.control_border);
        // Window colors are prototype-exact (warm light was hand-drifted
        // before the retune).
        if (combo.family == ThemeFamily::Warm) {
            EXPECT_EQ(light.window, QColor(0xf6, 0xf4, 0xf1));
            EXPECT_EQ(dark.window, QColor(0x16, 0x12, 0x0f));
            EXPECT_EQ(light.text, QColor(0x29, 0x25, 0x24));
            EXPECT_EQ(light.input_bg, QColor(0xed, 0xea, 0xe5));
            EXPECT_EQ(light.card_border, QColor(0xdc, 0xd7, 0xd1));
        }
    }

    // --logo is pinned across all six blocks in the prototype.
    for (const ThemeFamily family : kAllFamilies) {
        for (const ThemeType mode : {ThemeType::Light, ThemeType::Dark}) {
            EXPECT_EQ(tokens_for(family, mode).logo, QColor(0xff, 0xa0, 0x7a));
            EXPECT_EQ(tokens_for(family, mode).info,
                      mode == ThemeType::Light ? QColor(0x1d, 0x4e, 0xd8)
                                               : QColor(0x93, 0xc5, 0xfd));
        }
    }

    // --err: #b91c1c light / #f87171 dark, constant across families.
    for (const ThemeFamily family : kAllFamilies) {
        EXPECT_EQ(tokens_for(family, ThemeType::Light).danger,
                  QColor(0xb9, 0x1c, 0x1c));
        EXPECT_EQ(tokens_for(family, ThemeType::Dark).danger,
                  QColor(0xf8, 0x71, 0x71));
    }

    // --accent-ring: accent rgb at 0.28 light / 0.34 dark.
    const ThemeTokens light_warm = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    const ThemeTokens dark_warm = tokens_for(ThemeFamily::Warm, ThemeType::Dark);
    EXPECT_EQ(light_warm.accent_ring.red(), light_warm.accent.red());
    EXPECT_EQ(light_warm.accent_ring.alpha(), 71);
    EXPECT_EQ(dark_warm.accent_ring.alpha(), 87);
    EXPECT_NE(light_warm.accent_ring, dark_warm.accent_ring);
}
// Typography/spacing scale: desktop-readable type sizes flow into QSS
// through {{font_*}} placeholders without unresolved tokens.
TEST_F(ThemeManagerTest, TypographyScaleUsesReadableDesktopSizes)
{
    const ThemeTokens tokens = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    EXPECT_EQ(tokens.type.base, 15);
    EXPECT_EQ(tokens.type.secondary, 14);
    EXPECT_EQ(tokens.type.caption, 12);
    EXPECT_EQ(tokens.type.heading, 16);
    EXPECT_EQ(tokens.type.title, 20);
    EXPECT_EQ(tokens.type.display, 24);
    EXPECT_EQ(tokens.spacing.control_pad_x, 14);
    EXPECT_EQ(tokens.spacing.control_pad_y, 7);

    manager_->set_family(ThemeFamily::Warm);
    const QString qss = manager_->stylesheet(ThemeType::Light);
    EXPECT_TRUE(qss.contains("font-size: 15px"));
    EXPECT_TRUE(qss.contains("font-size: 24px"));
    EXPECT_TRUE(qss.contains("font-size: 20px"));
    EXPECT_TRUE(qss.contains("padding: 7px 14px"));
    EXPECT_FALSE(qss.contains("{{font_"));
    EXPECT_FALSE(qss.contains("{{pad_control_"));
    // The 28px display tier from the first elevation pass remains retired.
    EXPECT_FALSE(qss.contains("font-size: 28px"));
}

TEST_F(ThemeManagerTest, EditableControlsShareRoundedCorners)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        EXPECT_TRUE(qss.contains("QLineEdit,\nQPlainTextEdit,\nQTextEdit {"));
        EXPECT_TRUE(qss.contains("QAbstractSpinBox {"));
        EXPECT_TRUE(qss.contains("QAbstractSpinBox QLineEdit {"));
        EXPECT_TRUE(qss.contains("QAbstractSpinBox::up-button,"));
        EXPECT_TRUE(qss.contains("QComboBox:on {"));
        EXPECT_TRUE(qss.contains("QComboBox QAbstractItemView::item:selected {"));
        EXPECT_FALSE(qss.contains("QSpinBox {"));
        EXPECT_TRUE(qss.contains("border-radius: 8px;"));
    }
}

// elevation::apply() attaches a themed QGraphicsDropShadowEffect with the
// tier geometry; elevation::sync_all() (called from apply_stylesheet)
// recolors it on theme switches without touching geometry.
TEST_F(ThemeManagerTest, ElevationRecolorsOnThemeSwitch)
{
    QWidget carrier;
    const ThemeTokens light = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    const ThemeTokens dark = tokens_for(ThemeFamily::Warm, ThemeType::Dark);

    elevation::apply(&carrier, elevation::Level::Card);
    auto* effect = qobject_cast<QGraphicsDropShadowEffect*>(carrier.graphicsEffect());
    ASSERT_NE(effect, nullptr);
    EXPECT_EQ(carrier.property("falconElevationLevel").toInt(),
              static_cast<int>(elevation::Level::Card));
    // Prototype .q-swatch drag ghost geometry "0 2px 12px" scaled ~1.5x
    // at the two-layer --shadow composite alpha (fourth-round visibility
    // retune: the literal tier read as flat in real screenshots).
    EXPECT_EQ(effect->blurRadius(), 18);
    EXPECT_EQ(effect->yOffset(), 3);
    EXPECT_EQ(effect->xOffset(), 0);
    EXPECT_EQ(effect->color(), light.shadow_card);

    elevation::sync_all(dark);
    EXPECT_EQ(effect->color(), dark.shadow_card);
    // Geometry is tier-fixed, recoloring must not drift it.
    EXPECT_EQ(effect->blurRadius(), 18);
    EXPECT_EQ(effect->yOffset(), 3);

    // Remaining tiers carry their own geometry and token slot.
    QWidget raised_widget;
    elevation::apply(&raised_widget, elevation::Level::Raised);
    auto* raised_effect =
        qobject_cast<QGraphicsDropShadowEffect*>(raised_widget.graphicsEffect());
    ASSERT_NE(raised_effect, nullptr);
    // Prototype .modal "0 24px 60px" condensed for in-window heroes.
    EXPECT_EQ(raised_effect->blurRadius(), 36);
    EXPECT_EQ(raised_effect->yOffset(), 10);
    EXPECT_EQ(raised_effect->color(), dark.shadow_raised);

    QWidget pop_widget;
    elevation::apply(&pop_widget, elevation::Level::Popover);
    auto* pop_effect =
        qobject_cast<QGraphicsDropShadowEffect*>(pop_widget.graphicsEffect());
    ASSERT_NE(pop_effect, nullptr);
    // Prototype --shadow-pop "0 12px 40px" scaled up.
    EXPECT_EQ(pop_effect->blurRadius(), 56);
    EXPECT_EQ(pop_effect->yOffset(), 16);
    EXPECT_EQ(pop_effect->color(), dark.shadow_pop);

    elevation::sync_all(light);
    EXPECT_EQ(pop_effect->color(), light.shadow_pop);
    EXPECT_EQ(raised_effect->color(), light.shadow_raised);
}

// Semantic tokens (UI-ELEVATION-001): success/warn take the prototype
// values per mode and stay constant across families; accent_soft derives
// from the family accent with a mode-dependent alpha (0.08 light / 0.14
// dark folded to alpha 20/36).
TEST_F(ThemeManagerTest, SemanticTokensVaryByMode)
{
    const ThemeTokens light_warm = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    const ThemeTokens dark_warm = tokens_for(ThemeFamily::Warm, ThemeType::Dark);

    EXPECT_EQ(light_warm.success, QColor(0x15, 0x80, 0x3d));
    EXPECT_EQ(light_warm.warn, QColor(0xb4, 0x53, 0x09));
    EXPECT_EQ(dark_warm.success, QColor(0x4a, 0xde, 0x80));
    EXPECT_EQ(dark_warm.warn, QColor(0xfb, 0xbf, 0x24));

    // accent_soft: accent rgb, mode-dependent alpha.
    EXPECT_EQ(light_warm.accent_soft.red(), light_warm.accent.red());
    EXPECT_EQ(light_warm.accent_soft.green(), light_warm.accent.green());
    EXPECT_EQ(light_warm.accent_soft.blue(), light_warm.accent.blue());
    EXPECT_EQ(light_warm.accent_soft.alpha(), 20);
    EXPECT_EQ(dark_warm.accent_soft.red(), dark_warm.accent.red());
    EXPECT_EQ(dark_warm.accent_soft.alpha(), 36);

    // Status badge soft plates: each semantic color's rgb at the prototype
    // .tag.* alpha (0.12 ≈ 31/255, mode-independent — distinct from the
    // --accent-soft plate at 0.08/0.14). The family is exactly the consumed
    // members (success/warn/danger; info is delegate-only and replaced in
    // QSS never). warn_soft rejoined when node cards grew .tag.warn chips
    // (UI-RD-002 差异 19); it must not silently disappear again.
    const QColor* const light_softs[] = {&light_warm.success_soft,
                                         &light_warm.warn_soft,
                                         &light_warm.danger_soft};
    const QColor* const light_bases[] = {&light_warm.success, &light_warm.warn,
                                         &light_warm.danger};
    const QColor* const dark_softs[] = {&dark_warm.success_soft,
                                        &dark_warm.warn_soft,
                                        &dark_warm.danger_soft};
    const QColor* const dark_bases[] = {&dark_warm.success, &dark_warm.warn,
                                        &dark_warm.danger};
    // Bound derived from the array sizes: a literal count here read past the
    // end once the family shrank (warn_soft removed), and an off-by-one loop
    // count is exactly how an unconsumed member would resurface silently.
    static_assert(sizeof(light_softs) / sizeof(light_softs[0]) == 3);
    const int n_softs = static_cast<int>(sizeof(light_softs) / sizeof(light_softs[0]));
    for (int i = 0; i < n_softs; ++i) {
        EXPECT_EQ(light_softs[i]->red(), light_bases[i]->red());
        EXPECT_EQ(light_softs[i]->green(), light_bases[i]->green());
        EXPECT_EQ(light_softs[i]->blue(), light_bases[i]->blue());
        EXPECT_EQ(light_softs[i]->alpha(), 31);
        EXPECT_EQ(dark_softs[i]->red(), dark_bases[i]->red());
        EXPECT_EQ(dark_softs[i]->green(), dark_bases[i]->green());
        EXPECT_EQ(dark_softs[i]->blue(), dark_bases[i]->blue());
        EXPECT_EQ(dark_softs[i]->alpha(), 31);
    }

    // Mode separation + success/warn mutual exclusion (both modes).
    EXPECT_NE(light_warm.success, dark_warm.success);
    EXPECT_NE(light_warm.warn, dark_warm.warn);
    EXPECT_NE(light_warm.success, light_warm.warn);
    EXPECT_NE(dark_warm.success, dark_warm.warn);

    // Constant across families (unlike accent-deriving tokens).
    for (const ThemeFamily family : kAllFamilies) {
        EXPECT_EQ(tokens_for(family, ThemeType::Light).success,
                  light_warm.success);
        EXPECT_EQ(tokens_for(family, ThemeType::Dark).warn, dark_warm.warn);
    }
}

// DIAG-003: each apply_stylesheet() records palette/QSS/total stage timing.
TEST_F(ThemeManagerTest, ApplyStylesheetRecordsSwitchTiming)
{
    manager_->apply_stylesheet();
    const auto timing = manager_->last_theme_switch_timing();
    ASSERT_TRUE(timing.has_value());
    EXPECT_GE(timing->total.count(), 0);
    EXPECT_GE(timing->palette.count(), 0);
    EXPECT_GE(timing->stylesheet.count(), 0);
    EXPECT_GE(timing->total, timing->palette);
    EXPECT_GE(timing->total, timing->stylesheet);
}

// semantic::status_key / status_color map TaskStatus to QSS attribute
// keys and the token colors; apply_stylesheet() (via set_theme) re-syncs
// the snapshot so painted colors follow theme switches.
TEST_F(ThemeManagerTest, StatusStyleMapsStatusToSemanticTokens)
{
    using falcon::TaskStatus;
    namespace semantic = falcon::desktop::semantic;

    const ThemeTokens light = tokens_for(ThemeFamily::Warm, ThemeType::Light);
    EXPECT_EQ(semantic::status_key(TaskStatus::Completed), QStringLiteral("done"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Failed), QStringLiteral("failed"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Paused), QStringLiteral("warn"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Cancelled), QStringLiteral("warn"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Downloading), QStringLiteral("running"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Pending), QStringLiteral("idle"));
    EXPECT_EQ(semantic::status_key(TaskStatus::Preparing), QStringLiteral("idle"));

    EXPECT_EQ(semantic::status_color(TaskStatus::Completed), light.success);
    EXPECT_EQ(semantic::status_color(TaskStatus::Failed), light.danger);
    // Prototype `.tag.*` roles: downloading is the info blue, paused /
    // cancelled are the neutral gray (never the accent or warn colors).
    EXPECT_EQ(semantic::status_color(TaskStatus::Paused), light.text_secondary);
    EXPECT_EQ(semantic::status_color(TaskStatus::Cancelled), light.text_secondary);
    EXPECT_EQ(semantic::status_color(TaskStatus::Downloading), light.info);
    EXPECT_EQ(semantic::status_color(TaskStatus::Pending), light.text_secondary);

    // Badge soft plates ride the same mapping (table delegate paints them
    // since table items bypass QSS). Paused/cancelled use the prototype
    // .tag.gray plate (--hover-bg, not --track); idle falls back to
    // --track. hover_bg and track are pinned distinct so the mapping
    // cannot silently collapse back onto the track plate.
    EXPECT_NE(light.hover_bg, light.track);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Completed), light.success_soft);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Failed), light.danger_soft);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Cancelled), light.hover_bg);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Paused), light.hover_bg);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Downloading), light.info_soft);
    EXPECT_EQ(semantic::status_soft_color(TaskStatus::Pending), light.track);

    // Out-of-range / invalid variants fall back instead of crashing.
    EXPECT_EQ(semantic::status_from_variant(QVariant()), TaskStatus::Pending);
    EXPECT_EQ(semantic::status_from_variant(QVariant(999)), TaskStatus::Pending);
    EXPECT_EQ(semantic::status_from_variant(QVariant(static_cast<int>(TaskStatus::Failed))),
              TaskStatus::Failed);

    // Theme switch re-syncs the snapshot (apply_stylesheet side effect).
    manager_->set_theme(ThemeType::Dark);
    const ThemeTokens dark = tokens_for(ThemeFamily::Warm, ThemeType::Dark);
    EXPECT_EQ(semantic::status_color(TaskStatus::Completed), dark.success);
    EXPECT_EQ(semantic::status_color(TaskStatus::Failed), dark.danger);
    manager_->set_theme(ThemeType::Light);
    EXPECT_EQ(semantic::status_color(TaskStatus::Completed), light.success);
}

// Status-bar chips (third round, 2026-12-05): the constant consumption
// point for the semantic colors must ship in both rendered stylesheets,
// matched by the chipStatus attribute selectors the widgets set at
// creation.
TEST_F(ThemeManagerTest, StatusChipsStyledInBothModes)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        EXPECT_TRUE(qss.contains(QLatin1String("QLabel#statusChip")));
        for (const char* key : {"running", "done", "warn", "failed"}) {
            EXPECT_TRUE(qss.contains(
                QStringLiteral("QLabel#statusChip[chipStatus=\"%1\"]").arg(key)))
                << "theme " << (theme == ThemeType::Light ? "light" : "dark")
                << " missing chip selector " << key;
        }
    }
}

// Grid card status badges (2026-12-05, fourth round): the pill style with
// its four semantic attribute selectors must ship in both rendered
// stylesheets, alongside the resolved {{*_soft}} hex-argb plates.
TEST_F(ThemeManagerTest, StatusBadgesStyledInBothModes)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        EXPECT_TRUE(qss.contains(QLatin1String("QLabel#cardStatusBadge")))
                << "theme " << (theme == ThemeType::Light ? "light" : "dark");
        for (const char* key : {"running", "done", "warn", "failed"}) {
            EXPECT_TRUE(qss.contains(
                QStringLiteral("QLabel#cardStatusBadge[taskStatus=\"%1\"]").arg(key)))
                << "theme " << (theme == ThemeType::Light ? "light" : "dark")
                << " missing badge selector " << key;
        }
    }
}

TEST_F(ThemeManagerTest, ActiveBadgeUsesInfoColorAndEtaUsesSecondaryText)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        qApp->setStyleSheet(manager_->stylesheet(theme));
        QLabel running(QStringLiteral("下载中"));
        running.setObjectName(QStringLiteral("cardStatusBadge"));
        running.setProperty("taskStatus", QStringLiteral("running"));
        QLabel eta(QStringLiteral("剩余 3分50秒"));
        eta.setObjectName(QStringLiteral("cardStatusBadge"));
        eta.setProperty("taskStatus", QStringLiteral("eta"));
        running.show();
        eta.show();
        qApp->processEvents();
        const auto tokens = tokens_for(manager_->family(), theme);
        EXPECT_EQ(running.palette().color(QPalette::WindowText), tokens.info);
        EXPECT_EQ(eta.palette().color(QPalette::WindowText), tokens.text_secondary);
        EXPECT_EQ(eta.font().pixelSize(), 12);
        EXPECT_EQ(eta.font().weight(), QFont::Normal);
    }
}

// 差异 33(UI-RD-002):节头/行标签字号层级。原型 .section-card h3
// 14px/700 正文色、.s-label/.f-info b 13px 正文色、副行 12px 灰小字;
// 修复前节头与行标签共用 #sectionLabel(11px/600 灰),节头比自身 12px
// 副行还小。这里把真实样式表应用到真实组件,按字体度量断言三档层级
// (字符串包含断言无法证明层级,必须看渲染后的 font)。
TEST_F(ThemeManagerTest, SectionTitleAndRowLabelHierarchy)
{
    qApp->setStyleSheet(manager_->stylesheet(ThemeType::Light));
    const ThemeTokens tokens = tokens_for(ThemeFamily::Warm, ThemeType::Light);

    std::unique_ptr<QWidget> card(
        proto::section_card(QStringLiteral("节标题"), nullptr));
    std::unique_ptr<QWidget> row(
        proto::setting_row(QStringLiteral("行标签"), QStringLiteral("说明"),
                           nullptr, nullptr));
    ASSERT_NE(card, nullptr);
    ASSERT_NE(row, nullptr);

    auto* title = card->findChild<QLabel*>(QStringLiteral("sectionTitle"));
    auto* label = row->findChild<QLabel*>(QStringLiteral("rowLabel"));
    auto* caption = row->findChild<QLabel*>(QStringLiteral("summaryCaption"));
    ASSERT_NE(title, nullptr) << "section_card title must carry #sectionTitle";
    ASSERT_NE(label, nullptr) << "setting_row label must carry #rowLabel";
    ASSERT_NE(caption, nullptr);

    card->show();
    row->show();
    card->ensurePolished();
    row->ensurePolished();
    qApp->processEvents();

    EXPECT_EQ(title->font().pixelSize(), tokens.type.heading);
    EXPECT_EQ(title->font().weight(), QFont::Bold);
    EXPECT_EQ(label->font().pixelSize(), tokens.type.base);
    EXPECT_EQ(caption->font().pixelSize(), 12);
    // 层级:节头 > 副行(修复前 11px < 12px,倒置)
    EXPECT_GT(title->font().pixelSize(), caption->font().pixelSize());
}

} // namespace
TEST_F(ThemeManagerTest, StatusBarQssUsesTintedBackgroundAndDividerTopBorder)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        const QString qss = manager_->stylesheet(theme);
        EXPECT_FALSE(qss.contains(QStringLiteral("{{status_bg}}")));
        EXPECT_FALSE(qss.contains(QStringLiteral("{{window}};")));
        EXPECT_TRUE(qss.contains(QStringLiteral("#statusBar {")));
        EXPECT_TRUE(qss.contains(QStringLiteral("border-top: 1px solid")));
        EXPECT_FALSE(qss.contains(QStringLiteral("background-color: {{window}}")));
    }
}

TEST_F(ThemeManagerTest, SummaryValueKeepsTwentyPxHeadingFont)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        QString qss = manager_->stylesheet(theme);
        qss.remove(QLatin1Char('\r'));
        EXPECT_TRUE(qss.contains(QStringLiteral("#summaryValue {")))
            << "统计汇总数字规则应存在";
        EXPECT_TRUE(qss.contains(QStringLiteral("font-size: 20px;")));
    }
    // Applied font after polish: the label keeps #summaryValue's 20px/600.
    const QString previous = qApp->styleSheet();
    qApp->setStyleSheet(manager_->stylesheet(falcon::desktop::ThemeType::Light));
    QLabel label;
    label.setObjectName(QStringLiteral("summaryValue"));
    label.ensurePolished();
    EXPECT_EQ(label.font().pixelSize(), 20);
    EXPECT_EQ(label.font().weight(), 600);
    qApp->setStyleSheet(previous);
}

TEST_F(ThemeManagerTest, DownloadFilterPillRulesKeepSharedTabsIntact)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        QString qss = manager_->stylesheet(theme);
        qss.remove(QLatin1Char('\r'));
        EXPECT_TRUE(qss.contains(QStringLiteral("QPushButton#downloadFilterButton:checked")))
            << "状态药丸选中规则应存在";
        EXPECT_TRUE(qss.contains(QStringLiteral("QPushButton#downloadState:checked {")))
            << "其它页共用的下划线规则保持不变";
    }
}

TEST_F(ThemeManagerTest, LibraryTabBarUsesCapsuleRules)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        QString qss = manager_->stylesheet(theme);
        qss.remove(QLatin1Char('\r'));
        EXPECT_TRUE(qss.contains(QStringLiteral("QWidget#libraryTabBar {")))
            << "库页签宿主应有底部分隔线规则";
        EXPECT_TRUE(qss.contains(QStringLiteral("QPushButton#libraryTabButton:checked {")));
        EXPECT_FALSE(qss.contains(QStringLiteral("{{accent_soft}}")));
    }
}

TEST_F(ThemeManagerTest, SettingsRowsUsePrototypeFontHierarchy)
{
    for (const auto theme : {falcon::desktop::ThemeType::Light, falcon::desktop::ThemeType::Dark}) {
        QString qss = manager_->stylesheet(theme);
        qss.remove(QLatin1Char('\r'));
        // Row label 13px / row description 12px (prototype .s-label/.s-desc).
        EXPECT_TRUE(qss.contains(QStringLiteral("QGroupBox QLabel#settingsRowTitle {\n    font-size: 13px;")))
            << "设置行标题应为 13px";
        EXPECT_TRUE(qss.contains(QStringLiteral("QGroupBox QLabel#settingsRowDesc {\n    font-size: 12px;")))
            << "设置行说明应为 12px";
        // The 18px appearance specialisation and the 15px title exception are gone.
        EXPECT_FALSE(qss.contains(QStringLiteral("QLabel#settingsRowTitle {\n    font-size: 15px;")))
            << "外观组 15px 标题例外应已移除";
        EXPECT_FALSE(qss.contains(QStringLiteral("#appearanceGroup {\n    padding-top: 44px;\n    font-size: 18px;")))
            << "外观组不应再特设 18px";
        EXPECT_FALSE(qss.contains(QStringLiteral("#appearanceGroup::title {\n    top: 16px;\n    font-size: 18px;")))
            << "外观组标题不应再特设 18px";
    }
}


} // namespace falcon::desktop

TEST(SpeedFloatWidgetTest, CompactAndDetailBothDockToFlush18x56PillAndRestoreOnExpand)
{
    auto* screen = QGuiApplication::primaryScreen();
    ASSERT_NE(screen, nullptr);
    const QRect area = screen->availableGeometry();

    falcon::desktop::SpeedFloatWidget widget;
    // Keep edge docking off until the widget is placed, so the deferred
    // show-time dock evaluation cannot dock before we record geometry.
    widget.set_edge_dock_enabled(false);
    widget.set_hover_detail_enabled(false);
    falcon::desktop::SpeedFloatWidget::Stats stats;
    stats.download_speed = 1500000;
    stats.active_tasks = 2;
    widget.update_stats(stats);

    // Case 1: compact form left dock
    widget.setCompact(true);
    widget.show();
    widget.resize(widget.sizeHint());
    const int y_target = qMin(area.top() + 140, area.bottom() - 100);
    widget.move(area.left() + 2, y_target);
    QApplication::processEvents();
    widget.move(area.left() + 2, y_target);
    QApplication::processEvents();
    ASSERT_EQ(widget.dock_side(), 0);
    const QRect compact_before = widget.geometry();
    EXPECT_GT(compact_before.width(), 18);

    // Keep the synthetic cursor off the widget: underMouse() intentionally
    // blocks dock geometry changes while the pointer hovers the surface.
    QCursor::setPos(area.center());
    QApplication::processEvents();
    widget.set_edge_dock_enabled(true);
    EXPECT_EQ(widget.dock_side(), 1);
    EXPECT_EQ(widget.size(), QSize(18, 56));
    EXPECT_EQ(widget.x(), area.left()) << "Left pill must be flush with screen edge (zero horizontal shadow gap)";
    ASSERT_NE(widget.dock_pill_widget(), nullptr);
    EXPECT_TRUE(widget.dock_pill_widget()->isVisible());
    EXPECT_FALSE(widget.findChild<QToolButton*>("floatCompactButton")->isVisible());

    // Hover Enter on dock pill expands and restores original compact geometry
    QEnterEvent enter_ev(QPointF(2, 2), QPointF(2, 2), QPointF(2, 2));
    QApplication::sendEvent(widget.dock_pill_widget(), &enter_ev);
    EXPECT_EQ(widget.dock_side(), 0);
    EXPECT_TRUE(widget.is_compact());
    EXPECT_EQ(widget.geometry(), compact_before) << "Expand must restore exact pre-dock geometry";

    // Case 2: detail form right dock and click expand
    widget.set_edge_dock_enabled(false);
    widget.setCompact(false);
    widget.resize(widget.sizeHint());
    QApplication::processEvents();
    widget.move(area.right() - widget.width() + 1 - 2, qMin(area.top() + 160, area.bottom() - 100));
    QApplication::processEvents();
    widget.move(area.right() - widget.width() + 1 - 2, qMin(area.top() + 160, area.bottom() - 100));
    QApplication::processEvents();
    ASSERT_EQ(widget.dock_side(), 0);
    const QRect detail_before = widget.geometry();
    EXPECT_GT(detail_before.width(), 18);

    QCursor::setPos(area.center());
    QApplication::processEvents();
    widget.set_edge_dock_enabled(true);
    EXPECT_EQ(widget.dock_side(), 2);
    EXPECT_EQ(widget.size(), QSize(18, 56));
    EXPECT_EQ(widget.x() + widget.width() - 1, area.right()) << "Right pill flush with right screen edge";
    EXPECT_TRUE(widget.dock_pill_widget()->isVisible());

    QMouseEvent click_ev(QEvent::MouseButtonPress, QPointF(5, 20), QPointF(5, 20),
                         widget.dock_pill_widget()->mapToGlobal(QPoint(5, 20)),
                         Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(widget.dock_pill_widget(), &click_ev);
    EXPECT_EQ(widget.dock_side(), 0);
    EXPECT_FALSE(widget.is_compact()) << "Detail form preserved after dock-expand cycle";
    auto* detail_card = widget.findChild<QFrame*>("speedFloatCard");
    ASSERT_NE(detail_card, nullptr);
    EXPECT_TRUE(detail_card->isVisible());
    EXPECT_EQ(widget.geometry(), detail_before);
    widget.close();
}

int main(int argc, char** argv)
{
    // 与 clipboard 测试同口径：优先环境给出的真实平台（xvfb-run 的 xcb /
    // 桌面会话）；无显示环境回落 offscreen——QPalette/QStyle/QSS 渲染在
    // offscreen 均可用。
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM") &&
        qEnvironmentVariableIsEmpty("DISPLAY") &&
        qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);
    falcon::desktop::install_ui_fonts(app);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
