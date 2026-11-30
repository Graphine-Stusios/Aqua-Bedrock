#include "aqua/hud_widgets.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace aqua::ui {
namespace {

Color with_opacity(Color color, float opacity) noexcept {
    color.alpha = static_cast<std::uint8_t>(
        static_cast<float>(color.alpha) * std::clamp(opacity, 0.0f, 1.0f));
    return color;
}

void draw_surface(Canvas& canvas, Rect rect, Color fill, float opacity, float scale) {
    canvas.fill_rounded_rect(rect, with_opacity(fill, opacity), hud_widget_radius * scale);
}

void draw_shadowed_text(Canvas& canvas, Point origin, std::string_view value,
                        const TextStyle& style, float opacity, float scale) {
    TextStyle shadow = style;
    shadow.color = with_opacity(hud_text_shadow, opacity);
    canvas.draw_text({origin.x + scale, origin.y + scale}, value, shadow);

    TextStyle foreground = style;
    foreground.color = with_opacity(style.color, opacity);
    canvas.draw_text(origin, value, foreground);
}

TextStyle widget_text_style(float size, Color color, float scale,
                            TextWeight weight = TextWeight::semibold) {
    return {std::max(size, ui_min_font_size) * scale, color, weight, ui_font_family};
}

} // namespace

std::string HudWidgetSettings::key(std::string_view module, std::string_view setting) {
    std::string result(module);
    result.push_back('/');
    result.append(setting);
    return result;
}

void HudWidgetSettings::set_boolean(std::string_view module, std::string_view setting, bool value) {
    booleans_[key(module, setting)] = value;
}

void HudWidgetSettings::set_number(std::string_view module, std::string_view setting, double value) {
    numbers_[key(module, setting)] = value;
}

void HudWidgetSettings::set_text(std::string_view module, std::string_view setting, std::string value) {
    texts_[key(module, setting)] = std::move(value);
}

void HudWidgetSettings::set_color(std::string_view module, std::string_view setting, Color value) {
    colors_[key(module, setting)] = value;
}

bool HudWidgetSettings::boolean(std::string_view module, std::string_view setting,
                                bool fallback) const noexcept {
    const auto found = booleans_.find(key(module, setting));
    return found == booleans_.end() ? fallback : found->second;
}

double HudWidgetSettings::number(std::string_view module, std::string_view setting,
                                 double fallback) const noexcept {
    const auto found = numbers_.find(key(module, setting));
    return found == numbers_.end() ? fallback : found->second;
}

std::string_view HudWidgetSettings::text(std::string_view module, std::string_view setting,
                                         std::string_view fallback) const noexcept {
    const auto found = texts_.find(key(module, setting));
    return found == texts_.end() ? fallback : std::string_view(found->second);
}

Color HudWidgetSettings::color(std::string_view module, std::string_view setting,
                               Color fallback) const noexcept {
    const auto found = colors_.find(key(module, setting));
    return found == colors_.end() ? fallback : found->second;
}

HudWidgetState make_hud_widget_state(const modules::ModuleRegistry& modules,
                                     const HudWidgetTelemetry& telemetry,
                                     float screenshot_flash_alpha) {
    HudWidgetState state;
    state.telemetry = telemetry;
    state.screenshot_flash_alpha = std::clamp(screenshot_flash_alpha, 0.0f, 1.0f);
    for (const auto& module : modules.modules()) {
        for (const auto& descriptor : module.settings) {
            if (const auto* value = std::get_if<bool>(&descriptor.value)) {
                state.settings.set_boolean(module.id, descriptor.id, *value);
            } else if (const auto* value = std::get_if<double>(&descriptor.value)) {
                state.settings.set_number(module.id, descriptor.id, *value);
            } else if (const auto* value = std::get_if<std::string>(&descriptor.value)) {
                state.settings.set_text(module.id, descriptor.id, *value);
            } else if (const auto* value = std::get_if<modules::ColorValue>(&descriptor.value)) {
                state.settings.set_color(module.id, descriptor.id,
                                         {value->red, value->green, value->blue, value->alpha});
            }
        }
    }
    return state;
}

void draw_hud_widget(Canvas& canvas, HudStudio& studio, const HudElement& element,
                     Viewport viewport, const HudWidgetState& state) {
    if (!element.enabled || !element.visible || viewport.width <= 0.0f || viewport.height <= 0.0f) {
        return;
    }

    const HudBounds screen{0.0f, 0.0f, viewport.width, viewport.height};
    const float scale = std::max(element.scale, 0.25f);
    const float opacity = std::clamp(element.opacity, 0.0f, 1.0f);
    const bool background_enabled = state.settings.boolean(element.id, "background-enabled", true);
    const Color widget_color = state.settings.color(element.id, "color", {255, 255, 255, 255});
    const Color background_color =
        state.settings.color(element.id, "background-color", hud_widget_surface);

    if (element.id == "hud.keystrokes") {
        const bool show_mouse = state.settings.boolean(element.id, "show-mouse", true);
        const bool show_cps = state.settings.boolean(element.id, "show-cps", true);
        const bool show_space = state.settings.boolean(element.id, "show-space", true);
        constexpr float cap = 32.0f;
        constexpr float gap = 4.0f;
        const float grid_w = 3.0f * cap + 2.0f * gap;
        const float mouse_h = cap * 0.9f;
        const float space_h = cap * 0.78f;
        float grid_h = 2.0f * cap + gap;
        if (show_mouse) grid_h += gap + mouse_h;
        if (show_space) grid_h += gap + space_h;
        if (!studio.set_content_size(element.id,
                                      grid_w + 2.0f * hud_widget_padding_x,
                                      grid_h + 2.0f * hud_widget_padding_y,
                                      viewport.width, viewport.height)) {
            return;
        }
        const auto bounds = HudStudio::element_bounds(element, screen);
        const Rect rect{bounds.x, bounds.y, bounds.width, bounds.height};
        if (background_enabled) draw_surface(canvas, rect, background_color, opacity, scale);

        const float s_cap = cap * scale;
        const float s_gap = gap * scale;
        const float left = rect.x + hud_widget_padding_x * scale;
        float cursor_y = rect.y + hud_widget_padding_y * scale;
        const auto draw_cap = [&](float x, float y, float w, float h, std::string_view label,
                                  std::string_view sublabel, bool pressed) {
            const Color cap_background = pressed
                ? Color{255, 255, 255, 255}
                : Color{0, 0, 0, static_cast<std::uint8_t>(background_enabled ? 150 : 110)};
            const Color cap_foreground = pressed ? Color{0, 0, 0, 255} : widget_color;
            draw_surface(canvas, {x, y, w, h}, cap_background, opacity, scale);
            const auto style = widget_text_style(
                std::max(sublabel.empty() ? 11.5f : 10.5f, ui_min_font_size), cap_foreground, scale,
                TextWeight::semibold);
            const auto metrics = canvas.measure_text(label, style);
            if (sublabel.empty()) {
                draw_shadowed_text(canvas,
                                   {x + (w - metrics.width) * 0.5f,
                                    y + (h - metrics.height) * 0.5f},
                                   label, style, opacity, scale);
                return;
            }
            const auto sub_style = widget_text_style(ui_min_font_size, cap_foreground, scale,
                                                     TextWeight::regular);
            const auto sub_metrics = canvas.measure_text(sublabel, sub_style);
            const float total_h = metrics.height + sub_metrics.height;
            const float start_y = y + (h - total_h) * 0.5f;
            draw_shadowed_text(canvas, {x + (w - metrics.width) * 0.5f, start_y},
                               label, style, opacity, scale);
            draw_shadowed_text(canvas, {x + (w - sub_metrics.width) * 0.5f,
                                        start_y + metrics.height},
                               sublabel, sub_style, opacity, scale);
        };

        draw_cap(left + s_cap + s_gap, cursor_y, s_cap, s_cap, "W", {},
                 state.telemetry.keys_down[0x57]);
        cursor_y += s_cap + s_gap;
        draw_cap(left, cursor_y, s_cap, s_cap, "A", {}, state.telemetry.keys_down[0x41]);
        draw_cap(left + s_cap + s_gap, cursor_y, s_cap, s_cap, "S", {},
                 state.telemetry.keys_down[0x53]);
        draw_cap(left + 2.0f * (s_cap + s_gap), cursor_y, s_cap, s_cap, "D", {},
                 state.telemetry.keys_down[0x44]);
        cursor_y += s_cap + s_gap;

        if (show_mouse) {
            const float s_mouse_h = mouse_h * scale;
            const float mouse_w = (grid_w * scale - s_gap) * 0.5f;
            const std::string left_cps = show_cps
                ? std::to_string(state.telemetry.left_cps) + " CPS" : std::string{};
            const std::string right_cps = show_cps
                ? std::to_string(state.telemetry.right_cps) + " CPS" : std::string{};
            draw_cap(left, cursor_y, mouse_w, s_mouse_h, "LMB", left_cps,
                     state.telemetry.left_mouse_down);
            draw_cap(left + mouse_w + s_gap, cursor_y, mouse_w, s_mouse_h, "RMB", right_cps,
                     state.telemetry.right_mouse_down);
            cursor_y += s_mouse_h + s_gap;
        }
        if (show_space) {
            draw_cap(left, cursor_y, grid_w * scale, space_h * scale, "SPACE", {},
                     state.telemetry.keys_down[0x20]);
        }
        return;
    }

    if (element.id == "hud.crosshair") {
        const std::string_view shape = state.settings.text(element.id, "shape", "cross");
        const float size = static_cast<float>(state.settings.number(element.id, "crosshair-size", 12.0));
        const float gap = static_cast<float>(state.settings.number(element.id, "gap", 3.0));
        const float thickness = static_cast<float>(state.settings.number(element.id, "thickness", 2.0));
        const bool outline_enabled = state.settings.boolean(element.id, "outline-enabled", true);
        const Color outline_color = with_opacity(
            state.settings.color(element.id, "outline-color", {0, 0, 0, 200}), opacity);
        const float outline_thickness =
            static_cast<float>(state.settings.number(element.id, "outline-thickness", 1.0));

        const float cx = viewport.width * 0.5f;
        const float cy = viewport.height * 0.5f;
        const float s = size * scale;
        const float g = gap * scale;
        const float t = thickness * scale;
        const float ot = outline_thickness * scale;
        const Color cross_color = with_opacity(widget_color, opacity);

        if (shape == "dot") {
            const float radius = s * 0.5f;
            if (outline_enabled) {
                canvas.fill_rounded_rect(
                    {cx - radius - ot, cy - radius - ot, (radius + ot) * 2.0f, (radius + ot) * 2.0f},
                    outline_color, radius + ot);
            }
            canvas.fill_rounded_rect({cx - radius, cy - radius, radius * 2.0f, radius * 2.0f},
                                     cross_color, radius);
        } else if (shape == "circle") {
            if (outline_enabled) {
                canvas.stroke_rounded_rect(
                    {cx - s - ot * 0.5f, cy - s - ot * 0.5f, (s + ot * 0.5f) * 2.0f,
                     (s + ot * 0.5f) * 2.0f},
                    outline_color, s + ot * 0.5f, t + ot);
            }
            canvas.stroke_rounded_rect({cx - s, cy - s, s * 2.0f, s * 2.0f},
                                       cross_color, s, t);
        } else {
            const auto draw_line = [&](float x1, float y1, float x2, float y2, Color color,
                                       float line_thickness) {
                canvas.line({x1, y1}, {x2, y2}, color, line_thickness);
            };
            if (outline_enabled) {
                const float total = t + ot * 2.0f;
                draw_line(cx - s, cy, cx - g, cy, outline_color, total);
                draw_line(cx + g, cy, cx + s, cy, outline_color, total);
                draw_line(cx, cy - s, cx, cy - g, outline_color, total);
                draw_line(cx, cy + g, cx, cy + s, outline_color, total);
            }
            draw_line(cx - s, cy, cx - g, cy, cross_color, t);
            draw_line(cx + g, cy, cx + s, cy, cross_color, t);
            draw_line(cx, cy - s, cx, cy - g, cross_color, t);
            draw_line(cx, cy + g, cx, cy + s, cross_color, t);
        }
        return;
    }

    if (element.id == "hud.screenshot") {
        if (state.screenshot_flash_alpha <= 0.0f) return;
        const auto bounds = HudStudio::element_bounds(element, screen);
        const auto style = widget_text_style(ui_body_font_size, widget_color, scale);
        draw_shadowed_text(canvas,
                           {bounds.x + hud_widget_padding_x * scale,
                            bounds.y + hud_widget_padding_y * scale},
                           "SCREENSHOT SAVED", style,
                           opacity * state.screenshot_flash_alpha, scale);
        return;
    }

    if (element.id == "hud.custom_label") {
        const std::string_view image_path = state.settings.text(element.id, "image-path", "");
        if (!image_path.empty()) {
            const std::string_view label = state.settings.text(element.id, "text", "");
            constexpr float image_size = 40.0f;
            const auto style = widget_text_style(ui_body_font_size, widget_color, 1.0f);
            const auto metrics = label.empty() ? TextMetrics{} : canvas.measure_text(label, style);
            const float content_w = image_size + (label.empty() ? 0.0f : 8.0f + metrics.width);
            const float content_h = std::max(image_size, metrics.height);
            if (!studio.set_content_size(element.id, content_w + 2.0f * element.padding_x,
                                          content_h + 2.0f * element.padding_y,
                                          viewport.width, viewport.height)) {
                return;
            }
            const auto bounds = HudStudio::element_bounds(element, screen);
            const Rect rect{bounds.x, bounds.y, bounds.width, bounds.height};
            if (background_enabled) draw_surface(canvas, rect, background_color, opacity, scale);
            const float pad_x = element.padding_x * scale;
            const float pad_y = element.padding_y * scale;
            const float drawn_image = image_size * scale;
            canvas.draw_image_file(
                std::filesystem::path(image_path),
                {rect.x + pad_x, rect.y + (rect.height - drawn_image) * 0.5f,
                 drawn_image, drawn_image},
                ImageFit::contain, opacity);
            if (!label.empty()) {
                const auto drawn_style = widget_text_style(ui_body_font_size, widget_color, scale);
                draw_shadowed_text(canvas,
                                   {rect.x + pad_x + drawn_image + 8.0f * scale,
                                    rect.y + (rect.height - metrics.height * scale) * 0.5f},
                                   label, drawn_style, opacity, scale);
            }
            return;
        }
    }

    if (element.preview_text.empty()) return;
    TextStyle style{widget_text_style(ui_body_font_size, widget_color, 1.0f)};
    style.max_width = std::max(1.0f, viewport.width / scale - 2.0f * element.padding_x);
    style.max_height = std::max(1.0f, viewport.height / scale - 2.0f * element.padding_y);
    style.wrap = true;
    const auto metrics = canvas.measure_text(element.preview_text, style);
    if (metrics.width <= 0.0f || metrics.height <= 0.0f) return;
    if (!studio.set_content_size(element.id, metrics.width + 2.0f * element.padding_x,
                                  metrics.height + 2.0f * element.padding_y,
                                  viewport.width, viewport.height)) {
        return;
    }
    const auto bounds = HudStudio::element_bounds(element, screen);
    const Rect rect{bounds.x, bounds.y, bounds.width, bounds.height};
    if (background_enabled) draw_surface(canvas, rect, background_color, opacity, scale);
    canvas.push_clip(rect);
    const auto drawn_style = widget_text_style(ui_body_font_size, widget_color, scale);
    draw_shadowed_text(canvas,
                       {rect.x + element.padding_x * scale, rect.y + element.padding_y * scale},
                       element.preview_text, drawn_style, opacity, scale);
    canvas.pop_clip();
}

void draw_hud_widgets(Canvas& canvas, HudStudio& studio, Viewport viewport,
                      const HudWidgetState& state) {
    for (const auto& element : studio.elements()) {
        draw_hud_widget(canvas, studio, element, viewport, state);
    }
}

} // namespace aqua::ui
