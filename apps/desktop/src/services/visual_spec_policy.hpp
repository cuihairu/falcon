/**
 * @file visual_spec_policy.hpp
 * @brief UI-UX-006 Qt-free 视觉规范审计策略（对比度、点击区、排版、缩放）
 */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace falcon::desktop::visual_spec_policy {

struct Rgb {
    int r = 0;
    int g = 0;
    int b = 0;
};

struct TypographySpec {
    int base = 15;
    int secondary = 14;
    int caption = 12;
    int heading = 16;
    int title = 20;
    int display = 24;
};

struct ContrastPair {
    std::string name;
    Rgb foreground;
    Rgb background;
    double min_ratio = 4.5;
};

/// 交互控件最小点击区（逻辑像素）
int min_interactive_height();

/// 正文 WCAG AA 对比度基线与图形元素基线
double min_text_contrast();
double min_ui_contrast();

/// 交付排版刻度（title=20 为紧凑布局的有意取舍，统计数字 display=24）
const TypographySpec& shipped_typography();
bool validate_typography(const TypographySpec& spec = shipped_typography());

/// 需要审计的缩放档位（%）
const std::vector<int>& audit_scale_percents();

/// WCAG 2.1 相对亮度对比度（1.0–21.0）
double contrast_ratio(const Rgb& foreground, const Rgb& background);
bool audit_contrast(const std::vector<ContrastPair>& pairs,
                    std::vector<std::string>* failures = nullptr);

} // namespace falcon::desktop::visual_spec_policy
