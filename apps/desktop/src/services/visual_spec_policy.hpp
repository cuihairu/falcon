/**
 * @file visual_spec_policy.hpp
 * @brief UI-UX-006 Qt-free visual spec audit policy (contrast, hit area, typography, scaling)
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

/// Minimum interactive hit area in logical pixels
int min_interactive_height();

/// WCAG AA contrast baselines for text and UI graphics
double min_text_contrast();
double min_ui_contrast();

/// Shipped typography scale (title=20 is an intentional compact-layout trade-off; display=24 for statistics)
const TypographySpec& shipped_typography();
bool validate_typography(const TypographySpec& spec = shipped_typography());

/// Scale percentages covered by the audit
const std::vector<int>& audit_scale_percents();

/// WCAG 2.1 relative-luminance contrast ratio (1.0-21.0)
double contrast_ratio(const Rgb& foreground, const Rgb& background);
bool audit_contrast(const std::vector<ContrastPair>& pairs,
                    std::vector<std::string>* failures = nullptr);

} // namespace falcon::desktop::visual_spec_policy
