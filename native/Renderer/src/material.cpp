#include "aqua/material.hpp"

#include <algorithm>
#include <cmath>

namespace aqua::ui {
namespace {

Color with_opacity(Color color, float opacity) noexcept {
    color.alpha = static_cast<std::uint8_t>(std::clamp(
        static_cast<float>(color.alpha) * opacity, 0.0f, 255.0f));
    return color;
}

}

void draw_glass_surface(Canvas& canvas, Rect rect, const GlassSurfaceStyle& style) {
    if (!std::isfinite(rect.x) || !std::isfinite(rect.y) ||
        !std::isfinite(rect.width) || !std::isfinite(rect.height) ||
        rect.width <= 0.0f || rect.height <= 0.0f ||
        !std::isfinite(style.radius) || !std::isfinite(style.opacity) ||
        !std::isfinite(style.border_thickness)) {
        return;
    }

    const float opacity = std::clamp(style.opacity, 0.0f, 1.0f);
    if (opacity <= 0.0f) return;

    const float radius = std::clamp(style.radius, 0.0f, std::min(rect.width, rect.height) * 0.5f);
    if (style.frost) canvas.draw_frost_backdrop(rect, radius, opacity);
    canvas.fill_rounded_rect(rect, with_opacity(style.fill, opacity), radius);
    if (style.border_enabled && style.border_thickness > 0.0f) {
        canvas.stroke_rounded_rect(rect, with_opacity(style.border, opacity), radius,
                                   style.border_thickness);
    }
}

} // namespace aqua::ui
