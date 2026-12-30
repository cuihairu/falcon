/**
 * @file visual_spec_policy.cpp
 * @brief UI-UX-006 Qt-free visual spec audit policy implementation
 */

#include "visual_spec_policy.hpp"

#include <algorithm>
#include <cmath>

namespace falcon::desktop::visual_spec_policy {
namespace {

double channel_luminance(int value)
{
    const double c = std::clamp(value, 0, 255) / 255.0;
    return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}

double relative_luminance(const Rgb& rgb)
{
    return 0.2126 * channel_luminance(rgb.r) + 0.7152 * channel_luminance(rgb.g) +
           0.0722 * channel_luminance(rgb.b);
}

} // namespace

int min_interactive_height() { return 32; }
double min_text_contrast() { return 4.5; }
double min_ui_contrast() { return 3.0; }

const TypographySpec& shipped_typography()
{
    static const TypographySpec spec;
    return spec;
}

bool validate_typography(const TypographySpec& spec)
{
    // Spec suggests 14-15 for filenames/body, 12-13 for captions, and 22-24 for headings/statistics;
    // a 20px page title is an intentional compact-window trade-off, so accept 20-24 here.
    return spec.caption >= 12 && spec.caption <= 13 &&
           spec.secondary >= 14 && spec.secondary <= 15 &&
           spec.base >= 14 && spec.base <= 15 &&
           spec.heading >= spec.base && spec.heading <= 22 &&
           spec.title >= 20 && spec.title <= 24 &&
           spec.display >= 22 && spec.display <= 24;
}

const std::vector<int>& audit_scale_percents()
{
    static const std::vector<int> scales{100, 125, 150, 200};
    return scales;
}

double contrast_ratio(const Rgb& foreground, const Rgb& background)
{
    const double a = relative_luminance(foreground);
    const double b = relative_luminance(background);
    const double lighter = std::max(a, b);
    const double darker = std::min(a, b);
    return (lighter + 0.05) / (darker + 0.05);
}

bool audit_contrast(const std::vector<ContrastPair>& pairs,
                    std::vector<std::string>* failures)
{
    bool ok = true;
    for (const auto& pair : pairs) {
        const double ratio = contrast_ratio(pair.foreground, pair.background);
        if (ratio + 1e-9 < pair.min_ratio) {
            ok = false;
            if (failures) failures->push_back(pair.name);
        }
    }
    return ok;
}

} // namespace falcon::desktop::visual_spec_policy
