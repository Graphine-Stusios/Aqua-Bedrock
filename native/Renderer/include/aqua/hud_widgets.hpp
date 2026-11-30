#pragma once

#include "aqua/clickgui.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace aqua::ui {

// Shared HUD widget chrome. Panels use fills only; radius and padding are the
// same for every widget so the overlays read as one set.
inline constexpr float hud_widget_radius = 8.0f;
inline constexpr float hud_widget_padding_x = 8.0f;
inline constexpr float hud_widget_padding_y = 7.0f;
inline constexpr Color hud_widget_surface{0, 0, 0, 160};
inline constexpr Color hud_text_shadow{0, 0, 0, 190};

class HudWidgetSettings {
public:
    void set_boolean(std::string_view module, std::string_view setting, bool value);
    void set_number(std::string_view module, std::string_view setting, double value);
    void set_text(std::string_view module, std::string_view setting, std::string value);
    void set_color(std::string_view module, std::string_view setting, Color value);

    bool boolean(std::string_view module, std::string_view setting, bool fallback) const noexcept;
    double number(std::string_view module, std::string_view setting, double fallback) const noexcept;
    std::string_view text(std::string_view module, std::string_view setting,
                          std::string_view fallback) const noexcept;
    Color color(std::string_view module, std::string_view setting, Color fallback) const noexcept;

private:
    static std::string key(std::string_view module, std::string_view setting);

    std::unordered_map<std::string, bool> booleans_;
    std::unordered_map<std::string, double> numbers_;
    std::unordered_map<std::string, std::string> texts_;
    std::unordered_map<std::string, Color> colors_;
};

struct HudWidgetTelemetry {
    std::array<bool, 256> keys_down{};
    std::uint32_t left_cps{};
    std::uint32_t right_cps{};
    bool left_mouse_down{};
    bool right_mouse_down{};
    bool now_playing_available{};
    std::string now_playing_title;
    std::string now_playing_artist;
    std::string now_playing_source;
};

struct HudWidgetState {
    HudWidgetSettings settings;
    HudWidgetTelemetry telemetry;
    float screenshot_flash_alpha{};
    float animation_time_seconds{};
};

HudWidgetState make_hud_widget_state(const modules::ModuleRegistry& modules,
                                     const HudWidgetTelemetry& telemetry,
                                     float screenshot_flash_alpha,
                                     float animation_time_seconds = 0.0f);

void draw_hud_widget(Canvas& canvas, HudStudio& studio, const HudElement& element,
                     Viewport viewport, const HudWidgetState& state);
void draw_hud_widgets(Canvas& canvas, HudStudio& studio, Viewport viewport,
                      const HudWidgetState& state);

} // namespace aqua::ui
