#pragma once

#include "aqua/clickgui.hpp"

namespace aqua::ui {

struct GlassSurfaceStyle {
    Color fill{};
    Color border{};
    float radius{12.0f};
    float border_thickness{1.0f};
    float opacity{1.0f};
    bool border_enabled{true};
    bool frost{};
};

void draw_glass_surface(Canvas& canvas, Rect rect, const GlassSurfaceStyle& style);

} // namespace aqua::ui
