/**
 * @file theme_tokens.hpp
 * @brief 语义色彩 token(主题家族 Warm/Cold/Graphite × 亮/暗)
 *
 * 「warm console」为默认家族:暖石色中性底 + falcon 橙单强调色,与
 * 文档站(docs/)同源。Cold/Graphite 两家族是冷中性底变体(取自
 * ui_sandbox --redesign 模式的色板考古)。QSS 资源文件(fluent_*.qss)
 * 已模板化为 {{token}} 占位符,由 ThemeManager::stylesheet() 按
 * tokens_for(family, theme) 逐 token 填充;图标着色共用同一组 token。
 * 调色只改这里,禁止在页面代码里出现硬编码颜色。
 *
 * 对比度基线(WCAG AA,warm 家族,按变体表色值 Python 实算):亮 text
 * 14.5:1、accent 4.8:1、白字于 accent 上 5.2:1、secondary 8.4:1;暗
 * text 16.7:1、accent 9.4:1、accent 上深字 8.9:1、secondary 8.1:1
 * ——三家族全部 24 个前景/背景配对 ≥4.5:1。
 *
 * @author Falcon Team
 * @date 2026-09-17
 */

#pragma once

#include "theme_manager.hpp"

#include <QColor>
#include <QString>

namespace falcon::desktop {

/**
 * @brief 控件形状参数(圆角,单位 px)
 *
 * 三家族初始同值——变体表只定义色板,形状差异待 Phase B
 * 对照原型裁决后按需分档。经 ThemeManager::render_qss 的 subn
 * 数值替换写入 QSS 模板占位符({{radius_card}}/{{radius_control}}/
 * {{radius_small}}),渲染产物与旧字面值逐字节一致。
 */
struct ThemeShape {
    int radius_card    = 12; // 卡片/面板/菜单
    int radius_control = 8;  // 按钮/输入/下拉/spinbox
    int radius_small   = 4;  // toolButton/行内钮/菜单项/tooltip/navTab/分段容器
};

/**
 * @brief 排版刻度(字号,单位 px)。正文与辅助文字采用更易读的桌面尺寸，
 * 避免高分屏与远程桌面呈现时过细。经 render_qss 写入 QSS 模板
 * ({{font_base}}/{{font_secondary}}/{{font_caption}}/{{font_heading}}/
 * {{font_title}}/{{font_display}}),未挂占位符的零散字号仍为字面值。
 */
struct ThemeTypography {
    int base      = 15; // 正文与导航标签
    int secondary = 14; // 说明文字
    int caption   = 12; // 元信息/徽标最小字号
    int heading   = 16; // 区块标题
    int title     = 20; // 页面标题
    int display   = 24; // 统计数字
};

/**
 * @brief 间距/内边距刻度(单位 px)——原型高频值搬运。QSS 侧已消费
 * 按钮 padding({{pad_control_y}}/{{pad_control_x}});布局代码可按需
 * 读取,尚未全量接线(卡片内距等仍为各页字面值)。
 */
struct ThemeSpacing {
    int gap_xs          = 2;
    int gap_sm          = 6;  // .btn 内图标 gap
    int gap_md          = 8;  // 原型 flex gap 最高频值
    int gap_lg          = 14;
    int control_pad_x   = 14; // 原型 .btn padding: 7px 14px
    int control_pad_y   = 7;
    int card_pad_x      = 18; // 原型 .section-card padding: 16px 18px
    int card_pad_y      = 16;
};

/**
 * @brief 语义角色色彩集合(角色命名,非外观命名)
 */
struct ThemeTokens {
    QColor window;            // 窗体底(暖石/暖黑)
    QColor card;              // 卡片/表面底(QSS 占位符 {{surface}})
    QColor text;              // 主文字
    QColor text_secondary;    // 次要文字
    QColor text_disabled;     // 禁用文字
    QColor accent;            // 品牌强调色(交互色)
    QColor accent_hover;
    QColor accent_pressed;
    QColor accent_text;       // accent 底上的文字(dark 下 accent 变亮,文字转深)
    QColor divider;           // 分隔线(palette 融合用,与卡片描边同源)
    QColor hover_overlay;     // 行/项悬停覆盖层(低对比,保持中性)
    QColor danger;            // 危险操作(close hover / 删除)
    QColor success;           // semantic success (completed states)
    QColor warn;              // semantic warning (paused / interrupted)
    // 语义软底(status badge 徽标底色;与 accent_soft 同为 hex-argb 直替,
    // alpha 折算 0.08 light / 0.14 dark,见下方派生段)
    // 家族成员 = 有消费者的成员:success_soft/danger_soft 服务完成/失败徽标,
    // warn_soft 于 2026-12-07 回归——UI-RD-002 差异 19 把节点卡状态从纯文本
    // 角色改为原型 .tag.warn 软底徽标(离线/未连接),出现真实 QSS 消费方
    // (#nodeTag[tagRole="warn"]),差异 7 的「无消费者」删除依据不再成立。
    QColor success_soft;
    QColor warn_soft;
    QColor danger_soft;
    // ---- Elevation shadows (consumed by utils/elevation.cpp via
    // QGraphicsDropShadowEffect; QSS has no box-shadow so this tier
    // lives outside the stylesheet). Alpha channel carries opacity;
    // geometry (blur/dy) lives in elevation.cpp and mirrors the
    // prototype CSS values 1:1.
    QColor shadow_card;       // tier 1 cards (--shadow two-layer composite, a≈0.107)
    QColor shadow_raised;     // tier 2 in-window heroes (.modal, condensed)
    QColor shadow_pop;        // tier 3 popovers (--shadow-pop, 0/12/40)
    // ---- 以下字段服务 QSS 模板占位符(见 ThemeManager::stylesheet) ----
    QColor input_bg;          // {{input_bg}} 输入控件底
    QColor card_border;       // {{card}} 卡片/面板描边(占位符名沿任务书)
    QColor control_border;    // {{divider}} 控件描边/强分隔
    QColor card_border_hover; // {{divider_weak}} 卡片悬停描边
    QColor surface_deep;      // {{surface_deep}} 分段钮选中底(dark)
    QColor danger_pressed;    // {{danger_pressed}} 危险钮按压底
    QColor hover_bg;          // {{hover_bg}} 实底悬停(亮色表;dark 走 hover_overlay)
    QColor primary_disabled_bg; // {{primary_disabled_bg}} 主按钮禁用底(亮色表)
    QColor accent_soft;       // {{accent_soft}} accent 低透明软底(徽标/图标盘)
    // ---- 以下为 ui-next 原型 --card-hover/--accent-ring/--track/--logo/
    // --info 逐个搬入的 token(2026-12-05 二次收口)。accent_ring 是
    // rgba,由 FocusRing 绘制控件外圈，QSS 单独控制边框色。
    // logo 在原型六块恒为 #ffa07a(品牌色,不随主题)。
    QColor card_hover;        // {{card_hover}} 卡片悬停实底(替代 overlay hack)
    QColor accent_ring;       // {{accent_ring}} 焦点环(accent 低透明)
    QColor track;             // {{track}} 进度槽/滑轨底
    QColor logo;              // 品牌 logo 色(原型恒定,不随家族/主题变)
    QColor info;              // {{info}} 信息语义色(原型 --info)
    QColor info_soft;         // 徽标软底(info 低 alpha,表格状态徽标用)
    QString checkbox_checked;   // {{checkbox_checked}} 勾选态图标 qrc 路径(家族×主题变体)
    QString checkbox_unchecked; // {{checkbox_unchecked}} 未勾选态图标 qrc 路径
    QString combo_arrow;        // {{combo_arrow}} 下拉箭头图标 qrc 路径(家族×主题变体)
    ThemeShape shape;         // 控件圆角三档(卡片 12/控件 8/小件 4)
    ThemeTypography type;     // 排版六档(原型 styles.css 逐值搬运)
    ThemeSpacing spacing;     // 间距/内边距刻度(原型高频值)
};

namespace detail {

/**
 * @brief 单个家族×主题的 token 全量构造(与 QSS 模板原 hex 一一对应)
 *
 * divider 与 card_border 同源(卡片描边色兼任 palette 分隔线);
 * hover_bg/primary_disabled_bg 仅在亮色模板出现,dark 取邻近控件底
 * 值占位以保证字段恒有效;hover_overlay 各家族共用(rgba 不随家族变化)。
 * (Elevation tokens: shadow_* tint/alpha varies by mode only -- light
 * tints per family neutral, dark pure black; geometry blur/dy is fixed
 * in utils/elevation.cpp.)
 */
inline ThemeTokens make_tokens(ThemeFamily family, ThemeType theme)
{
    ThemeTokens t;
    const bool extended = family >= ThemeFamily::Violet;
    const auto base = extended ? ThemeFamily::Warm : family;
    if (theme == ThemeType::Dark) {
        t.hover_overlay  = QColor(255, 255, 255, 15); // rgba(255,255,255,0.06)
        t.danger         = QColor(0xf8, 0x71, 0x71); // prototype --err dark
        t.danger_pressed = QColor(0xd8, 0x58, 0x58); // derived step-down
        t.info           = QColor(0x93, 0xc5, 0xfd); // prototype --info dark
        // Dark elevation follows the prototype --shadow/--shadow-pop:
        // pure black tint; the card alpha is per family (warm 0.35 /
        // cold 0.4 / graphite 0.45) and the popover alpha is 0.6 for
        // every family. Raised has no prototype counterpart and ramps
        // at the per-family card/pop midpoint.
        t.shadow_pop     = QColor(0, 0, 0, 153);
        // Semantic colors (prototype --ok/--warn dark values, constant
        // across families like light mode).
        t.success        = QColor(0x4a, 0xde, 0x80);
        t.warn           = QColor(0xfb, 0xbf, 0x24);
        switch (base) {
            case ThemeFamily::Warm:
                t.shadow_card   = QColor(0, 0, 0, 89);   // rgba(0,0,0,0.35)
                t.shadow_raised = QColor(0, 0, 0, 121);  // card/pop midpoint
                t.card_hover    = QColor(0x2d, 0x26, 0x20); // prototype --card-hover
                t.track         = QColor(0x31, 0x2a, 0x24); // prototype --track
                t.window          = QColor(0x16, 0x12, 0x0f);
                t.card            = QColor(0x22, 0x1c, 0x16);
                t.text            = QColor(0xf7, 0xf2, 0xec);
                t.text_secondary  = QColor(0xbc, 0xb2, 0xa6);
                t.text_disabled   = QColor(0x75, 0x6c, 0x62);
                t.accent          = QColor(0xff, 0xa0, 0x7a);
                t.accent_hover    = QColor(0xff, 0xb2, 0x8c);
                t.accent_pressed  = QColor(0xe0, 0x87, 0x5e);
                t.accent_text     = QColor(0x27, 0x14, 0x0a);
                t.divider         = QColor(0x3a, 0x32, 0x2a);
                t.input_bg        = QColor(0x2d, 0x26, 0x20);
                t.card_border     = QColor(0x4e, 0x45, 0x3c); // prototype --border
                t.control_border  = QColor(0x3a, 0x32, 0x2a); // prototype --divider
                t.card_border_hover = QColor(0x5a, 0x4f, 0x44);
                t.surface_deep    = QColor(0x36, 0x2e, 0x26);
                t.hover_bg        = t.input_bg;
                t.primary_disabled_bg = t.input_bg;
                break;
            case ThemeFamily::Cold:
                t.shadow_card   = QColor(0, 0, 0, 102);  // rgba(0,0,0,0.4)
                t.shadow_raised = QColor(0, 0, 0, 128);  // card/pop midpoint
                t.card_hover    = QColor(0x22, 0x26, 0x2d); // prototype --card-hover
                t.track         = QColor(0x26, 0x2b, 0x33); // prototype --track
                t.window          = QColor(0x13, 0x15, 0x19);
                t.card            = QColor(0x1b, 0x1e, 0x24);
                t.text            = QColor(0xf5, 0xf7, 0xfa);
                t.text_secondary  = QColor(0x98, 0xa0, 0xab);
                t.text_disabled   = QColor(0x5a, 0x61, 0x69);
                t.accent          = QColor(0x5b, 0x9d, 0xf5);
                t.accent_hover    = QColor(0x7a, 0xb1, 0xf8);
                t.accent_pressed  = QColor(0x45, 0x85, 0xe0);
                t.accent_text     = QColor(0x0d, 0x1a, 0x2b);
                t.divider         = QColor(0x2b, 0x30, 0x38);
                t.input_bg        = QColor(0x22, 0x26, 0x2d);
                t.card_border     = QColor(0x36, 0x3c, 0x45); // prototype --border
                t.control_border  = QColor(0x2b, 0x30, 0x38); // prototype --divider
                t.card_border_hover = QColor(0x3d, 0x44, 0x4e);
                t.surface_deep    = QColor(0x26, 0x2b, 0x33);
                t.hover_bg        = t.input_bg;
                t.primary_disabled_bg = t.input_bg;
                break;
            case ThemeFamily::Graphite:
                t.shadow_card   = QColor(0, 0, 0, 115);  // rgba(0,0,0,0.45)
                t.shadow_raised = QColor(0, 0, 0, 134);  // card/pop midpoint
                t.card_hover    = QColor(0x1d, 0x23, 0x26); // prototype --card-hover
                t.track         = QColor(0x22, 0x2a, 0x2d); // prototype --track
                t.window          = QColor(0x0f, 0x12, 0x14);
                t.card            = QColor(0x16, 0x1b, 0x1e);
                t.text            = QColor(0xee, 0xf2, 0xf0);
                t.text_secondary  = QColor(0x9b, 0xa5, 0xa2);
                t.text_disabled   = QColor(0x5d, 0x66, 0x63);
                t.accent          = QColor(0x34, 0xd3, 0x99);
                t.accent_hover    = QColor(0x5f, 0xe0, 0xae);
                t.accent_pressed  = QColor(0x1f, 0xb0, 0x7e);
                t.accent_text     = QColor(0x05, 0x20, 0x17);
                t.divider         = QColor(0x26, 0x2d, 0x31);
                t.input_bg        = QColor(0x1d, 0x23, 0x26);
                t.card_border     = QColor(0x33, 0x3c, 0x40); // prototype --border
                t.control_border  = QColor(0x26, 0x2d, 0x31); // prototype --divider
                t.card_border_hover = QColor(0x3b, 0x44, 0x49);
                t.surface_deep    = QColor(0x22, 0x2a, 0x2d);
                t.hover_bg        = t.input_bg;
                t.primary_disabled_bg = t.input_bg;
                break;
            default: break; // Extended palettes use the warm base.
        }
    } else {
        t.hover_overlay  = QColor(0, 0, 0, 10); // rgba(0,0,0,0.04)
        t.danger         = QColor(0xb9, 0x1c, 0x1c); // prototype --err light
        t.danger_pressed = QColor(0x99, 0x1b, 0x1b); // derived step-down
        t.info           = QColor(0x1d, 0x4e, 0xd8); // prototype --info light
        // Light elevation: shadow tint follows the family neutral rgb from
        // the prototype --shadow custom properties. Card alpha is the
        // two-layer --shadow composite 1-(1-0.07)(1-0.04) ≈ 0.107 (the
        // literal layer-1 0.07 was invisible under Qt's blur distribution
        // in the third-round screenshot review); popover alpha is per
        // family (warm/cold 0.18, graphite 0.2). Raised condenses the
        // .modal shadow for in-window heroes at a constant 0.16.
        const QColor shadow_tint = base == ThemeFamily::Warm   ? QColor(41, 37, 36)
                                   : family == ThemeFamily::Cold ? QColor(30, 37, 44)
                                                                 : QColor(27, 35, 31);
        t.shadow_card    = QColor(shadow_tint.red(), shadow_tint.green(), shadow_tint.blue(), 27);
        // Semantic colors (prototype --ok/--warn light values, constant
        // across families).
        t.success        = QColor(0x15, 0x80, 0x3d);
        t.warn           = QColor(0xb4, 0x53, 0x09);
        switch (base) {
            case ThemeFamily::Warm:
                t.shadow_raised  = QColor(shadow_tint.red(), shadow_tint.green(), shadow_tint.blue(), 41);
                t.shadow_pop     = QColor(shadow_tint.red(), shadow_tint.green(), shadow_tint.blue(), 46);
                t.card_hover     = QColor(0xfa, 0xf8, 0xf5); // prototype --card-hover
                t.track          = QColor(0xec, 0xea, 0xe6); // prototype --track
                t.window          = QColor(0xf6, 0xf4, 0xf1);
                t.card            = QColor(0xff, 0xff, 0xff);
                t.text            = QColor(0x29, 0x25, 0x24);
                t.text_secondary  = QColor(0x57, 0x53, 0x4e);
                t.text_disabled   = QColor(0xa8, 0xa2, 0x9e);
                t.accent          = QColor(0xc2, 0x41, 0x0c);
                t.accent_hover    = QColor(0x9a, 0x34, 0x12);
                t.accent_pressed  = QColor(0x7c, 0x2d, 0x12);
                t.accent_text     = QColor(0xff, 0xff, 0xff);
                t.divider         = QColor(0xe7, 0xe5, 0xe4);
                t.input_bg        = QColor(0xed, 0xea, 0xe5);
                t.card_border     = QColor(0xdc, 0xd7, 0xd1); // prototype --border
                t.control_border  = QColor(0xe7, 0xe5, 0xe4); // prototype --divider
                t.card_border_hover = QColor(0xcb, 0xc5, 0xbf);
                t.surface_deep    = t.input_bg;
                t.hover_bg        = QColor(0xf5, 0xf2, 0xee);
                t.primary_disabled_bg = QColor(0xe7, 0xe1, 0xd9);
                break;
            case ThemeFamily::Cold:
                t.shadow_raised  = QColor(shadow_tint.red(), shadow_tint.green(), shadow_tint.blue(), 41);
                t.shadow_pop     = QColor(shadow_tint.red(), shadow_tint.green(), shadow_tint.blue(), 46);
                t.card_hover     = QColor(0xf8, 0xfa, 0xfc); // prototype --card-hover
                t.track          = QColor(0xe6, 0xeb, 0xf0); // prototype --track
                t.window          = QColor(0xf4, 0xf6, 0xf8);
                t.card            = QColor(0xff, 0xff, 0xff);
                t.text            = QColor(0x1e, 0x25, 0x2c);
                t.text_secondary  = QColor(0x5c, 0x66, 0x72);
                t.text_disabled   = QColor(0xa2, 0xab, 0xb5);
                t.accent          = QColor(0x2f, 0x6f, 0xd0);
                t.accent_hover    = QColor(0x27, 0x5c, 0xb3);
                t.accent_pressed  = QColor(0x1f, 0x4c, 0x96);
                t.accent_text     = QColor(0xff, 0xff, 0xff);
                t.divider         = QColor(0xde, 0xe3, 0xe8);
                t.input_bg        = QColor(0xe3, 0xe8, 0xed);
                t.card_border     = QColor(0xd2, 0xd9, 0xe0); // prototype --border
                t.control_border  = QColor(0xde, 0xe3, 0xe8); // prototype --divider
                t.card_border_hover = QColor(0xc5, 0xcc, 0xd4);
                t.surface_deep    = t.input_bg;
                t.hover_bg        = QColor(0xee, 0xf1, 0xf4);
                t.primary_disabled_bg = QColor(0xe1, 0xe8, 0xf0);
                break;
            case ThemeFamily::Graphite:
                t.shadow_raised  = QColor(shadow_tint.red(), shadow_tint.green(), shadow_tint.blue(), 41);
                t.shadow_pop     = QColor(shadow_tint.red(), shadow_tint.green(), shadow_tint.blue(), 51);
                t.card_hover     = QColor(0xf8, 0xfa, 0xf9); // prototype --card-hover
                t.track          = QColor(0xe4, 0xeb, 0xe7); // prototype --track
                t.window          = QColor(0xf4, 0xf7, 0xf5);
                t.card            = QColor(0xff, 0xff, 0xff);
                t.text            = QColor(0x1b, 0x23, 0x1f);
                t.text_secondary  = QColor(0x55, 0x60, 0x5b);
                t.text_disabled   = QColor(0xa1, 0xaa, 0xa6);
                t.accent          = QColor(0x0b, 0x7d, 0x59);
                t.accent_hover    = QColor(0x09, 0x66, 0x49);
                t.accent_pressed  = QColor(0x06, 0x4f, 0x39);
                t.accent_text     = QColor(0xff, 0xff, 0xff);
                t.divider         = QColor(0xe0, 0xe6, 0xe3);
                t.input_bg        = QColor(0xe2, 0xe9, 0xe5);
                t.card_border     = QColor(0xd3, 0xdd, 0xd8); // prototype --border
                t.control_border  = QColor(0xe0, 0xe6, 0xe3); // prototype --divider
                t.card_border_hover = QColor(0xc2, 0xcd, 0xc7);
                t.surface_deep    = t.input_bg;
                t.hover_bg        = QColor(0xee, 0xf2, 0xf0);
                t.primary_disabled_bg = QColor(0xdc, 0xeb, 0xe3);
                break;
            default: break; // Extended palettes use the warm base.
        }
    }
    if (extended) {
        // ui-next styles.css uses color-mix(in srgb, ...) for these palettes.
        const auto mix = [](QColor a, int percent, QColor b) {
            auto channel = [percent](int x, int y) {
                return (x * percent + y * (100 - percent) + 50) / 100;
            };
            return QColor(channel(a.red(), b.red()), channel(a.green(), b.green()),
                          channel(a.blue(), b.blue()));
        };
        const bool dark = theme == ThemeType::Dark;
        constexpr QRgb accents[][2] = {
            {0x6d38bd, 0xc7a6ff}, {0x006b76, 0x52d9e5},
            {0xac205d, 0xff96be}, {0x895500, 0xffca63}
        };
        const int index = static_cast<int>(family) - static_cast<int>(ThemeFamily::Violet);
        t.accent = QColor::fromRgb(accents[index][dark]);
        if (dark) {
            t.card = mix(t.accent, 6, QColor(25, 25, 29));
            t.text = QColor(246, 246, 250);
            t.text_secondary = QColor(193, 193, 204);
            t.text_disabled = QColor(150, 150, 164);
            t.accent_text = QColor(19, 19, 26);
            t.danger = QColor(251, 133, 133);
            t.shadow_card = QColor(0, 0, 0, 85);
        }
        t.window = dark ? mix(t.accent, 4, QColor(16, 16, 20))
                        : mix(t.accent, 3, QColor(250, 250, 250));
        t.accent_hover = dark ? mix(t.accent, 80, Qt::white) : mix(t.accent, 84, Qt::black);
        t.accent_pressed = mix(t.accent, dark ? 85 : 72, Qt::black);
        t.divider = t.control_border = mix(t.text, 12, t.card);
        t.card_border = mix(t.text, 21, t.card);
        t.card_border_hover = mix(t.text, 30, t.card);
        t.track = t.input_bg = t.primary_disabled_bg = mix(t.text, 8, t.card);
        t.card_hover = mix(t.accent, 4, t.card);
        t.hover_bg = mix(t.accent, 7, t.card);
        t.surface_deep = mix(t.text, 10, t.card);
    }
    // Accent-soft plate: accent rgb at a mode-dependent low alpha
    // (prototype --accent-soft: 0.08 light / 0.14 dark). Derived here so
    // family accent retunes flow through automatically.
    t.accent_soft = QColor(t.accent.red(), t.accent.green(), t.accent.blue(),
                           theme == ThemeType::Dark ? 36 : 20);
    // 语义软底:原型 .tag.ok/.err/.info 的底色是全局规则
    // rgba(...,.12) 且不分亮暗(styles.css 无 @media 覆盖),与
    // --accent-soft 的 0.08/0.14 是两套不同口径。故此处用固定
    // 0.12(255*0.12≈31)两模式同值,派生自各语义色使家族/模式
    // 重调自动传导。
    const int soft_alpha = 31;
    t.success_soft = QColor(t.success.red(), t.success.green(), t.success.blue(), soft_alpha);
    t.warn_soft = QColor(t.warn.red(), t.warn.green(), t.warn.blue(), soft_alpha);
    t.danger_soft = QColor(t.danger.red(), t.danger.green(), t.danger.blue(), soft_alpha);
    // info 徽标软底:与 success/danger_soft 同款派生,使表格「下载中」
    // 蓝徽标与其它状态徽标同一低 alpha 体系。
    t.info_soft = QColor(t.info.red(), t.info.green(), t.info.blue(), soft_alpha);
    // Focus ring: accent rgb at the prototype --accent-ring alpha
    // (0.28 light / 0.34 dark).
    t.accent_ring = QColor(t.accent.red(), t.accent.green(), t.accent.blue(),
                           extended ? 77 : (theme == ThemeType::Dark ? 87 : 71));
    // Brand logo color: the prototype pins --logo to #ffa07a in all six
    // token blocks (it never follows family or mode).
    t.logo = QColor(0xff, 0xa0, 0x7a);
    // checkbox 图标走家族×主题 28 枚 qrc 预生成 SVG 变体
    // (resources/icons/checkbox-*-<family>-<theme>.svg):几何同形,
    // 着色取本家族色板(checked 底=accent/勾=accent_text,unchecked
    // 底=card/描边环=亮暗各自的中性环色),由 render_qss 经
    // {{checkbox_*}} 占位符写入 QSS 模板的 url() 引用。
    const char* family_key = theme_family_keys[static_cast<int>(family)];
    const char* theme_key  = theme == ThemeType::Light ? "light" : "dark";
    t.checkbox_checked     = QStringLiteral(":/icons/checkbox-checked-%1-%2.svg")
                                 .arg(QLatin1String(family_key),
                                      QLatin1String(theme_key));
    t.checkbox_unchecked   = QStringLiteral(":/icons/checkbox-unchecked-%1-%2.svg")
                                 .arg(QLatin1String(family_key),
                                      QLatin1String(theme_key));
    // QComboBox 下拉箭头:与 checkbox 同法的预着色 SVG 变体(着色取本家族
    // text_secondary,几何为 lucide chevron-down)。QSS 一旦给
    // ::drop-down 上了样式而未声明 ::down-arrow,箭头会被整个吞掉——
    // 该 token 是箭头的唯一绘制来源。
    t.combo_arrow          = QStringLiteral(":/icons/combo-arrow-%1-%2.svg")
                                 .arg(QLatin1String(family_key),
                                      QLatin1String(theme_key));
    return t;
}

} // namespace detail

/**
 * @brief 按家族+主题返回 token 集(与 resources/styles/fluent_*.qss 模板对应)
 */
inline ThemeTokens tokens_for(ThemeFamily family, ThemeType theme)
{
    return detail::make_tokens(family, theme);
}

/**
 * @brief 默认家族(Warm)便捷重载——数值即 warm 家族变体表列(生产默认)
 */
inline ThemeTokens tokens_for(ThemeType theme)
{
    return tokens_for(ThemeFamily::Warm, theme);
}

} // namespace falcon::desktop
