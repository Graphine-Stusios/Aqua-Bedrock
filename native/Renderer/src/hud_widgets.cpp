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
    canvas.draw_frost_backdrop(rect, hud_widget_radius * scale, opacity);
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
                                     float screenshot_flash_alpha,
                                     float animation_time_seconds) {
    HudWidgetState state;
    state.telemetry = telemetry;
    state.screenshot_flash_alpha = std::clamp(screenshot_flash_alpha, 0.0f, 1.0f);
    state.animation_time_seconds = animation_time_seconds;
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
        const bool show_space = state.settings.boolean(element.id, "show-space", true);
        const bool show_sprint = state.settings.boolean(element.id, "show-sprint", false);
        constexpr float cap = 34.0f;
        constexpr float gap = 5.0f;
        constexpr float space_h = 28.0f;
        constexpr float aux_h = 26.0f;
        const float grid_w = 3.0f * cap + 2.0f * gap;
        float grid_h = 2.0f * cap + gap;
        if (show_space) grid_h += gap + space_h;
        if (show_sprint) grid_h += gap + aux_h;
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
                                  bool pressed) {
            const Color bg = pressed
                ? with_opacity(widget_color, opacity)
                : with_opacity(Color{255, 255, 255, static_cast<std::uint8_t>(background_enabled ? 28 : 20)}, opacity);
            const Color fg = pressed ? Color{18, 18, 18, 255} : widget_color;
            canvas.fill_rounded_rect({x, y, w, h}, bg, 7.0f * scale);
            const auto style = widget_text_style(12.0f, fg, scale, TextWeight::semibold);
            const auto metrics = canvas.measure_text(label, style);
            draw_shadowed_text(canvas,
                               {x + (w - metrics.width) * 0.5f, y + (h - metrics.height) * 0.5f},
                               label, style, pressed ? opacity * 0.15f : opacity, scale);
        };

        draw_cap(left + s_cap + s_gap, cursor_y, s_cap, s_cap, "W", state.telemetry.keys_down[0x57]);
        cursor_y += s_cap + s_gap;
        draw_cap(left, cursor_y, s_cap, s_cap, "A", state.telemetry.keys_down[0x41]);
        draw_cap(left + s_cap + s_gap, cursor_y, s_cap, s_cap, "S", state.telemetry.keys_down[0x53]);
        draw_cap(left + 2.0f * (s_cap + s_gap), cursor_y, s_cap, s_cap, "D", state.telemetry.keys_down[0x44]);
        cursor_y += s_cap + s_gap;
        if (show_space) {
            draw_cap(left, cursor_y, grid_w * scale, space_h * scale, "SPACE", state.telemetry.keys_down[0x20]);
            cursor_y += space_h * scale + s_gap;
        }
        if (show_sprint) {
            const float half_w = (grid_w * scale - s_gap) * 0.5f;
            draw_cap(left, cursor_y, half_w, aux_h * scale, "CTRL", state.telemetry.keys_down[0x11]);
            draw_cap(left + half_w + s_gap, cursor_y, half_w, aux_h * scale, "SHIFT",
                     state.telemetry.keys_down[0x10]);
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

    if (element.id == "hud.now_playing") {
        const bool show_artist = state.settings.boolean(element.id, "show-artist", true);
        const auto contains_ci = [](std::string_view haystack, std::string_view needle) {
            if (needle.empty() || needle.size() > haystack.size()) return false;
            for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
                bool ok = true;
                for (std::size_t j = 0; j < needle.size(); ++j) {
                    const char a = haystack[i + j] >= 'A' && haystack[i + j] <= 'Z'
                        ? static_cast<char>(haystack[i + j] - 'A' + 'a') : haystack[i + j];
                    const char b = needle[j] >= 'A' && needle[j] <= 'Z'
                        ? static_cast<char>(needle[j] - 'A' + 'a') : needle[j];
                    if (a != b) { ok = false; break; }
                }
                if (ok) return true;
            }
            return false;
        };

        const std::string_view source = state.telemetry.now_playing_source;
        const bool is_spotify = contains_ci(source, "spotify");
        const bool is_youtube = contains_ci(source, "youtube");
        const Color source_color = is_spotify ? Color{30, 215, 96, 255}
                                 : is_youtube ? Color{255, 72, 72, 255}
                                              : widget_color;
        const std::string_view source_label = is_spotify ? "SPOTIFY"
                                            : is_youtube ? "YOUTUBE"
                                                         : "MEDIA";

        constexpr float card_w = 280.0f;
        constexpr float card_h = 72.0f;
        if (!studio.set_content_size(element.id, card_w, card_h,
                                     viewport.width, viewport.height)) {
            return;
        }
        const auto bounds = HudStudio::element_bounds(element, screen);
        const Rect rect{bounds.x, bounds.y, bounds.width, bounds.height};
        if (background_enabled) draw_surface(canvas, rect, background_color, opacity, scale);

        // Animated accent bar at bottom
        const float t = state.animation_time_seconds;
        const float pulse = 0.5f + 0.5f * std::sin(t * 2.2f);
        const Rect accent_bar{rect.x + 10.0f * scale, rect.y + rect.height - 6.0f * scale,
                              (rect.width - 20.0f * scale) * (0.35f + 0.65f * pulse), 2.5f * scale};
        canvas.fill_rounded_rect(accent_bar, with_opacity(source_color, opacity * 0.9f), 2.0f * scale);

        // Source badge
        const Rect badge{rect.x + 10.0f * scale, rect.y + 10.0f * scale, 42.0f * scale, 42.0f * scale};
        canvas.fill_rounded_rect(badge, with_opacity(source_color, opacity * 0.22f), 10.0f * scale);
        canvas.fill_rounded_rect({badge.x, badge.y, badge.width, badge.height},
                                 with_opacity(source_color, opacity * 0.08f), 10.0f * scale);
        const std::string_view badge_text = is_spotify ? "S" : is_youtube ? "Y" : "♪";
        const auto badge_style = widget_text_style(18.0f, source_color, scale, TextWeight::semibold);
        const auto badge_metrics = canvas.measure_text(badge_text, badge_style);
        draw_shadowed_text(canvas,
                           {badge.x + (badge.width - badge_metrics.width) * 0.5f,
                            badge.y + (badge.height - badge_metrics.height) * 0.5f},
                           badge_text, badge_style, opacity, scale);

        const float text_x = badge.x + badge.width + 10.0f * scale;
        const float text_w = rect.x + rect.width - text_x - 12.0f * scale;
        const std::string_view title = state.telemetry.now_playing_available
            ? std::string_view(state.telemetry.now_playing_title) : "Nothing playing";
        const std::string_view artist = (state.telemetry.now_playing_available && show_artist)
            ? std::string_view(state.telemetry.now_playing_artist) : std::string_view{};

        const auto source_style = widget_text_style(9.5f, source_color, scale, TextWeight::semibold);
        draw_shadowed_text(canvas, {text_x, rect.y + 10.0f * scale}, source_label, source_style, opacity, scale);

        const auto title_style = widget_text_style(13.0f, widget_color, scale, TextWeight::semibold);
        TextStyle title_draw = title_style;
        title_draw.max_width = text_w;
        title_draw.wrap = false;
        draw_shadowed_text(canvas, {text_x, rect.y + 24.0f * scale}, title, title_draw, opacity, scale);

        if (!artist.empty()) {
            auto artist_style = widget_text_style(11.0f, Color{210, 210, 210, 255}, scale, TextWeight::regular);
            artist_style.max_width = text_w;
            artist_style.wrap = false;
            draw_shadowed_text(canvas, {text_x, rect.y + 42.0f * scale}, artist, artist_style, opacity, scale);
        }

        // Animated equalizer bars when playing
        if (state.telemetry.now_playing_available) {
            const float bars_x = rect.x + rect.width - 34.0f * scale;
            const float bars_bottom = rect.y + rect.height - 14.0f * scale;
            for (int i = 0; i < 3; ++i) {
                const float phase = t * 4.0f + static_cast<float>(i) * 1.1f;
                const float h = (4.0f + 10.0f * (0.5f + 0.5f * std::sin(phase))) * scale;
                canvas.fill_rounded_rect(
                    {bars_x + static_cast<float>(i) * 7.0f * scale, bars_bottom - h, 4.0f * scale, h},
                    with_opacity(source_color, opacity * 0.85f), 2.0f * scale);
            }
        }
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
