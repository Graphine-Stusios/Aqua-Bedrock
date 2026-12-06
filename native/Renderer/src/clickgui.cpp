#include "aqua/clickgui.hpp"
#include "aqua/material.hpp"

#include <Windows.h>
#include <Shellapi.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cctype>
#include <iterator>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>

namespace aqua::ui {
namespace {

constexpr float base_panel_width = 1100.0f;
constexpr float base_panel_height = 680.0f;
constexpr float ui_radius = 6.0f;
constexpr float setting_row_height = 62.0f;
constexpr float hud_anchor_control_y = 242.0f;
constexpr float hud_lock_control_y = 280.0f;
constexpr float hud_element_heading_y = 316.0f;
constexpr float hud_element_list_y = 338.0f;
constexpr float hud_element_list_bottom_padding = 350.0f;
constexpr float module_grid_bottom_padding = 16.0f;

bool contains(const Rect& rect, float x, float y) noexcept {
    return x >= rect.x && y >= rect.y && x <= rect.x + rect.width && y <= rect.y + rect.height;
}

bool same_color(Color left, Color right) noexcept {
    return left.red == right.red && left.green == right.green &&
           left.blue == right.blue && left.alpha == right.alpha;
}

Color contrast_ink(Color background, float opacity) noexcept {
    const unsigned luminance =
        (static_cast<unsigned>(background.red) * 299U +
         static_cast<unsigned>(background.green) * 587U +
         static_cast<unsigned>(background.blue) * 114U) / 1000U;
    Color result = luminance >= 140U ? Color{0, 0, 0, 255} : Color{255, 255, 255, 255};
    result.alpha = static_cast<std::uint8_t>(
        std::clamp(opacity * 255.0f, 0.0f, 255.0f));
    return result;
}

Color interpolate(Color from, Color to, float amount) noexcept {
    const float t = std::clamp(amount, 0.0f, 1.0f);
    const auto channel = [t](std::uint8_t start, std::uint8_t end) {
        return static_cast<std::uint8_t>(
            std::clamp(static_cast<float>(start) +
                       (static_cast<float>(end) - static_cast<float>(start)) * t,
                       0.0f, 255.0f));
    };
    return {channel(from.red, to.red), channel(from.green, to.green),
            channel(from.blue, to.blue), channel(from.alpha, to.alpha)};
}

Rect scaled_rect(float x, float y, float width, float height, float scale) noexcept {
    return {x * scale, y * scale, width * scale, height * scale};
}

Rect setting_control(const Rect& row, float scale, float width, float height = 32.0f) noexcept {
    return {row.x + row.width - (width + 20.0f) * scale,
            row.y + (row.height - height * scale) * 0.5f,
            width * scale,
            height * scale};
}

struct HudPreviewLayout {
    HudBounds bounds;
    float scale{};
};

HudPreviewLayout make_hud_preview_layout(Rect preview, float scale, Viewport viewport) noexcept {
    const HudBounds available{
        preview.x + 8.0f * scale,
        preview.y + 34.0f * scale,
        std::max(0.0f, preview.width - 16.0f * scale),
        std::max(0.0f, preview.height - 42.0f * scale)
    };
    if (available.width <= 0.0f || available.height <= 0.0f ||
        !std::isfinite(viewport.width) || !std::isfinite(viewport.height) ||
        viewport.width <= 0.0f || viewport.height <= 0.0f) return {};
    const float preview_scale = std::min(available.width / viewport.width,
                                         available.height / viewport.height);
    const float width = viewport.width * preview_scale;
    const float height = viewport.height * preview_scale;
    return {{available.x + (available.width - width) * 0.5f,
             available.y + (available.height - height) * 0.5f, width, height},
            preview_scale};
}

struct ModuleGridLayout {
    Rect bounds;
    float card_width{};
    float card_height{};
    float horizontal_gap{};
    float vertical_gap{};
    std::size_t columns{2};

    Rect card(std::size_t index, float scroll_offset) const noexcept {
        const auto row = index / columns;
        const auto column = index % columns;
        return {bounds.x + static_cast<float>(column) * (card_width + horizontal_gap),
                bounds.y + static_cast<float>(row) * (card_height + vertical_gap) - scroll_offset,
                card_width, card_height};
    }

    float content_height(std::size_t item_count) const noexcept {
        if (item_count == 0) return 0.0f;
        const auto rows = (item_count + columns - 1) / columns;
        return static_cast<float>(rows) * card_height +
               static_cast<float>(rows - 1) * vertical_gap +
               module_grid_bottom_padding * (card_height / 76.0f);
    }
};

ModuleGridLayout make_module_grid(Rect bounds, float scale) noexcept {
    const std::size_t columns = bounds.width >= 640.0f * scale ? 3U : 2U;
    const float horizontal_gap = 12.0f * scale;
    return {bounds, std::max(0.0f, (bounds.width - horizontal_gap) / static_cast<float>(columns)),
            76.0f * scale, horizontal_gap, 12.0f * scale, columns};
}

struct SettingsLayout {
    Rect appearance_tab;
    Rect interface_tab;
    Rect reset_theme;
    Rect background_opacity_track;
    Rect corner_radius_track;
    Rect border_toggle;
    Rect border_thickness_track;
    Rect animation_toggle;
    Rect scale_down;
    Rect scale_up;
    Rect keybind_button;
    Rect vsync_button;
    Rect frame_limit_button;
    Rect favorites_first_button;
    Rect emote_keybind_button;
    Rect emote_mode_button;
};

SettingsLayout make_settings_layout(Rect area, float scale) noexcept {
    const float row_y = area.y + 72.0f * scale;
    const float row_stride = 48.0f * scale;
    const float right = area.x + area.width - 16.0f * scale;

    SettingsLayout result;
    result.appearance_tab = {area.x, area.y, 136.0f * scale, 34.0f * scale};
    result.interface_tab = {area.x + 144.0f * scale, area.y, 136.0f * scale, 34.0f * scale};
    result.reset_theme = {area.x + area.width - 132.0f * scale, area.y,
                          132.0f * scale, 34.0f * scale};
    const float slider_right = right - 84.0f * scale;
    result.background_opacity_track = {slider_right - 180.0f * scale,
                                       row_y + 18.0f * scale,
                                       180.0f * scale, 6.0f * scale};
    result.corner_radius_track = {slider_right - 180.0f * scale,
                                  row_y + row_stride + 18.0f * scale,
                                  180.0f * scale, 6.0f * scale};
    result.border_toggle = {right - 350.0f * scale, row_y + row_stride * 2.0f + 5.0f * scale,
                            96.0f * scale, 32.0f * scale};
    result.border_thickness_track = {slider_right - 100.0f * scale,
                                     row_y + row_stride * 2.0f + 18.0f * scale,
                                     100.0f * scale, 6.0f * scale};

    result.animation_toggle = {right - 160.0f * scale, row_y + 4.0f * scale,
                               160.0f * scale, 34.0f * scale};
    result.scale_down = {right - 160.0f * scale, row_y + row_stride + 4.0f * scale,
                         48.0f * scale, 34.0f * scale};
    result.scale_up = {right - 104.0f * scale, row_y + row_stride + 4.0f * scale,
                       48.0f * scale, 34.0f * scale};
    result.keybind_button = {right - 160.0f * scale, row_y + row_stride * 2.0f + 4.0f * scale,
                             160.0f * scale, 34.0f * scale};
    result.vsync_button = {right - 160.0f * scale, row_y + row_stride * 3.0f + 4.0f * scale,
                           74.0f * scale, 34.0f * scale};
    result.frame_limit_button = {right - 78.0f * scale,
                                 row_y + row_stride * 3.0f + 4.0f * scale,
                                 78.0f * scale, 34.0f * scale};
    result.favorites_first_button = {right - 300.0f * scale,
                                     row_y + row_stride * 4.0f + 4.0f * scale,
                                     110.0f * scale, 34.0f * scale};
    result.emote_keybind_button = {right - 182.0f * scale,
                                   row_y + row_stride * 4.0f + 4.0f * scale,
                                   88.0f * scale, 34.0f * scale};
    result.emote_mode_button = {right - 84.0f * scale,
                                row_y + row_stride * 4.0f + 4.0f * scale,
                                84.0f * scale, 34.0f * scale};
    return result;
}

std::optional<ResourceId> module_icon(const modules::ModuleDescriptor& module) noexcept {
    if (module.id == "hud.fps") return ResourceId::module_fps;
    if (module.id == "hud.cpu") return ResourceId::module_cpu;
    if (module.id == "hud.memory") return ResourceId::module_memory;
    if (module.id == "hud.session_timer") return ResourceId::module_timer;
    if (module.id == "hud.keystrokes") return ResourceId::module_keyboard;
    if (module.id == "hud.clock") return ResourceId::module_clock;
    if (module.id == "hud.stopwatch") return ResourceId::module_stopwatch;
    if (module.id == "hud.countdown") return ResourceId::module_hourglass;
    if (module.id == "hud.now_playing") return ResourceId::module_music;
    if (module.id == "hud.notes") return ResourceId::module_notes;
    if (module.id == "hud.custom_label") return ResourceId::module_tag;
    if (module.id == "hud.key_history") return ResourceId::module_history;
    if (module.id == "hud.crosshair") return ResourceId::module_crosshair;
    if (module.id == "hud.screenshot") return ResourceId::module_camera;
    return std::nullopt;
}

ResourceId category_icon(std::string_view category) noexcept {
    if (category == "Utility") return ResourceId::cat_utility;
    if (category == "Info") return ResourceId::cat_info;
    if (category == "Input") return ResourceId::cat_input;
    if (category == "Interface") return ResourceId::cat_interface;
    return ResourceId::module_category;
}

std::string_view anchor_label(HudAnchor anchor) noexcept {
    switch (anchor) {
    case HudAnchor::top_left: return "Top left";
    case HudAnchor::top_center: return "Top center";
    case HudAnchor::top_right: return "Top right";
    case HudAnchor::center_left: return "Center left";
    case HudAnchor::center: return "Center";
    case HudAnchor::center_right: return "Center right";
    case HudAnchor::bottom_left: return "Bottom left";
    case HudAnchor::bottom_center: return "Bottom center";
    case HudAnchor::bottom_right: return "Bottom right";
    }
    return "Top left";
}

enum class ModuleContextAction {
    toggle,
    open_settings,
    favorite,
    toggle_visibility
};

struct ModuleContextItem {
    std::string_view label;
    ModuleContextAction action{};
};

std::size_t module_context_items(const modules::ModuleDescriptor& module,
                                 std::array<ModuleContextItem, 4>& items) noexcept {
    std::size_t count = 0;
    if (module.availability == modules::ModuleAvailability::available) {
        items[count++] = {module.enabled ? "Disable module" : "Enable module",
                          ModuleContextAction::toggle};
    }
    items[count++] = {"Open settings", ModuleContextAction::open_settings};
    items[count++] = {module.favorite ? "Remove favorite" : "Add to favorites",
                      ModuleContextAction::favorite};
    if (module.availability == modules::ModuleAvailability::available) {
        items[count++] = {module.visible ? "Hide HUD element" : "Show HUD element",
                          ModuleContextAction::toggle_visibility};
    }
    return count;
}

Rect context_menu_bounds(float x, float y, float viewport_width, float viewport_height,
                         std::size_t item_count, float scale) noexcept {
    const float width = 218.0f * scale;
    const float row_height = 38.0f * scale;
    const float height = static_cast<float>(item_count) * row_height + 12.0f * scale;
    return {std::clamp(x, 8.0f * scale, std::max(8.0f * scale, viewport_width - width - 8.0f * scale)),
            std::clamp(y, 8.0f * scale, std::max(8.0f * scale, viewport_height - height - 8.0f * scale)),
            width, height};
}

template <typename Number>
std::string_view number_text(Number value, std::array<char, 48>& buffer, int precision = 2) noexcept {
    if constexpr (std::is_floating_point_v<Number>) {
        const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                          std::chars_format::fixed, precision);
        if (result.ec == std::errc{}) return {buffer.data(), static_cast<std::size_t>(result.ptr - buffer.data())};
    } else {
        const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
        if (result.ec == std::errc{}) return {buffer.data(), static_cast<std::size_t>(result.ptr - buffer.data())};
    }
    return {};
}

std::string_view key_code_name(std::uint32_t key_code, std::array<char, 48>& buffer) noexcept {
    if (key_code == 0) return "Unbound";
    switch (key_code) {
    case 0x08: return "Backspace";
    case 0x09: return "Tab";
    case 0x0D: return "Enter";
    case 0x10: return "Shift";
    case 0x11: return "Ctrl";
    case 0x12: return "Alt";
    case 0x13: return "Pause";
    case 0x14: return "CapsLock";
    case 0x1B: return "Esc";
    case 0x20: return "Space";
    case 0x21: return "PageUp";
    case 0x22: return "PageDown";
    case 0x23: return "End";
    case 0x24: return "Home";
    case 0x25: return "Left";
    case 0x26: return "Up";
    case 0x27: return "Right";
    case 0x28: return "Down";
    case 0x2D: return "Insert";
    case 0x2E: return "Delete";
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34:
    case 0x35: case 0x36: case 0x37: case 0x38: case 0x39:
    case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46:
    case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C:
    case 0x4D: case 0x4E: case 0x4F: case 0x50: case 0x51: case 0x52:
    case 0x53: case 0x54: case 0x55: case 0x56: case 0x57: case 0x58:
    case 0x59: case 0x5A:
        buffer[0] = static_cast<char>(key_code);
        buffer[1] = '\0';
        return {buffer.data(), 1};
    case 0x60: case 0x61: case 0x62: case 0x63: case 0x64:
    case 0x65: case 0x66: case 0x67: case 0x68: case 0x69:
        buffer[0] = 'N'; buffer[1] = 'u'; buffer[2] = 'm';
        buffer[3] = static_cast<char>('0' + (key_code - 0x60)); buffer[4] = '\0';
        return {buffer.data(), 4};
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75:
    case 0x76: case 0x77: case 0x78: case 0x79: case 0x7A: case 0x7B: {
        const auto n = key_code - 0x6F;
        buffer[0] = 'F';
        if (n >= 10) {
            buffer[1] = static_cast<char>('0' + n / 10);
            buffer[2] = static_cast<char>('0' + n % 10);
            buffer[3] = '\0';
            return {buffer.data(), 3};
        }
        buffer[1] = static_cast<char>('0' + n);
        buffer[2] = '\0';
        return {buffer.data(), 2};
    }
    case 0x90: return "NumLock";
    case 0xA0: return "LShift";
    case 0xA1: return "RShift";
    case 0xA2: return "LCtrl";
    case 0xA3: return "RCtrl";
    case 0xA4: return "LAlt";
    case 0xA5: return "RAlt";
    case 0xBA: return ";";
    case 0xBB: return "=";
    case 0xBC: return ",";
    case 0xBD: return "-";
    case 0xBE: return ".";
    case 0xBF: return "/";
    case 0xC0: return "`";
    case 0xDB: return "[";
    case 0xDC: return "\\";
    case 0xDD: return "]";
    case 0xDE: return "'";
    default: return number_text(key_code, buffer, 0);
    }
}

std::string format_keybind(const modules::KeybindValue& keybind) {
    if (keybind.key_code == 0) return "Unbound";
    std::string result;
    if (keybind.control) result += "Ctrl+";
    if (keybind.alt) result += "Alt+";
    if (keybind.shift) result += "Shift+";
    std::array<char, 48> buffer{};
    result += key_code_name(keybind.key_code, buffer);
    return result;
}

Color from_color_value(const modules::ColorValue& value) noexcept {
    return {value.red, value.green, value.blue, value.alpha};
}

// Raises small labels without changing any layout, input, or settings code.
// The same adjustment is used for measuring so wrapped text gets enough room.
class ReadableTextCanvas final : public Canvas {
public:
    ReadableTextCanvas(Canvas& target, float scale) noexcept
        : target_(target), minimum_(ui_min_font_size * scale) {}

    void fill_rounded_rect(Rect rect, Color color, float radius) override {
        target_.fill_rounded_rect(rect, color, radius);
    }
    void stroke_rounded_rect(Rect rect, Color color, float radius, float thickness) override {
        target_.stroke_rounded_rect(rect, color, radius, thickness);
    }
    void line(Point from, Point to, Color color, float thickness) override {
        target_.line(from, to, color, thickness);
    }
    void draw_text(Point origin, std::string_view value, const TextStyle& style) override {
        TextStyle readable = style;
        readable.size = std::max(style.size, minimum_);
        target_.draw_text(origin, value, readable);
    }
    TextMetrics measure_text(std::string_view value, const TextStyle& style) override {
        TextStyle readable = style;
        readable.size = std::max(style.size, minimum_);
        return target_.measure_text(value, readable);
    }
    bool draw_image(ResourceId id, Rect destination, ImageFit fit, float opacity) override {
        return target_.draw_image(id, destination, fit, opacity);
    }
    bool draw_image_file(const std::filesystem::path& path, Rect destination,
                         ImageFit fit, float opacity) override {
        return target_.draw_image_file(path, destination, fit, opacity);
    }
    bool draw_icon(ResourceId id, Rect destination, Color tint) override {
        return target_.draw_icon(id, destination, tint);
    }
    void draw_frost_backdrop(Rect rect, float radius, float opacity) override {
        target_.draw_frost_backdrop(rect, radius, opacity);
    }
    void push_clip(Rect rect) override { target_.push_clip(rect); }
    void pop_clip() override { target_.pop_clip(); }

private:
    Canvas& target_;
    float minimum_;
};

} // namespace

struct ClickGui::Layout {
    float scale{};
    float viewport_width{};
    float viewport_height{};
    Rect panel;
    Rect header;
    Rect modules_tab;
    Rect hud_tab;
    Rect profiles_tab;
    Rect settings_tab;
    Rect close_button;
    Rect search;
    Rect category_list;
    Rect module_list;
    Rect module_settings_pane;
    Rect settings_list;
    Rect profile_save_button;
    Rect profile_reset_button;
    Rect profile_list;
    Rect hud_canvas;
    Rect hud_sidebar;
};

ClickGui::ClickGui(Theme theme) : theme_(theme) {
    set_theme(theme_);
}

void ClickGui::set_theme(Theme theme) noexcept {
    if (!std::isfinite(theme.grain_opacity)) theme.grain_opacity = Theme{}.grain_opacity;
    if (!std::isfinite(theme.background_opacity)) theme.background_opacity = Theme{}.background_opacity;
    if (!std::isfinite(theme.corner_radius)) theme.corner_radius = Theme{}.corner_radius;
    if (!std::isfinite(theme.border_thickness)) theme.border_thickness = Theme{}.border_thickness;
    theme.grain_opacity = std::clamp(theme.grain_opacity, 0.0f, 0.1f);
    theme.background_opacity = std::clamp(theme.background_opacity, 0.55f, 1.0f);
    theme.corner_radius = std::clamp(theme.corner_radius, 4.0f, 24.0f);
    theme.border_thickness = std::clamp(theme.border_thickness, 0.5f, 2.5f);
    theme_ = theme;
}

bool ClickGui::take_profile_command(ProfileCommand& command, std::string& name) {
    if (pending_profile_command_ == ProfileCommand::none) return false;
    command = std::exchange(pending_profile_command_, ProfileCommand::none);
    name = std::move(pending_profile_name_);
    pending_profile_name_.clear();
    return true;
}

void ClickGui::set_ui_scale(float scale) noexcept {
    if (std::isfinite(scale)) ui_scale_ = std::clamp(scale, 0.65f, 1.35f);
}

void ClickGui::set_screen(Screen screen) noexcept {
    screen_ = screen;
    selected_module_id_.clear();
    drawer_module_id_.clear();
    drawer_progress_ = 0.0f;
    context_menu_open_ = false;
    context_module_id_.clear();
    hud_studio_.end_pointer_action();
}

bool ClickGui::set_frame_limit(std::uint32_t frames_per_second) noexcept {
    if (frames_per_second != 0 && (frames_per_second < 15 || frames_per_second > 1000)) return false;
    frame_limit_ = frames_per_second;
    return true;
}

void ClickGui::set_gui_toggle_key(std::uint32_t key_code) noexcept {
    if (key_code <= 0xFFFFU) gui_toggle_key_ = key_code;
}

void ClickGui::set_emote_wheel_key(std::uint32_t key_code) noexcept {
    if (key_code > 0 && key_code <= 0xFFFFU) emote_wheel_key_ = key_code;
}

bool ClickGui::set_grain_opacity(float opacity) noexcept {
    if (!std::isfinite(opacity)) return false;
    theme_.grain_opacity = std::clamp(opacity, 0.0f, 0.1f);
    return true;
}

bool ClickGui::set_background_opacity(float opacity) noexcept {
    if (!std::isfinite(opacity)) return false;
    theme_.background_opacity = std::clamp(opacity, 0.55f, 1.0f);
    return true;
}

bool ClickGui::set_corner_radius(float radius) noexcept {
    if (!std::isfinite(radius)) return false;
    theme_.corner_radius = std::clamp(radius, 4.0f, 24.0f);
    return true;
}

bool ClickGui::set_border_thickness(float thickness) noexcept {
    if (!std::isfinite(thickness)) return false;
    theme_.border_thickness = std::clamp(thickness, 0.5f, 2.5f);
    return true;
}

void ClickGui::reset_theme() noexcept {
    const auto texture = theme_.grain_texture;
    theme_ = Theme{};
    theme_.grain_texture = texture;
}

void ClickGui::open() noexcept {
    target_visible_ = true;
}

void ClickGui::close() noexcept {
    target_visible_ = false;
    search_focused_ = false;
    dragging_slider_ = false;
    editing_number_ = false;
    editing_text_ = false;
    capturing_gui_keybind_ = false;
    capturing_emote_keybind_ = false;
    captured_module_keybind_id_.clear();
    captured_keybind_id_.clear();
    context_menu_open_ = false;
    context_module_id_.clear();
    dragging_global_slider_ = GlobalSlider::none;
    pointer_capture_active_ = false;
    hud_studio_.end_pointer_action();
}

ClickGui::Layout ClickGui::make_layout(Viewport viewport) const noexcept {
    if (!std::isfinite(viewport.width) || !std::isfinite(viewport.height) ||
        viewport.width <= 0.0f || viewport.height <= 0.0f) return {};
    const float available_width = std::max(1.0f, viewport.width - 32.0f);
    const float available_height = std::max(1.0f, viewport.height - 32.0f);
    const float requested_scale = std::isfinite(viewport.user_scale)
        ? std::clamp(viewport.user_scale * ui_scale_, 0.65f, 1.35f) : ui_scale_;
    const float design_height = screen_ == Screen::settings ? 500.0f : base_panel_height;
    const float scale = std::max(0.35f, std::min({requested_scale, available_width / base_panel_width,
                                                 available_height / design_height}));
    const float width = base_panel_width * scale;
    const float height = design_height * scale;
    const Rect panel{(viewport.width - width) * 0.5f, (viewport.height - height) * 0.5f, width, height};
    const Rect header{panel.x, panel.y, panel.width, 72.0f * scale};
    const float body_top = panel.y + 88.0f * scale;
    const float body_height = panel.height - 112.0f * scale;
    const float columns_top = body_top + 56.0f * scale;
    const float columns_height = panel.y + panel.height - 24.0f * scale - columns_top;
    const float cat_w = 172.0f * scale;
    const float gap = 16.0f * scale;
    const float list_x = panel.x + 24.0f * scale + cat_w + gap;
    const float list_right = panel.x + panel.width - 24.0f * scale;
    const float available_list_width = std::max(0.0f, list_right - list_x);
    const float drawer_progress = std::clamp(drawer_progress_, 0.0f, 1.0f);
    const float drawer_width = std::min(340.0f * scale, available_list_width * 0.48f) *
        drawer_progress;
    const float drawer_gap = gap * drawer_progress;
    const float list_width = std::max(0.0f, available_list_width - drawer_width - drawer_gap);
    return {
        scale,
        viewport.width,
        viewport.height,
        panel,
        header,
        {panel.x + 132.0f * scale, panel.y + 17.0f * scale, 100.0f * scale, 38.0f * scale},
        {panel.x + 236.0f * scale, panel.y + 17.0f * scale, 116.0f * scale, 38.0f * scale},
        {panel.x + 356.0f * scale, panel.y + 17.0f * scale, 104.0f * scale, 38.0f * scale},
        {panel.x + 464.0f * scale, panel.y + 17.0f * scale, 100.0f * scale, 38.0f * scale},
        {panel.x + panel.width - 54.0f * scale, panel.y + 19.0f * scale, 34.0f * scale, 34.0f * scale},
        {panel.x + 582.0f * scale, panel.y + 19.0f * scale,
         std::max(0.0f, panel.width - 660.0f * scale), 34.0f * scale},
        {panel.x + 24.0f * scale, columns_top, cat_w, columns_height},
        {list_x, columns_top, list_width, columns_height},
        !drawer_module_id_.empty()
            ? Rect{list_x + list_width + drawer_gap, columns_top, drawer_width, columns_height}
            : Rect{},
        {panel.x + 24.0f * scale, body_top, panel.width - 48.0f * scale, body_height},
        {panel.x + 24.0f * scale, body_top + 72.0f * scale, 164.0f * scale, 38.0f * scale},
        {panel.x + 200.0f * scale, body_top + 72.0f * scale, 144.0f * scale, 38.0f * scale},
        {panel.x + 24.0f * scale, body_top + 132.0f * scale,
         panel.width - 48.0f * scale, std::max(0.0f, body_height - 132.0f * scale)},
        {panel.x + 24.0f * scale, body_top, panel.width - 324.0f * scale, body_height},
        {panel.x + panel.width - 284.0f * scale, body_top, 260.0f * scale, body_height}
    };
}

bool ClickGui::handle_event(const input::Event& event, modules::ModuleRegistry& registry, Viewport viewport) {
    if (!target_visible_) return false;
    if (!std::isfinite(viewport.width) || !std::isfinite(viewport.height) ||
        viewport.width <= 0.0f || viewport.height <= 0.0f) return true;
    if ((event.type == input::EventType::pointer_move || event.type == input::EventType::pointer_down) &&
        (!std::isfinite(event.x) || !std::isfinite(event.y))) return true;
    pointer_x_ = event.x;
    pointer_y_ = event.y;
    const auto layout = make_layout(viewport);

    if (event.type == input::EventType::pointer_down) {
        if (!contains(layout.panel, event.x, event.y)) return false;
        pointer_capture_active_ = true;
    }
    if (event.type == input::EventType::pointer_up) {
        if (!pointer_capture_active_ && !contains(layout.panel, event.x, event.y)) return false;
        pointer_capture_active_ = false;
    }
    if (event.type == input::EventType::scroll && !contains(layout.panel, event.x, event.y))
        return false;

    if (event.type == input::EventType::pointer_move) {
        handle_pointer_move(event, registry, layout);
        return true;
    }
    if (event.type == input::EventType::pointer_up) {
        if ((dragging_slider_ || dragging_global_slider_ != GlobalSlider::none ||
             dragging_hud_ || resizing_hud_) &&
            std::isfinite(event.x) && std::isfinite(event.y))
            handle_pointer_move(event, registry, layout);
        dragging_slider_ = false;
        dragging_global_slider_ = GlobalSlider::none;
        dragging_hud_ = false;
        resizing_hud_ = false;
        hud_studio_.end_pointer_action();
        return true;
    }
    if (event.type == input::EventType::scroll && target_visible_) {
        if (!std::isfinite(event.scroll_delta)) return true;
        if (screen_ == Screen::modules && contains(layout.module_list, event.x, event.y)) {
            std::size_t count = 0;
            for (const auto& module : registry.modules()) {
                if (matches_filter(module)) ++count;
            }
            const auto list = make_module_grid(layout.module_list, layout.scale);
            const float content_height = list.content_height(count);
            scroll_offset_ = std::clamp(scroll_offset_ - event.scroll_delta * 32.0f * layout.scale, 0.0f,
                                        std::max(0.0f, content_height - layout.module_list.height));
        } else if ((screen_ == Screen::modules && contains(layout.module_settings_pane, event.x, event.y)) ||
                   screen_ == Screen::module_settings) {
            const Rect area = screen_ == Screen::modules ? layout.module_settings_pane : layout.settings_list;
            const Rect content{area.x, area.y + 84.0f * layout.scale,
                               area.width,
                               std::max(0.0f, area.height - 84.0f * layout.scale)};
            const auto* module = registry.find_module(selected_module_id_);
            if (module != nullptr && contains(content, event.x, event.y)) {
                float content_height = 0.0f;
                for (const auto& setting : module->settings) {
                    content_height += setting_row_height * layout.scale;
                    if (expanded_dropdown_id_ == setting.id &&
                        setting.kind == modules::SettingKind::dropdown) {
                        content_height += 28.0f * layout.scale * static_cast<float>(
                            std::get<modules::DropdownOptions>(setting.constraints).values.size());
                    }
                    if (open_color_picker_id_ == setting.id &&
                        setting.kind == modules::SettingKind::color) {
                        content_height += 25.0f * layout.scale;
                    }
                }
                module_settings_scroll_ = std::clamp(
                    module_settings_scroll_ - event.scroll_delta * 32.0f * layout.scale, 0.0f,
                    std::max(0.0f, content_height - content.height));
            }
        } else if (screen_ == Screen::hud_editor && contains(layout.hud_canvas, event.x, event.y) &&
                   !hud_studio_.selected_id().empty()) {
            if (hud_studio_.adjust_scale(hud_studio_.selected_id(), event.scroll_delta * 0.05f)) {
                for (const auto& element : hud_studio_.elements()) {
                    if (element.id == hud_studio_.selected_id() &&
                        registry.find_setting(element.id, "scale") != nullptr) {
                        registry.set_value(element.id, "scale", static_cast<double>(element.scale));
                        break;
                    }
                }
            }
        } else if (screen_ == Screen::hud_editor && contains(layout.hud_sidebar, event.x, event.y)) {
            const float list_top = layout.hud_sidebar.y + hud_element_list_y * layout.scale;
            const float list_height = std::max(
                0.0f, layout.hud_sidebar.height - hud_element_list_bottom_padding * layout.scale);
            if (event.y >= list_top && event.y < list_top + list_height) {
                const float content_height = static_cast<float>(hud_studio_.elements().size()) *
                                             26.0f * layout.scale;
                hud_list_scroll_ = std::clamp(hud_list_scroll_ - event.scroll_delta * 26.0f * layout.scale,
                                              0.0f, std::max(0.0f, content_height - list_height));
            }
        }
        return true;
    }
    if (event.type == input::EventType::pointer_down && target_visible_) {
        handle_pointer_down(event, registry, layout);
        return true;
    }
    if (event.type == input::EventType::text_input && target_visible_) {
        if (editing_text_) {
            for (const char character : event.text) {
                if (character >= 0x20 && character != 0x7F && edit_buffer_.size() < 128)
                    edit_buffer_.push_back(character);
            }
            last_error_ = registry.set_value(selected_module_id_, active_setting_id_, edit_buffer_);
        } else if (editing_number_) {
            for (const char character : event.text) {
                if ((character >= '0' && character <= '9') || character == '.' || character == '-') {
                    if (edit_buffer_.size() < 24) edit_buffer_.push_back(character);
                }
            }
        } else if (search_focused_) {
            search_query_.append(event.text);
            scroll_offset_ = 0.0f;
        }
        return true;
    }
    if (event.type == input::EventType::key_down && target_visible_) {
        handle_key(event, registry);
    }
    return true;
}

bool ClickGui::captures_pointer(float x, float y, Viewport viewport) const noexcept {
    if (!target_visible_ || !std::isfinite(x) || !std::isfinite(y)) return false;
    const auto layout = make_layout(viewport);
    return pointer_capture_active_ || contains(layout.panel, x, y);
}

void ClickGui::handle_pointer_down(const input::Event& event, modules::ModuleRegistry& registry,
                                  const Layout& layout) {
    if (event.button == input::MouseButton::none) return;
    const bool primary = event.button == input::MouseButton::left;

    if (context_menu_open_) {
        const auto* module = registry.find_module(context_module_id_);
        if (module != nullptr) {
            std::array<ModuleContextItem, 4> items{};
            const auto item_count = module_context_items(*module, items);
            const auto bounds = context_menu_bounds(context_menu_x_, context_menu_y_,
                layout.viewport_width, layout.viewport_height, item_count, layout.scale);
            if (primary && contains(bounds, event.x, event.y)) {
                const float row_height = 38.0f * layout.scale;
                const float items_y = bounds.y + 6.0f * layout.scale;
                if (event.y >= items_y &&
                    event.y < items_y + row_height * static_cast<float>(item_count)) {
                    const auto item_index = static_cast<std::size_t>((event.y - items_y) / row_height);
                    switch (items[item_index].action) {
                    case ModuleContextAction::toggle: {
                        const bool enabled = !module->enabled;
                        last_error_ = registry.set_enabled(module->id, enabled);
                        hud_studio_.set_enabled(module->id, enabled);
                        break;
                    }
                    case ModuleContextAction::open_settings:
                        selected_module_id_ = module->id;
                        screen_ = Screen::modules;
                        module_settings_scroll_ = 0.0f;
                        expanded_dropdown_id_.clear();
                        open_color_picker_id_.clear();
                        break;
                    case ModuleContextAction::favorite:
                        last_error_ = registry.set_favorite(module->id, !module->favorite);
                        break;
                    case ModuleContextAction::toggle_visibility: {
                        const bool visible = !module->visible;
                        last_error_ = registry.set_visible(module->id, visible);
                        hud_studio_.set_visible(module->id, visible);
                        break;
                    }
                    }
                }
            }
        }
        context_menu_open_ = false;
        context_module_id_.clear();
        return;
    }

    if (contains(layout.close_button, event.x, event.y) && primary) {
        close();
        return;
    }
    if (contains(layout.modules_tab, event.x, event.y) && primary) {
        screen_ = Screen::modules;
        search_focused_ = false;
        return;
    }
    if (contains(layout.hud_tab, event.x, event.y) && primary) {
        screen_ = Screen::hud_editor;
        search_focused_ = false;
        return;
    }
    if (contains(layout.profiles_tab, event.x, event.y) && primary) {
        screen_ = Screen::profiles;
        search_focused_ = false;
        return;
    }
    if (contains(layout.settings_tab, event.x, event.y) && primary) {
        screen_ = Screen::settings;
        search_focused_ = false;
        return;
    }

    if (screen_ == Screen::profiles) {
        if (!primary) return;
        if (contains(layout.profile_save_button, event.x, event.y)) {
            pending_profile_command_ = ProfileCommand::save_new;
            pending_profile_name_.clear();
            return;
        }
        if (contains(layout.profile_reset_button, event.x, event.y)) {
            pending_profile_command_ = ProfileCommand::reset_defaults;
            pending_profile_name_.clear();
            return;
        }
        if (contains(layout.profile_list, event.x, event.y)) {
            constexpr float row_height = 56.0f;
            constexpr float row_gap = 8.0f;
            const float stride = (row_height + row_gap) * layout.scale;
            const auto index = static_cast<std::size_t>(
                std::max(0.0f, std::floor((event.y - layout.profile_list.y) / stride)));
            if (index < available_profiles_.size()) {
                pending_profile_command_ = ProfileCommand::load_named;
                pending_profile_name_ = available_profiles_[index];
            }
        }
        return;
    }

    if (screen_ == Screen::modules) {
        if (contains(layout.search, event.x, event.y) && event.button == input::MouseButton::right) {
            search_query_.clear();
            scroll_offset_ = 0.0f;
            search_focused_ = true;
            return;
        }
        if (contains(layout.search, event.x, event.y) && primary) {
            search_focused_ = true;
            return;
        }
        if (!contains(layout.search, event.x, event.y)) search_focused_ = false;

        const float category_start_y = layout.category_list.y + 24.0f * layout.scale;
        const float category_height = 38.0f * layout.scale;
        if (event.x >= layout.category_list.x && event.x <= layout.category_list.x + layout.category_list.width) {
            if (event.y >= category_start_y && event.y < category_start_y + category_height && primary) {
                category_filter_.clear();
                scroll_offset_ = 0.0f;
                return;
            }
            std::size_t category_index = 0;
            for (std::size_t i = 0; i < registry.modules().size(); ++i) {
                if (!is_category_first(registry.modules(), i)) continue;
                const auto& category = registry.modules()[i].category;
                const float y = category_start_y + static_cast<float>(++category_index) * category_height;
                if (event.y >= y && event.y < y + category_height && primary) {
                    category_filter_ = category;
                    scroll_offset_ = 0.0f;
                    return;
                }
            }
        }

        if (contains(layout.module_list, event.x, event.y)) {
            const auto list = make_module_grid(layout.module_list, layout.scale);
            std::size_t visible_index = 0;
            for (const auto& module : registry.modules()) {
                if (!matches_filter(module)) continue;
                const Rect row = list.card(visible_index++, scroll_offset_);
                if (!contains(row, event.x, event.y)) continue;
                if (event.button == input::MouseButton::right) {
                    context_menu_open_ = true;
                    context_module_id_ = module.id;
                    context_menu_x_ = event.x;
                    context_menu_y_ = event.y;
                    return;
                }

                const Rect settings_button{row.x + row.width - 34.0f * layout.scale,
                                           row.y + 10.0f * layout.scale,
                                           24.0f * layout.scale, 28.0f * layout.scale};
                const Rect toggle_button{row.x + row.width - 90.0f * layout.scale,
                                          row.y + 12.0f * layout.scale,
                                          48.0f * layout.scale, 24.0f * layout.scale};
                if (primary && contains(toggle_button, event.x, event.y) &&
                    module.availability == modules::ModuleAvailability::available) {
                    const bool enabled = !module.enabled;
                    last_error_ = registry.set_enabled(module.id, enabled);
                    hud_studio_.set_enabled(module.id, enabled);
                    return;
                }
                if (primary && contains(settings_button, event.x, event.y)) {
                    if (selected_module_id_ == module.id) {
                        selected_module_id_.clear();
                    } else {
                        selected_module_id_ = module.id;
                        module_settings_scroll_ = 0.0f;
                        expanded_dropdown_id_.clear();
                        open_color_picker_id_.clear();
                    }
                    return;
                }
                if (primary && contains(row, event.x, event.y)) {
                    if (selected_module_id_ != module.id) {
                        selected_module_id_ = module.id;
                        module_settings_scroll_ = 0.0f;
                        expanded_dropdown_id_.clear();
                        open_color_picker_id_.clear();
                    }
                }
                return;
            }
            return;
        }

        if (contains(layout.module_settings_pane, event.x, event.y) && !selected_module_id_.empty()) {
            const Rect pane = layout.module_settings_pane;
            const Rect keybind_button{pane.x + pane.width - 148.0f * layout.scale,
                                      pane.y + 12.0f * layout.scale,
                                      136.0f * layout.scale, 28.0f * layout.scale};
            if (primary && contains(keybind_button, event.x, event.y)) {
                captured_module_keybind_id_ = selected_module_id_;
                return;
            }
            const auto* module = registry.find_module(selected_module_id_);
            if (module == nullptr) return;
            const Rect content{pane.x + 12.0f * layout.scale, pane.y + 84.0f * layout.scale,
                               pane.width - 24.0f * layout.scale,
                               std::max(0.0f, pane.height - 96.0f * layout.scale)};
            if (!contains(content, event.x, event.y)) return;
            float y = content.y - module_settings_scroll_;
            for (const auto& setting : module->settings) {
                const Rect row{content.x, y, content.width, 54.0f * layout.scale};
                if (contains(row, event.x, event.y)) {
                    if (event.button == input::MouseButton::right) {
                        last_error_ = registry.reset_setting(module->id, setting.id);
                        return;
                    }
                    if (!primary || setting.planned) return;
                    const Rect control{row.x + row.width - 156.0f * layout.scale,
                                       row.y + (row.height - 28.0f * layout.scale) * 0.5f,
                                       150.0f * layout.scale, 28.0f * layout.scale};
                    if (setting.kind == modules::SettingKind::toggle) {
                        if (contains(control, event.x, event.y)) {
                            last_error_ = registry.set_value(module->id, setting.id,
                                                             !std::get<bool>(setting.value));
                        }
                    } else if (setting.kind == modules::SettingKind::slider) {
                        const Rect track{control.x, row.y + row.height - 16.0f * layout.scale,
                                         96.0f * layout.scale, 6.0f * layout.scale};
                        const Rect numeric{row.x + row.width - 54.0f * layout.scale,
                                           row.y + 12.0f * layout.scale, 48.0f * layout.scale,
                                           28.0f * layout.scale};
                        if (contains(numeric, event.x, event.y)) {
                            active_setting_id_ = setting.id;
                            editing_number_ = true;
                            edit_buffer_.clear();
                            return;
                        }
                        if (contains(track, event.x, event.y)) {
                            active_setting_id_ = setting.id;
                            slider_start_x_ = track.x;
                            slider_end_x_ = track.x + track.width;
                            dragging_slider_ = true;
                            set_slider_value(registry, event.x);
                        }
                    } else if (setting.kind == modules::SettingKind::dropdown) {
                        if (contains(control, event.x, event.y)) {
                            expanded_dropdown_id_ = (expanded_dropdown_id_ == setting.id) ? "" : setting.id;
                        }
                    } else if (setting.kind == modules::SettingKind::keybind) {
                        if (contains(control, event.x, event.y)) captured_keybind_id_ = setting.id;
                    } else if (setting.kind == modules::SettingKind::text) {
                        if (contains(control, event.x, event.y)) {
                            active_setting_id_ = setting.id;
                            editing_text_ = true;
                            edit_buffer_ = std::get<std::string>(setting.value);
                        }
                    } else if (setting.kind == modules::SettingKind::color) {
                        if (contains(control, event.x, event.y)) {
                            open_color_picker_id_ = (open_color_picker_id_ == setting.id) ? "" : setting.id;
                        }
                    }
                    return;
                }
                if (expanded_dropdown_id_ == setting.id && setting.kind == modules::SettingKind::dropdown) {
                    const auto& options = std::get<modules::DropdownOptions>(setting.constraints).values;
                    const float option_height = 28.0f * layout.scale;
                    const Rect option_area{row.x + row.width - 156.0f * layout.scale, row.y + row.height,
                                           150.0f * layout.scale, option_height};
                    if (event.x >= option_area.x && event.x <= option_area.x + option_area.width &&
                        event.y >= option_area.y && event.y < option_area.y + option_height * options.size() && primary) {
                        const auto index = static_cast<std::size_t>((event.y - option_area.y) / option_height);
                        if (index < options.size()) {
                            last_error_ = registry.set_value(module->id, setting.id, options[index]);
                            expanded_dropdown_id_.clear();
                        }
                        return;
                    }
                }
                if (open_color_picker_id_ == setting.id && setting.kind == modules::SettingKind::color) {
                    const float swatch_size = 20.0f * layout.scale;
                    const float start_x = row.x + row.width - 6.0f * layout.scale -
                                          swatch_size * static_cast<float>(ui_color_swatches.size());
                    const float start_y = row.y + row.height;
                    for (std::size_t i = 0; i < ui_color_swatches.size(); ++i) {
                        const Rect swatch{start_x + static_cast<float>(i) * swatch_size, start_y,
                                          swatch_size - 3.0f * layout.scale, swatch_size - 3.0f * layout.scale};
                        if (primary && contains(swatch, event.x, event.y)) {
                            last_error_ = registry.set_value(module->id, setting.id, ui_color_swatches[i]);
                            open_color_picker_id_.clear();
                            return;
                        }
                    }
                }
                y += setting_row_height * layout.scale;
                if (expanded_dropdown_id_ == setting.id && setting.kind == modules::SettingKind::dropdown) {
                    y += 28.0f * layout.scale *
                         static_cast<float>(std::get<modules::DropdownOptions>(setting.constraints).values.size());
                }
                if (open_color_picker_id_ == setting.id && setting.kind == modules::SettingKind::color)
                    y += 25.0f * layout.scale;
            }
        }
        return;
    }

    if (screen_ == Screen::module_settings) {
        const Rect back{layout.settings_list.x, layout.settings_list.y, 100.0f * layout.scale, 34.0f * layout.scale};
        if (primary && contains(back, event.x, event.y)) {
            screen_ = Screen::modules;
            expanded_dropdown_id_.clear();
            open_color_picker_id_.clear();
            return;
        }
        const Rect keybind_button{layout.settings_list.x + layout.settings_list.width - 172.0f * layout.scale,
                                  layout.settings_list.y + 48.0f * layout.scale,
                                  172.0f * layout.scale, 31.0f * layout.scale};
        const Rect move_up{layout.settings_list.x + layout.settings_list.width - 162.0f * layout.scale,
                           layout.settings_list.y, 72.0f * layout.scale, 30.0f * layout.scale};
        const Rect move_down{layout.settings_list.x + layout.settings_list.width - 82.0f * layout.scale,
                             layout.settings_list.y, 82.0f * layout.scale, 30.0f * layout.scale};
        if (primary && contains(move_up, event.x, event.y)) {
            last_error_ = registry.move_module(selected_module_id_, -1);
            return;
        }
        if (primary && contains(move_down, event.x, event.y)) {
            last_error_ = registry.move_module(selected_module_id_, 1);
            return;
        }
        if (primary && contains(keybind_button, event.x, event.y)) {
            captured_module_keybind_id_ = selected_module_id_;
            return;
        }
        const auto* module = registry.find_module(selected_module_id_);
        if (module == nullptr) {
            last_error_ = modules::RegistryError::not_found;
            screen_ = Screen::modules;
            return;
        }

        const Rect content{layout.settings_list.x, layout.settings_list.y + 98.0f * layout.scale,
                           layout.settings_list.width,
                           std::max(0.0f, layout.settings_list.height - 98.0f * layout.scale)};
        if (!contains(content, event.x, event.y)) return;
        float y = content.y - module_settings_scroll_;
        for (const auto& setting : module->settings) {
            const Rect row{layout.settings_list.x, y, layout.settings_list.width, 58.0f * layout.scale};
            if (contains(row, event.x, event.y)) {
                if (event.button == input::MouseButton::right) {
                    last_error_ = registry.reset_setting(module->id, setting.id);
                    return;
                }
                if (!primary || setting.planned) return;

                const Rect control = setting_control(row, layout.scale, 210.0f);
                if (setting.kind == modules::SettingKind::toggle) {
                    if (contains(control, event.x, event.y)) {
                        last_error_ = registry.set_value(module->id, setting.id,
                                                         !std::get<bool>(setting.value));
                    }
                } else if (setting.kind == modules::SettingKind::slider) {
                    const auto range = std::get<modules::SliderRange>(setting.constraints);
                    const Rect track{control.x, row.y + row.height - 17.0f * layout.scale,
                                     136.0f * layout.scale, 6.0f * layout.scale};
                    const Rect numeric{row.x + row.width - 68.0f * layout.scale,
                                       row.y + 12.0f * layout.scale, 62.0f * layout.scale,
                                       32.0f * layout.scale};
                    if (contains(numeric, event.x, event.y)) {
                        active_setting_id_ = setting.id;
                        editing_number_ = true;
                        edit_buffer_.clear();
                        return;
                    }
                    if (contains(track, event.x, event.y)) {
                        active_setting_id_ = setting.id;
                        slider_start_x_ = track.x;
                        slider_end_x_ = track.x + track.width;
                        dragging_slider_ = true;
                        set_slider_value(registry, event.x);
                    }
                } else if (setting.kind == modules::SettingKind::dropdown) {
                    if (contains(control, event.x, event.y)) {
                        if (expanded_dropdown_id_ == setting.id) expanded_dropdown_id_.clear();
                        else expanded_dropdown_id_ = setting.id;
                    }
                } else if (setting.kind == modules::SettingKind::keybind) {
                    if (contains(control, event.x, event.y)) {
                        captured_keybind_id_ = setting.id;
                    }
                } else if (setting.kind == modules::SettingKind::text) {
                    if (contains(control, event.x, event.y)) {
                        active_setting_id_ = setting.id;
                        editing_text_ = true;
                        edit_buffer_ = std::get<std::string>(setting.value);
                    }
                } else if (setting.kind == modules::SettingKind::color) {
                    if (contains(control, event.x, event.y)) {
                        if (open_color_picker_id_ == setting.id) open_color_picker_id_.clear();
                        else open_color_picker_id_ = setting.id;
                    }
                }
                return;
            }

            if (expanded_dropdown_id_ == setting.id && setting.kind == modules::SettingKind::dropdown) {
                const auto& options = std::get<modules::DropdownOptions>(setting.constraints).values;
                const float option_height = 28.0f * layout.scale;
                const Rect option_area{row.x + row.width - 230.0f * layout.scale, row.y + row.height,
                                       210.0f * layout.scale, option_height};
                if (event.x >= option_area.x && event.x <= option_area.x + option_area.width &&
                    event.y >= option_area.y && event.y < option_area.y + option_height * options.size() && primary) {
                    const auto index = static_cast<std::size_t>((event.y - option_area.y) / option_height);
                    if (index < options.size()) {
                        last_error_ = registry.set_value(module->id, setting.id, options[index]);
                        expanded_dropdown_id_.clear();
                    }
                    return;
                }
            }
            if (open_color_picker_id_ == setting.id && setting.kind == modules::SettingKind::color) {
                const float swatch_size = 22.0f * layout.scale;
                const float start_x = row.x + row.width - 8.0f * layout.scale -
                                      swatch_size * static_cast<float>(ui_color_swatches.size());
                const float start_y = row.y + row.height;
                for (std::size_t i = 0; i < ui_color_swatches.size(); ++i) {
                    const Rect swatch{start_x + static_cast<float>(i) * swatch_size, start_y,
                                      swatch_size - 3.0f * layout.scale, swatch_size - 3.0f * layout.scale};
                    if (primary && contains(swatch, event.x, event.y)) {
                        last_error_ = registry.set_value(module->id, setting.id, ui_color_swatches[i]);
                        open_color_picker_id_.clear();
                        return;
                    }
                }
            }

            y += setting_row_height * layout.scale;
            if (expanded_dropdown_id_ == setting.id && setting.kind == modules::SettingKind::dropdown) {
                y += 28.0f * layout.scale *
                     static_cast<float>(std::get<modules::DropdownOptions>(setting.constraints).values.size());
            }
            if (open_color_picker_id_ == setting.id && setting.kind == modules::SettingKind::color)
                y += 25.0f * layout.scale;
        }
        return;
    }

    if (screen_ == Screen::hud_editor) {
        const auto preview_layout = make_hud_preview_layout(
            layout.hud_canvas, layout.scale,
            {layout.viewport_width, layout.viewport_height, 1.0f});
        const auto canvas = preview_layout.bounds;
        if (contains(layout.hud_sidebar, event.x, event.y)) {
            const auto selected_id = hud_studio_.selected_id();
            const float button_y = layout.hud_sidebar.y + 118.0f * layout.scale;
            const float list_top = layout.hud_sidebar.y + hud_element_list_y * layout.scale;
            const float list_height = std::max(
                0.0f, layout.hud_sidebar.height - hud_element_list_bottom_padding * layout.scale);
            if (primary && event.y >= list_top && event.y < list_top + list_height) {
                const auto index = static_cast<std::size_t>((event.y - list_top + hud_list_scroll_) /
                                                            (26.0f * layout.scale));
                if (index < hud_studio_.elements().size()) {
                    const auto& element = hud_studio_.elements()[index];
                    const Rect row{layout.hud_sidebar.x + 8.0f * layout.scale,
                                   list_top + static_cast<float>(index) * 26.0f * layout.scale -
                                       hud_list_scroll_,
                                   layout.hud_sidebar.width - 16.0f * layout.scale,
                                   24.0f * layout.scale};
                    const Rect enabled_button{row.x + row.width - 48.0f * layout.scale,
                                              row.y + 2.0f * layout.scale,
                                              42.0f * layout.scale, 20.0f * layout.scale};
                    if (contains(enabled_button, event.x, event.y)) {
                        const bool enabled = !element.enabled;
                        last_error_ = registry.set_enabled(element.id, enabled);
                        hud_studio_.set_enabled(element.id, enabled);
                    }
                    hud_studio_.select(element.id);
                    return;
                }
            }
            if (primary && event.y >= button_y && event.y < button_y + 34.0f * layout.scale) {
                hud_studio_.reset_all();
                for (const auto& element : hud_studio_.elements()) {
                    registry.set_enabled(element.id, element.default_enabled);
                    registry.set_visible(element.id, element.default_visible);
                    for (const auto setting_id : {"opacity", "color", "background-color",
                                                  "padding-x", "padding-y"}) {
                        if (registry.find_setting(element.id, setting_id) != nullptr)
                            registry.reset_setting(element.id, setting_id);
                    }
                }
                return;
            }
            if (primary && event.y >= button_y + 42.0f * layout.scale &&
                event.y < button_y + 76.0f * layout.scale && !selected_id.empty()) {
                hud_studio_.reset_position(selected_id);
                return;
            }
            if (primary && event.y >= button_y + 84.0f * layout.scale &&
                event.y < button_y + 118.0f * layout.scale && !selected_id.empty()) {
                for (const auto& element : hud_studio_.elements()) {
                    if (element.id == selected_id) {
                        const bool visible = !element.visible;
                        hud_studio_.set_visible(selected_id, visible);
                        registry.set_visible(selected_id, visible);
                        return;
                    }
                }
            }
            if (primary && !selected_id.empty()) {
                const Rect anchor_button{layout.hud_sidebar.x + 12.0f * layout.scale,
                                         layout.hud_sidebar.y + hud_anchor_control_y * layout.scale,
                                         layout.hud_sidebar.width - 24.0f * layout.scale,
                                         32.0f * layout.scale};
                const Rect lock_button{layout.hud_sidebar.x + 12.0f * layout.scale,
                                       layout.hud_sidebar.y + hud_lock_control_y * layout.scale,
                                       layout.hud_sidebar.width - 24.0f * layout.scale,
                                       32.0f * layout.scale};
                if (contains(anchor_button, event.x, event.y)) {
                    for (const auto& element : hud_studio_.elements()) {
                        if (element.id != selected_id) continue;
                        const auto next = (static_cast<unsigned>(element.anchor) + 1U) %
                                          (static_cast<unsigned>(HudAnchor::bottom_right) + 1U);
                        hud_studio_.set_anchor(selected_id, static_cast<HudAnchor>(next));
                        return;
                    }
                }
                if (contains(lock_button, event.x, event.y)) {
                    for (const auto& element : hud_studio_.elements()) {
                        if (element.id == selected_id) {
                            hud_studio_.set_locked(selected_id, !element.locked);
                            return;
                        }
                    }
                }
            }
        }
        if (primary && contains(layout.hud_canvas, event.x, event.y)) {
            for (auto it = hud_studio_.elements().rbegin(); it != hud_studio_.elements().rend(); ++it) {
                const auto& element = *it;
                if (!element.visible) continue;
                const auto bounds = HudStudio::element_bounds(element, canvas);
                const float x = bounds.x;
                const float y = bounds.y;
                const float width = bounds.width;
                const float height = bounds.height;
                const Rect item{bounds.x, bounds.y, bounds.width, bounds.height};
                if (!contains(item, event.x, event.y)) continue;
                const bool on_handle = element.resizable && event.x >= x + width - 12.0f * layout.scale &&
                                       event.y >= y + height - 12.0f * layout.scale;
                if (on_handle) resizing_hud_ = hud_studio_.begin_resize(element.id, event.x, event.y, canvas);
                else dragging_hud_ = hud_studio_.begin_drag(element.id, event.x, event.y, canvas);
                return;
            }
            hud_studio_.clear_selection();
        }
    }
    if (screen_ == Screen::settings && primary) {
        const auto controls = make_settings_layout(layout.settings_list, layout.scale);
        if (contains(controls.appearance_tab, event.x, event.y)) {
            settings_page_ = SettingsPage::appearance;
            return;
        }
        if (contains(controls.interface_tab, event.x, event.y)) {
            settings_page_ = SettingsPage::interface;
            return;
        }
        if (settings_page_ == SettingsPage::appearance) {
            if (contains(controls.reset_theme, event.x, event.y)) {
                reset_theme();
                return;
            }
            const auto begin_slider = [&](GlobalSlider slider, Rect track, float minimum, float maximum) {
                dragging_global_slider_ = slider;
                const float fraction = std::clamp((event.x - track.x) / track.width, 0.0f, 1.0f);
                const float value = minimum + fraction * (maximum - minimum);
                switch (slider) {
                case GlobalSlider::background_opacity: set_background_opacity(value); break;
                case GlobalSlider::corner_radius: set_corner_radius(value); break;
                case GlobalSlider::border_thickness: set_border_thickness(value); break;
                case GlobalSlider::grain_opacity:
                case GlobalSlider::none: break;
                }
            };
            const Rect background_track{controls.background_opacity_track.x,
                controls.background_opacity_track.y - 5.0f * layout.scale,
                controls.background_opacity_track.width, 16.0f * layout.scale};
            const Rect corner_track{controls.corner_radius_track.x,
                controls.corner_radius_track.y - 5.0f * layout.scale,
                controls.corner_radius_track.width, 16.0f * layout.scale};
            const Rect border_track{controls.border_thickness_track.x,
                controls.border_thickness_track.y - 5.0f * layout.scale,
                controls.border_thickness_track.width, 16.0f * layout.scale};
            if (contains(background_track, event.x, event.y)) {
                begin_slider(GlobalSlider::background_opacity, controls.background_opacity_track, 0.55f, 1.0f);
            } else if (contains(corner_track, event.x, event.y)) {
                begin_slider(GlobalSlider::corner_radius, controls.corner_radius_track, 4.0f, 24.0f);
            } else if (contains(controls.border_toggle, event.x, event.y)) {
                set_border_enabled(!theme_.border_enabled);
            } else if (contains(border_track, event.x, event.y)) {
                begin_slider(GlobalSlider::border_thickness, controls.border_thickness_track, 0.5f, 2.5f);
            }
        } else if (contains(controls.animation_toggle, event.x, event.y)) {
            set_animations_enabled(!animations_enabled_);
        } else if (contains(controls.scale_down, event.x, event.y)) {
            set_ui_scale(ui_scale_ - 0.05f);
        } else if (contains(controls.scale_up, event.x, event.y)) {
            set_ui_scale(ui_scale_ + 0.05f);
        } else if (contains(controls.keybind_button, event.x, event.y)) {
            capturing_gui_keybind_ = true;
        } else if (contains(controls.vsync_button, event.x, event.y)) {
            set_vsync_enabled(!vsync_enabled_);
        } else if (contains(controls.frame_limit_button, event.x, event.y)) {
            constexpr std::array<std::uint32_t, 7> limits{0, 30, 60, 120, 144, 240, 360};
            const auto current = std::find(limits.begin(), limits.end(), frame_limit_);
            const auto next = current == limits.end() || std::next(current) == limits.end()
                ? limits.begin() : std::next(current);
            set_frame_limit(*next);
        } else if (contains(controls.favorites_first_button, event.x, event.y)) {
            registry.set_favorites_first(!registry.favorites_first());
        } else if (contains(controls.emote_keybind_button, event.x, event.y)) {
            capturing_emote_keybind_ = true;
        } else if (contains(controls.emote_mode_button, event.x, event.y)) {
            set_emote_wheel_hold_to_open(!emote_wheel_hold_to_open_);
        }
        return;
    }
}

void ClickGui::handle_pointer_move(const input::Event& event, modules::ModuleRegistry& registry,
                                  const Layout& layout) {
    if (dragging_global_slider_ != GlobalSlider::none) {
        const auto controls = make_settings_layout(layout.settings_list, layout.scale);
        Rect track{};
        float minimum{};
        float maximum{};
        switch (dragging_global_slider_) {
        case GlobalSlider::background_opacity:
            track = controls.background_opacity_track; minimum = 0.55f; maximum = 1.0f; break;
        case GlobalSlider::corner_radius:
            track = controls.corner_radius_track; minimum = 4.0f; maximum = 24.0f; break;
        case GlobalSlider::border_thickness:
            track = controls.border_thickness_track; minimum = 0.5f; maximum = 2.5f; break;
        case GlobalSlider::grain_opacity:
        case GlobalSlider::none:
            return;
        }
        const float fraction = std::clamp((event.x - track.x) / track.width, 0.0f, 1.0f);
        const float value = minimum + fraction * (maximum - minimum);
        switch (dragging_global_slider_) {
        case GlobalSlider::background_opacity: set_background_opacity(value); break;
        case GlobalSlider::corner_radius: set_corner_radius(value); break;
        case GlobalSlider::border_thickness: set_border_thickness(value); break;
        case GlobalSlider::grain_opacity:
        case GlobalSlider::none: break;
        }
    } else if (dragging_slider_) {
        set_slider_value(registry, event.x);
    } else if (dragging_hud_ || resizing_hud_) {
        const auto preview_layout = make_hud_preview_layout(layout.hud_canvas, layout.scale,
                                                            {layout.viewport_width, layout.viewport_height, 1.0f});
        hud_studio_.pointer_move(event.x, event.y, preview_layout.bounds);
        if (resizing_hud_ && !hud_studio_.selected_id().empty()) {
            for (const auto& element : hud_studio_.elements()) {
                if (element.id == hud_studio_.selected_id() &&
                    registry.find_setting(element.id, "scale") != nullptr) {
                    registry.set_value(element.id, "scale", static_cast<double>(element.scale));
                    break;
                }
            }
        }
    }
}

void ClickGui::handle_key(const input::Event& event, modules::ModuleRegistry& registry) {
    if (context_menu_open_) {
        if (event.key == input::Key::escape) {
            context_menu_open_ = false;
            context_module_id_.clear();
        }
        return;
    }
    if (capturing_gui_keybind_) {
        if (event.key != input::Key::escape) set_gui_toggle_key(event.key_code);
        capturing_gui_keybind_ = false;
        return;
    }
    if (capturing_emote_keybind_) {
        if (event.key != input::Key::escape) set_emote_wheel_key(event.key_code);
        capturing_emote_keybind_ = false;
        return;
    }
    if (!captured_module_keybind_id_.empty()) {
        if (event.key != input::Key::escape) {
            last_error_ = registry.set_keybind(
                captured_module_keybind_id_,
                modules::KeybindValue{event.key_code, event.control, event.alt, event.shift});
        }
        captured_module_keybind_id_.clear();
        return;
    }
    if (!captured_keybind_id_.empty()) {
        if (event.key == input::Key::escape) {
            captured_keybind_id_.clear();
            return;
        }
        const auto result = registry.set_value(selected_module_id_, captured_keybind_id_,
                                               modules::KeybindValue{event.key_code, event.control,
                                                                     event.alt, event.shift});
        last_error_ = result;
        captured_keybind_id_.clear();
        return;
    }
    if (editing_text_) {
        if (event.key == input::Key::escape || event.key == input::Key::enter) {
            editing_text_ = false;
            edit_buffer_.clear();
            return;
        }
        if (event.key == input::Key::backspace && !edit_buffer_.empty()) {
            edit_buffer_.pop_back();
            last_error_ = registry.set_value(selected_module_id_, active_setting_id_, edit_buffer_);
            return;
        }
    }
    if (editing_number_) {
        if (event.key == input::Key::escape) {
            editing_number_ = false;
            edit_buffer_.clear();
            return;
        }
        if (event.key == input::Key::backspace) {
                if (!edit_buffer_.empty()) edit_buffer_.pop_back();
            return;
        }
        if (event.key == input::Key::enter) {
            double value{};
            const auto parsed = std::from_chars(edit_buffer_.data(),
                                                edit_buffer_.data() + edit_buffer_.size(), value);
            if (parsed.ec == std::errc{} && parsed.ptr == edit_buffer_.data() + edit_buffer_.size()) {
                last_error_ = registry.set_value(selected_module_id_, active_setting_id_, value);
            } else {
                last_error_ = modules::RegistryError::value_out_of_range;
            }
            editing_number_ = false;
            return;
        }
    }
    if (event.key == input::Key::escape) {
        if (!expanded_dropdown_id_.empty()) expanded_dropdown_id_.clear();
        else if (!open_color_picker_id_.empty()) open_color_picker_id_.clear();
        else if (screen_ == Screen::module_settings) screen_ = Screen::modules;
        else if (screen_ != Screen::modules) screen_ = Screen::modules;
        else close();
        return;
    }
    if (search_focused_ && event.key == input::Key::backspace && !search_query_.empty()) {
        std::size_t start = search_query_.size() - 1;
        while (start > 0 && (static_cast<unsigned char>(search_query_[start]) & 0xC0u) == 0x80u) --start;
        search_query_.resize(start);
        scroll_offset_ = 0.0f;
    } else if (search_focused_ && event.key == input::Key::enter) {
        search_focused_ = false;
    }
}

void ClickGui::set_slider_value(modules::ModuleRegistry& registry, float pointer_x) {
    auto* setting = registry.find_setting(selected_module_id_, active_setting_id_);
    if (setting == nullptr) {
        last_error_ = modules::RegistryError::not_found;
        dragging_slider_ = false;
        return;
    }
    if (setting->kind != modules::SettingKind::slider || slider_end_x_ <= slider_start_x_) {
        last_error_ = modules::RegistryError::invalid_constraints;
        dragging_slider_ = false;
        return;
    }
    const auto range = std::get<modules::SliderRange>(setting->constraints);
    const float fraction = std::clamp((pointer_x - slider_start_x_) / (slider_end_x_ - slider_start_x_), 0.0f, 1.0f);
    const double value = range.minimum + static_cast<double>(fraction) * (range.maximum - range.minimum);
    last_error_ = registry.set_value(selected_module_id_, active_setting_id_, value);
}

bool ClickGui::matches_filter(const modules::ModuleDescriptor& module) const noexcept {
    return module.availability != modules::ModuleAvailability::not_implemented &&
           (category_filter_.empty() || module.category == category_filter_) &&
           (search_query_.empty() || contains_case_insensitive(module.name, search_query_) ||
            contains_case_insensitive(module.description, search_query_) ||
            contains_case_insensitive(module.id, search_query_));
}

bool ClickGui::is_category_first(std::span<const modules::ModuleDescriptor> module_list,
                                 std::size_t index) const noexcept {
    if (index >= module_list.size() ||
        module_list[index].availability == modules::ModuleAvailability::not_implemented)
        return false;
    for (std::size_t i = 0; i < index; ++i) {
        if (module_list[i].availability != modules::ModuleAvailability::not_implemented &&
            module_list[i].category == module_list[index].category)
            return false;
    }
    return true;
}

bool ClickGui::contains_case_insensitive(std::string_view text, std::string_view query) noexcept {
    if (query.empty()) return true;
    if (query.size() > text.size()) return false;
    for (std::size_t offset = 0; offset + query.size() <= text.size(); ++offset) {
        std::size_t i = 0;
        for (; i < query.size(); ++i) {
            const auto text_char = static_cast<unsigned char>(text[offset + i]);
            const auto query_char = static_cast<unsigned char>(query[i]);
            if (std::tolower(text_char) != std::tolower(query_char)) break;
        }
        if (i == query.size()) return true;
    }
    return false;
}

Color ClickGui::with_alpha(Color color, float opacity) noexcept {
    color.alpha = static_cast<std::uint8_t>(std::clamp(static_cast<float>(color.alpha) * opacity, 0.0f, 255.0f));
    return color;
}

void ClickGui::render(Canvas& target_canvas, const modules::ModuleRegistry& registry, Viewport viewport,
                      float delta_seconds) {
    if (!std::isfinite(viewport.width) || !std::isfinite(viewport.height) ||
        viewport.width <= 0.0f || viewport.height <= 0.0f) return;
    const float dt = std::isfinite(delta_seconds) ? std::clamp(delta_seconds, 0.0f, 0.1f) : 0.0f;
    const float target = target_visible_ ? 1.0f : 0.0f;
    const bool motion_enabled = animations_active();
    if (motion_enabled) {
        const float blend = 1.0f - std::exp(-18.0f * dt);
        open_progress_ += (target - open_progress_) * blend;
    } else {
        open_progress_ = target;
    }
    if (!target_visible_ && open_progress_ < 0.002f) {
        open_progress_ = 0.0f;
        return;
    }

    const auto* selected_module = registry.find_module(selected_module_id_);
    if (selected_module != nullptr &&
        selected_module->availability == modules::ModuleAvailability::not_implemented) {
        selected_module_id_.clear();
    }
    const auto* drawer_module = registry.find_module(drawer_module_id_);
    if (drawer_module != nullptr &&
        drawer_module->availability == modules::ModuleAvailability::not_implemented) {
        drawer_module_id_.clear();
        drawer_progress_ = 0.0f;
    }
    if (context_menu_open_) {
        const auto* context_module = registry.find_module(context_module_id_);
        if (context_module == nullptr ||
            context_module->availability == modules::ModuleAvailability::not_implemented) {
            context_menu_open_ = false;
            context_module_id_.clear();
        }
    }

    const bool drawer_target_open = !selected_module_id_.empty() &&
        (screen_ == Screen::modules || screen_ == Screen::module_settings);
    if (!selected_module_id_.empty()) drawer_module_id_ = selected_module_id_;
    const float drawer_target = drawer_target_open ? 1.0f : 0.0f;
    if (motion_enabled) {
        const float blend = 1.0f - std::exp(-20.0f * dt);
        drawer_progress_ += (drawer_target - drawer_progress_) * blend;
    } else {
        drawer_progress_ = drawer_target;
    }
    if (!drawer_target_open && drawer_progress_ < 0.002f) {
        drawer_progress_ = 0.0f;
        drawer_module_id_.clear();
    }

    const auto layout = make_layout(viewport);
    ReadableTextCanvas canvas(target_canvas, layout.scale);
    std::string_view target_hovered_module;
    if (screen_ == Screen::modules && contains(layout.module_list, pointer_x_, pointer_y_)) {
        const auto list = make_module_grid(layout.module_list, layout.scale);
        std::size_t visible_index = 0;
        for (const auto& module : registry.modules()) {
            if (!matches_filter(module)) continue;
            if (contains(list.card(visible_index++, scroll_offset_), pointer_x_, pointer_y_)) {
                target_hovered_module = module.id;
                break;
            }
        }
    }
    const float toggle_blend = 1.0f - std::exp(-20.0f * dt);
    const float hover_blend = 1.0f - std::exp(-24.0f * dt);
    for (const auto& module : registry.modules()) {
        if (module.availability == modules::ModuleAvailability::not_implemented) continue;
        auto& animation = module_animations_[module.id];
        const float toggle_target = module.enabled ? 1.0f : 0.0f;
        if (!animation.toggle_initialized) {
            animation.toggle_progress = toggle_target;
            animation.toggle_initialized = true;
        } else if (motion_enabled) {
            animation.toggle_progress +=
                (toggle_target - animation.toggle_progress) * toggle_blend;
        } else {
            animation.toggle_progress = toggle_target;
        }

        const float hover_target = module.id == target_hovered_module ? 1.0f : 0.0f;
        if (motion_enabled) {
            animation.hover_progress +=
                (hover_target - animation.hover_progress) * hover_blend;
        } else {
            animation.hover_progress = hover_target;
        }
    }
    const float translate_y = (1.0f - open_progress_) * 8.0f * layout.scale;
    Rect panel = layout.panel;
    panel.y += translate_y;
    const Color ink = with_alpha(theme_.text, open_progress_);
    draw_glass_surface(canvas, panel,
        {theme_.background, theme_.separator,
         theme_.corner_radius * layout.scale, theme_.border_thickness * layout.scale,
         open_progress_ * theme_.background_opacity, theme_.border_enabled, theme_.frost_enabled});
    draw_glass_surface(canvas, {panel.x, panel.y, panel.width, layout.header.height},
        {theme_.background, theme_.separator,
         theme_.corner_radius * layout.scale, theme_.border_thickness * layout.scale,
         open_progress_, false});
    const Rect logo{panel.x + 14.0f * layout.scale, panel.y + 11.0f * layout.scale,
                    48.0f * layout.scale, 48.0f * layout.scale};
    const bool logo_drawn = canvas.draw_image(ResourceId::aqua_logo, logo, ImageFit::contain, open_progress_);
    canvas.text({panel.x + (logo_drawn ? 68.0f : 26.0f) * layout.scale, panel.y + 26.0f * layout.scale}, "Aqua",
                18.0f * layout.scale, ink, TextWeight::semibold);
    canvas.line({panel.x, panel.y + layout.header.height}, {panel.x + panel.width, panel.y + layout.header.height},
                with_alpha(theme_.separator, open_progress_), 1.0f * layout.scale);

    const auto draw_tab = [&](const Rect& rect, ResourceId icon, std::string_view label, bool active) {
        const bool hovered = contains(rect, pointer_x_, pointer_y_);
        if (!active && hovered) {
            canvas.fill_rounded_rect(rect, with_alpha(theme_.surface, open_progress_),
                                     6.0f * layout.scale);
        }
        const bool icon_drawn = canvas.draw_icon(
            icon, {rect.x + 10.0f * layout.scale, rect.y + 9.0f * layout.scale,
                  18.0f * layout.scale, 18.0f * layout.scale}, ink);
        canvas.text({rect.x + (icon_drawn ? 36.0f : 12.0f) * layout.scale, rect.y + 11.0f * layout.scale}, label,
                    14.0f * layout.scale, ink, active ? TextWeight::semibold : TextWeight::regular);
    };
    const bool modules_active = screen_ == Screen::modules || screen_ == Screen::module_settings;
    const bool hud_active = screen_ == Screen::hud_editor;
    const bool profiles_active = screen_ == Screen::profiles;
    const bool settings_active = screen_ == Screen::settings;
    draw_tab(layout.modules_tab, ResourceId::nav_modules, "Modules", modules_active);
    draw_tab(layout.hud_tab, ResourceId::nav_hud_editor, "HUD Editor", hud_active);
    draw_tab(layout.profiles_tab, ResourceId::nav_profiles, "Profiles", profiles_active);
    draw_tab(layout.settings_tab, ResourceId::nav_settings, "Settings", settings_active);
    const Rect target_tab = hud_active ? layout.hud_tab
        : profiles_active ? layout.profiles_tab
        : settings_active ? layout.settings_tab : layout.modules_tab;
    const float target_indicator_x = target_tab.x + 10.0f * layout.scale;
    const float target_indicator_width = target_tab.width - 20.0f * layout.scale;
    if (!tab_indicator_initialized_) {
        tab_indicator_x_ = target_indicator_x;
        tab_indicator_width_ = target_indicator_width;
        tab_indicator_initialized_ = true;
    } else if (motion_enabled) {
        const float blend = 1.0f - std::exp(-24.0f * dt);
        tab_indicator_x_ += (target_indicator_x - tab_indicator_x_) * blend;
        tab_indicator_width_ += (target_indicator_width - tab_indicator_width_) * blend;
        if (std::abs(target_indicator_x - tab_indicator_x_) < 0.25f)
            tab_indicator_x_ = target_indicator_x;
        if (std::abs(target_indicator_width - tab_indicator_width_) < 0.25f)
            tab_indicator_width_ = target_indicator_width;
    } else {
        tab_indicator_x_ = target_indicator_x;
        tab_indicator_width_ = target_indicator_width;
    }
    canvas.line({tab_indicator_x_, layout.modules_tab.y + layout.modules_tab.height - 1.0f * layout.scale},
                {tab_indicator_x_ + tab_indicator_width_,
                 layout.modules_tab.y + layout.modules_tab.height - 1.0f * layout.scale},
                with_alpha(theme_.accent, open_progress_), 2.0f * layout.scale);
    canvas.fill_rounded_rect(layout.close_button, with_alpha(theme_.elevated, open_progress_),
                             ui_radius * layout.scale);
    if (!canvas.draw_icon(ResourceId::control_close,
                          {layout.close_button.x + 7.0f * layout.scale,
                           layout.close_button.y + 7.0f * layout.scale,
                           16.0f * layout.scale, 16.0f * layout.scale}, ink)) {
        canvas.text({layout.close_button.x + 10.0f * layout.scale, layout.close_button.y + 6.0f * layout.scale},
                    "X", 15.0f * layout.scale, ink, TextWeight::regular);
    }

    switch (screen_) {
    case Screen::modules: draw_modules(canvas, registry, layout, ink); break;
    case Screen::module_settings: draw_module_settings(canvas, registry, layout, ink); break;
    case Screen::hud_editor: draw_hud_editor(canvas, registry, layout, ink, viewport); break;
    case Screen::profiles: draw_profiles(canvas, layout, ink); break;
    case Screen::settings: draw_global_settings(canvas, layout, ink); break;
    }
    draw_context_menu(canvas, registry, layout);
    draw_toasts(target_canvas, viewport, ink, dt);
}

void ClickGui::push_toast(std::string_view title, std::string_view detail) {
    auto slot = std::find_if(toasts_.begin(), toasts_.end(), [](const ToastSlot& toast) {
        return !toast.active;
    });
    if (slot == toasts_.end()) {
        // All slots busy: replace the one closest to expiring.
        slot = std::min_element(toasts_.begin(), toasts_.end(), [](const ToastSlot& a, const ToastSlot& b) {
            return a.remaining_seconds < b.remaining_seconds;
        });
    }
    const auto copy = [](auto& destination, std::string_view source) {
        destination.fill('\0');
        const std::size_t length = std::min(source.size(), destination.size() - 1);
        std::copy_n(source.begin(), length, destination.begin());
    };
    copy(slot->title, title);
    copy(slot->detail, detail);
    slot->remaining_seconds = 3.5f;
    slot->progress = 0.0f;
    slot->active = true;
}

void ClickGui::draw_toasts(Canvas& canvas, Viewport viewport, Color ink, float dt) {
    const float scale = std::max(0.5f, ui_scale_ * viewport.user_scale);
    float y = viewport.height - 24.0f * scale;
    for (auto& toast : toasts_) {
        if (!toast.active) continue;
        toast.remaining_seconds -= dt;
        if (toast.remaining_seconds <= 0.0f) {
            toast.active = false;
            continue;
        }
        const float fade_in = std::min(1.0f, (3.5f - toast.remaining_seconds) / 0.18f);
        const float fade_out = std::min(1.0f, toast.remaining_seconds / 0.4f);
        const float alpha = std::min(fade_in, fade_out);
        const std::string_view title(toast.title.data());
        const std::string_view detail(toast.detail.data());
        const TextStyle title_style{14.0f * scale, with_alpha(ink, alpha), TextWeight::semibold};
        const TextStyle detail_style{12.5f * scale, with_alpha(theme_.muted, alpha), TextWeight::regular};
        const auto title_size = canvas.measure_text(title, title_style);
        const auto detail_size = detail.empty() ? TextMetrics{} : canvas.measure_text(detail, detail_style);
        const float width = std::max(title_size.width, detail_size.width) + 28.0f * scale;
        const float height = (detail.empty() ? 38.0f : 58.0f) * scale;
        const Rect box{(viewport.width - width) * 0.5f, y - height, width, height};
        canvas.fill_rounded_rect(box, with_alpha(theme_.elevated, alpha * 0.96f), ui_radius * scale);
        canvas.stroke_rounded_rect(box, with_alpha(theme_.separator, alpha), ui_radius * scale, 1.0f * scale);
        canvas.draw_text({box.x + 14.0f * scale, box.y + 10.0f * scale}, title, title_style);
        if (!detail.empty())
            canvas.draw_text({box.x + 14.0f * scale, box.y + 32.0f * scale}, detail, detail_style);
        y -= height + 8.0f * scale;
    }
}

void ClickGui::draw_modules(Canvas& canvas, const modules::ModuleRegistry& registry,
                            const Layout& layout, Color ink) {
    const float scale = layout.scale;
    const float r = ui_radius * scale;
    draw_glass_surface(canvas, layout.search,
        {theme_.surface, search_focused_ ? theme_.accent : theme_.separator,
         r, theme_.border_thickness * scale, open_progress_, true});
    const bool search_icon = canvas.draw_icon(
        ResourceId::control_search,
        {layout.search.x + 9.0f * scale, layout.search.y + 8.0f * scale,
         18.0f * scale, 18.0f * scale}, with_alpha(theme_.muted, open_progress_));
    canvas.text({layout.search.x + (search_icon ? 34.0f : 12.0f) * scale, layout.search.y + 9.0f * scale},
                search_query_.empty() ? "Search modules..." : search_query_,
                13.0f * scale, search_query_.empty() ? with_alpha(theme_.muted, open_progress_) : ink,
                TextWeight::regular);

    canvas.text({layout.category_list.x + 8.0f * scale, layout.category_list.y},
                "CATEGORIES", 10.5f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::semibold);
    const float category_start_y = layout.category_list.y + 24.0f * scale;
    const float category_height = 38.0f * scale;
    const auto draw_category = [&](const Rect& rect, std::string_view label, ResourceId icon, bool active) {
        canvas.draw_icon(icon,
                         {rect.x + 8.0f * scale, rect.y + 10.0f * scale,
                          18.0f * scale, 18.0f * scale},
                         with_alpha(active ? theme_.accent : theme_.muted, open_progress_));
        const float label_x = rect.x + 34.0f * scale;
        canvas.text({label_x, rect.y + 11.0f * scale}, label,
                    13.0f * scale, active ? ink : with_alpha(theme_.muted, open_progress_),
                    active ? TextWeight::semibold : TextWeight::regular);
        if (active) {
            const auto metrics = canvas.measure_text(label, {13.0f * scale, ink, TextWeight::semibold, ui_font_family});
            canvas.line({label_x, rect.y + rect.height - 4.0f * scale},
                        {label_x + std::max(metrics.width, 28.0f * scale),
                         rect.y + rect.height - 4.0f * scale},
                        with_alpha(theme_.accent, open_progress_), 2.0f * scale);
        }
    };
    const Rect all_rect{layout.category_list.x, category_start_y, layout.category_list.width, category_height};
    draw_category(all_rect, "All modules", ResourceId::module_category, category_filter_.empty());

    std::size_t category_index = 0;
    for (std::size_t i = 0; i < registry.modules().size(); ++i) {
        if (!is_category_first(registry.modules(), i)) continue;
        const auto& category = registry.modules()[i].category;
        const Rect rect{layout.category_list.x, category_start_y + static_cast<float>(++category_index) * category_height,
                        layout.category_list.width, category_height};
        draw_category(rect, category, category_icon(category), category_filter_ == category);
    }

    canvas.push_clip(layout.module_list);
    const auto grid = make_module_grid(layout.module_list, scale);
    std::size_t visible_index = 0;
    for (const auto& module : registry.modules()) {
        if (!matches_filter(module)) continue;
        const Rect card = grid.card(visible_index++, scroll_offset_);
        if (card.y + card.height < layout.module_list.y ||
            card.y > layout.module_list.y + layout.module_list.height)
            continue;
        const bool selected = module.id == selected_module_id_;
        const auto animation = module_animations_.find(module.id);
        const float hover_progress = animation == module_animations_.end()
            ? 0.0f : animation->second.hover_progress;
        const float toggle_progress = animation == module_animations_.end()
            ? (module.enabled ? 1.0f : 0.0f) : animation->second.toggle_progress;
        draw_glass_surface(canvas, card,
            {theme_.surface,
             selected ? theme_.accent : interpolate(theme_.separator, theme_.accent, hover_progress),
             r, theme_.border_thickness * scale,
             open_progress_, theme_.border_enabled || selected || hover_progress > 0.01f});

        const auto icon = module_icon(module);
        const float text_left = icon ? (card.x + 40.0f * scale) : (card.x + 12.0f * scale);
        if (icon) {
            canvas.draw_icon(*icon,
                             {card.x + 12.0f * scale, card.y + 12.0f * scale,
                              18.0f * scale, 18.0f * scale},
                             module.enabled ? with_alpha(theme_.accent, open_progress_) : with_alpha(theme_.muted, open_progress_));
        }
        const Rect settings_button{card.x + card.width - 34.0f * scale,
                                   card.y + 10.0f * scale, 24.0f * scale, 28.0f * scale};
        const Rect toggle_button{card.x + card.width - 90.0f * scale,
                                 card.y + 12.0f * scale, 48.0f * scale, 24.0f * scale};

        const float text_max_w = std::max(40.0f, toggle_button.x - text_left - 8.0f * scale);
        canvas.draw_text({text_left, card.y + 13.0f * scale}, module.name,
                         {13.0f * scale, ink, TextWeight::semibold, ui_font_family,
                          text_max_w, 18.0f * scale, false});
        canvas.draw_text({card.x + 12.0f * scale, card.y + 47.0f * scale}, module.description,
                         {11.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular,
                          ui_font_family, std::max(40.0f, card.width - 24.0f * scale),
                          15.0f * scale, false});

        if (module.availability == modules::ModuleAvailability::available) {
            canvas.fill_rounded_rect(toggle_button,
                with_alpha(interpolate(theme_.disabled, theme_.accent, toggle_progress),
                           open_progress_), r);
            canvas.text({toggle_button.x + (module.enabled ? 14.0f : 11.0f) * scale,
                         toggle_button.y + 6.0f * scale},
                        module.enabled ? "ON" : "OFF",
                        10.5f * scale, module.enabled ? contrast_ink(theme_.accent, open_progress_) : ink,
                        TextWeight::semibold);
            canvas.fill_rounded_rect(settings_button,
                with_alpha(selected ? theme_.accent : theme_.elevated, open_progress_), r);
            const Color gear_ink = selected ? contrast_ink(theme_.accent, open_progress_) : ink;
            if (!canvas.draw_icon(ResourceId::nav_settings,
                    {settings_button.x + 4.0f * scale, settings_button.y + 5.0f * scale,
                     16.0f * scale, 16.0f * scale}, gear_ink)) {
                canvas.text({settings_button.x + 6.0f * scale, settings_button.y + 7.0f * scale},
                            "...", 10.0f * scale, gear_ink, TextWeight::semibold);
            }
        }
    }
    canvas.pop_clip();
    if (visible_index == 0) {
        const bool has_displayable_module = std::any_of(
            registry.modules().begin(), registry.modules().end(),
            [](const modules::ModuleDescriptor& module) {
                return module.availability != modules::ModuleAvailability::not_implemented;
            });
        const std::string_view message = registry.modules().empty()
            ? "No native modules are registered."
            : !has_displayable_module
                ? "No native modules are available."
                : "No modules match this search.";
        canvas.text({layout.module_list.x + 4.0f * scale, layout.module_list.y + 16.0f * scale},
                    message, 13.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    }

    if (layout.module_settings_pane.width <= 0.0f) return;
    const Rect pane = layout.module_settings_pane;
    draw_glass_surface(canvas, pane,
        {theme_.surface, theme_.separator, r, theme_.border_thickness * scale,
         open_progress_, theme_.border_enabled});
    canvas.push_clip(pane);
    const auto* selected_module = registry.find_module(drawer_module_id_);
    if (selected_module == nullptr) {
        canvas.text({pane.x + 16.0f * scale, pane.y + 20.0f * scale},
                    "Select a module to configure.", 12.5f * scale,
                    with_alpha(theme_.muted, open_progress_ * drawer_progress_), TextWeight::regular);
        canvas.pop_clip();
        return;
    }

    canvas.draw_text({pane.x + 14.0f * scale, pane.y + 14.0f * scale}, selected_module->name,
                     {15.0f * scale, with_alpha(ink, drawer_progress_), TextWeight::semibold, ui_font_family,
                      std::max(40.0f, pane.width - 176.0f * scale), 22.0f * scale, false});
    canvas.draw_text({pane.x + 14.0f * scale, pane.y + 38.0f * scale}, selected_module->description,
                     {11.5f * scale, with_alpha(theme_.muted, open_progress_ * drawer_progress_), TextWeight::regular,
                      ui_font_family, std::max(40.0f, pane.width - 28.0f * scale), 32.0f * scale, true});
    const Rect keybind_button{pane.x + pane.width - 148.0f * scale, pane.y + 12.0f * scale,
                              136.0f * scale, 28.0f * scale};
    canvas.fill_rounded_rect(keybind_button,
                             with_alpha(theme_.elevated, open_progress_ * drawer_progress_), r);
    const bool capturing = captured_module_keybind_id_ == selected_module->id;
    const std::string module_key_label = capturing
        ? std::string("Press a key...")
        : selected_module->keybind.key_code == 0
              ? std::string("Keybind: None")
              : "Keybind: " + format_keybind(selected_module->keybind);
    canvas.text({keybind_button.x + 10.0f * scale, keybind_button.y + 7.5f * scale},
                module_key_label, 10.5f * scale,
                capturing ? with_alpha(theme_.accent, open_progress_ * drawer_progress_)
                          : with_alpha(ink, drawer_progress_),
                TextWeight::regular);
    canvas.line({pane.x + 12.0f * scale, pane.y + 74.0f * scale},
                {pane.x + pane.width - 12.0f * scale, pane.y + 74.0f * scale},
                with_alpha(theme_.separator, open_progress_), 1.0f * scale);

    const Rect content{pane.x + 12.0f * scale, pane.y + 84.0f * scale,
                       std::max(0.0f, pane.width - 24.0f * scale),
                       std::max(0.0f, pane.height - 96.0f * scale)};
    if (selected_module->settings.empty()) {
        canvas.text({content.x + 4.0f * scale, content.y + 8.0f * scale},
                    "No configurable settings for this module.", 12.0f * scale,
                    with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        canvas.pop_clip();
        return;
    }

    canvas.push_clip(content);
    float y = content.y - module_settings_scroll_;
    for (const auto& setting : selected_module->settings) {
        const Rect row{content.x, y, content.width, 54.0f * scale};
        if (row.y + row.height >= content.y && row.y <= content.y + content.height) {
            draw_glass_surface(canvas, row,
                {theme_.background, theme_.separator, r, theme_.border_thickness * scale,
                 open_progress_, theme_.border_enabled});
            canvas.draw_text({row.x + 10.0f * scale, row.y + 10.0f * scale}, setting.label,
                             {12.0f * scale, ink, TextWeight::semibold, ui_font_family,
                              std::max(40.0f, row.width - 172.0f * scale), 18.0f * scale, false});
            canvas.draw_text({row.x + 10.0f * scale, row.y + 29.0f * scale}, setting.description,
                             {10.5f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular,
                              ui_font_family, std::max(40.0f, row.width - 172.0f * scale), 16.0f * scale, false});

            const Rect control{row.x + row.width - 156.0f * scale,
                               row.y + (row.height - 28.0f * scale) * 0.5f,
                               150.0f * scale, 28.0f * scale};
            if (setting.kind == modules::SettingKind::toggle) {
                const bool enabled = std::get<bool>(setting.value);
                canvas.fill_rounded_rect(control,
                    with_alpha(enabled ? theme_.accent : theme_.disabled, open_progress_), r);
                canvas.text({control.x + 12.0f * scale, control.y + 7.5f * scale},
                            enabled ? "Enabled" : "Disabled", 11.0f * scale,
                            enabled ? contrast_ink(theme_.accent, open_progress_) : ink, TextWeight::regular);
            } else if (setting.kind == modules::SettingKind::slider) {
                const auto range = std::get<modules::SliderRange>(setting.constraints);
                const double value = std::get<double>(setting.value);
                const float fraction = range.maximum > range.minimum
                    ? static_cast<float>(std::clamp((value - range.minimum) / (range.maximum - range.minimum), 0.0, 1.0))
                    : 0.0f;
                const Rect track{control.x, row.y + row.height - 16.0f * scale,
                                 96.0f * scale, 6.0f * scale};
                canvas.fill_rounded_rect(track, with_alpha(theme_.disabled, open_progress_), 3.0f * scale);
                canvas.fill_rounded_rect({track.x, track.y, track.width * fraction, track.height},
                                         with_alpha(theme_.accent, open_progress_), 3.0f * scale);
                canvas.fill_rounded_rect({track.x + track.width * fraction - 4.0f * scale,
                                          track.y - 3.0f * scale, 8.0f * scale, 12.0f * scale},
                                         with_alpha(theme_.text, open_progress_), 4.0f * scale);
                const Rect numeric{row.x + row.width - 54.0f * scale,
                                   row.y + 12.0f * scale, 48.0f * scale, 28.0f * scale};
                canvas.fill_rounded_rect(numeric, with_alpha(theme_.elevated, open_progress_), r);
                std::array<char, 48> num_buf{};
                canvas.text({numeric.x + 7.0f * scale, numeric.y + 7.5f * scale},
                            editing_number_ && active_setting_id_ == setting.id
                                ? std::string_view(edit_buffer_)
                                : number_text(value, num_buf),
                            10.5f * scale, ink, TextWeight::regular);
            } else if (setting.kind == modules::SettingKind::dropdown) {
                canvas.fill_rounded_rect(control, with_alpha(theme_.elevated, open_progress_), r);
                canvas.text({control.x + 10.0f * scale, control.y + 7.5f * scale},
                            std::get<std::string>(setting.value), 11.0f * scale, ink, TextWeight::regular);
            } else if (setting.kind == modules::SettingKind::keybind) {
                canvas.fill_rounded_rect(control, with_alpha(theme_.elevated, open_progress_), r);
                std::array<char, 48> kb_buf{};
                const bool cap = captured_keybind_id_ == setting.id;
                canvas.text({control.x + 10.0f * scale, control.y + 7.5f * scale},
                            cap ? std::string_view("Press a key...")
                                : number_text(std::get<modules::KeybindValue>(setting.value).key_code, kb_buf),
                            11.0f * scale, cap ? with_alpha(theme_.accent, open_progress_) : ink, TextWeight::regular);
            } else if (setting.kind == modules::SettingKind::text) {
                canvas.fill_rounded_rect(control, with_alpha(theme_.elevated, open_progress_), r);
                const auto& txt = editing_text_ && active_setting_id_ == setting.id
                    ? edit_buffer_ : std::get<std::string>(setting.value);
                canvas.text({control.x + 10.0f * scale, control.y + 7.5f * scale},
                            txt.empty() ? std::string_view("Empty") : std::string_view(txt),
                            11.0f * scale, ink, TextWeight::regular);
            } else if (setting.kind == modules::SettingKind::color) {
                const auto cv = std::get<modules::ColorValue>(setting.value);
                canvas.fill_rounded_rect(control, with_alpha(from_color_value(cv), open_progress_), r);
                canvas.stroke_rounded_rect(control, with_alpha(theme_.separator, open_progress_), r, 1.0f * scale);
            }
        }
        if (expanded_dropdown_id_ == setting.id && setting.kind == modules::SettingKind::dropdown) {
            const auto& options = std::get<modules::DropdownOptions>(setting.constraints).values;
            const float option_h = 28.0f * scale;
            const Rect option_area{row.x + row.width - 156.0f * scale, row.y + row.height,
                                   150.0f * scale, option_h * static_cast<float>(options.size())};
            draw_glass_surface(canvas, option_area,
                {theme_.elevated, theme_.separator, r, 1.0f * scale, open_progress_, true});
            for (std::size_t oi = 0; oi < options.size(); ++oi) {
                canvas.text({option_area.x + 10.0f * scale,
                             option_area.y + static_cast<float>(oi) * option_h + 7.5f * scale},
                            options[oi], 11.0f * scale, ink, TextWeight::regular);
            }
        }
        if (open_color_picker_id_ == setting.id && setting.kind == modules::SettingKind::color) {
            const float swatch_size = 20.0f * scale;
            const float start_x = row.x + row.width - 6.0f * scale -
                                  swatch_size * static_cast<float>(ui_color_swatches.size());
            const float start_y = row.y + row.height;
            for (std::size_t ci = 0; ci < ui_color_swatches.size(); ++ci) {
                const Rect swatch{start_x + static_cast<float>(ci) * swatch_size, start_y,
                                  swatch_size - 3.0f * scale, swatch_size - 3.0f * scale};
                canvas.fill_rounded_rect(swatch, from_color_value(ui_color_swatches[ci]), 4.0f * scale);
                canvas.stroke_rounded_rect(swatch, with_alpha(theme_.separator, open_progress_), 4.0f * scale, 1.0f * scale);
            }
        }
        y += setting_row_height * scale;
        if (expanded_dropdown_id_ == setting.id && setting.kind == modules::SettingKind::dropdown) {
            y += 28.0f * scale *
                 static_cast<float>(std::get<modules::DropdownOptions>(setting.constraints).values.size());
        }
        if (open_color_picker_id_ == setting.id && setting.kind == modules::SettingKind::color)
            y += 25.0f * scale;
    }
    canvas.pop_clip();
    canvas.pop_clip();
}

void ClickGui::draw_module_settings(Canvas& canvas, const modules::ModuleRegistry& registry,
                                    const Layout& layout, Color ink) {
    const float scale = layout.scale;
    const auto* module = registry.find_module(selected_module_id_);
    if (module == nullptr) {
        canvas.text({layout.settings_list.x, layout.settings_list.y}, "Module unavailable.",
                    14.0f * scale, ink, TextWeight::regular);
        return;
    }
    const Rect back{layout.settings_list.x, layout.settings_list.y, 100.0f * scale, 34.0f * scale};
    canvas.fill_rounded_rect(back, with_alpha(theme_.elevated, open_progress_), 6.0f * scale);
    canvas.text({back.x + 10.0f * scale, back.y + 10.0f * scale}, "Back to modules",
                11.0f * scale, ink, TextWeight::regular);
    const Rect move_up{layout.settings_list.x + layout.settings_list.width - 162.0f * scale,
                       layout.settings_list.y, 72.0f * scale, 30.0f * scale};
    const Rect move_down{layout.settings_list.x + layout.settings_list.width - 82.0f * scale,
                         layout.settings_list.y, 82.0f * scale, 30.0f * scale};
    canvas.fill_rounded_rect(move_up, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
    canvas.fill_rounded_rect(move_down, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
    canvas.text({move_up.x + 17.0f * scale, move_up.y + 9.0f * scale}, "Move up",
                9.0f * scale, ink, TextWeight::regular);
    canvas.text({move_down.x + 14.0f * scale, move_down.y + 9.0f * scale}, "Move down",
                9.0f * scale, ink, TextWeight::regular);
    canvas.text({layout.settings_list.x, layout.settings_list.y + 51.0f * scale}, module->name,
                17.0f * scale, ink, TextWeight::semibold);
    canvas.text({layout.settings_list.x, layout.settings_list.y + 76.0f * scale}, module->description,
                11.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    if (module->availability != modules::ModuleAvailability::available) {
        canvas.text({layout.settings_list.x, layout.settings_list.y + 91.0f * scale},
                    module->availability == modules::ModuleAvailability::preview_only
                        ? "Preview only: no Minecraft game-data source is connected."
                        : "Not implemented in the standalone harness.",
                    9.0f * scale, with_alpha(theme_.accent, open_progress_), TextWeight::regular);
    }
    const Rect keybind_button{layout.settings_list.x + layout.settings_list.width - 172.0f * scale,
                              layout.settings_list.y + 48.0f * scale,
                              172.0f * scale, 31.0f * scale};
    canvas.fill_rounded_rect(keybind_button, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
    const std::string key_label = captured_module_keybind_id_ == module->id
        ? std::string("Press a key...")
        : format_keybind(module->keybind);
    canvas.text({keybind_button.x + 8.0f * scale, keybind_button.y + 9.0f * scale},
                key_label, 9.0f * scale, ink, TextWeight::regular);

    const Rect content{layout.settings_list.x, layout.settings_list.y + 98.0f * scale,
                       layout.settings_list.width,
                       std::max(0.0f, layout.settings_list.height - 98.0f * scale)};
    float y = content.y - module_settings_scroll_;
    canvas.push_clip(content);
    if (module->settings.empty()) {
        canvas.text({content.x + 4.0f * scale, content.y + 14.0f * scale},
                    module->availability == modules::ModuleAvailability::available
                        ? "No settings are available for this module."
                        : "Configuration is limited until a supported runtime implementation exists.",
                    11.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    }
    for (const auto& setting : module->settings) {
        const Rect row{layout.settings_list.x, y, layout.settings_list.width, 58.0f * scale};
        const bool dropdown_expanded = expanded_dropdown_id_ == setting.id &&
                                       setting.kind == modules::SettingKind::dropdown;
        const bool color_expanded = open_color_picker_id_ == setting.id &&
                                    setting.kind == modules::SettingKind::color;
        const float dropdown_height = dropdown_expanded
            ? 28.0f * scale * static_cast<float>(
                std::get<modules::DropdownOptions>(setting.constraints).values.size())
            : 0.0f;
        const float color_picker_height = color_expanded ? 25.0f * scale : 0.0f;
        const float item_height = 58.0f * scale + dropdown_height + color_picker_height;

        // Canvas clipping is still applied below, but cull fully off-screen settings too.
        // This keeps non-GPU/test canvases from doing work for controls the user cannot see.
        if (row.y + item_height > content.y && row.y < content.y + content.height) {
            draw_setting(canvas, setting, row, ink, dropdown_expanded || color_expanded);
        }
        y += setting_row_height * scale + dropdown_height + color_picker_height;
    }
    canvas.pop_clip();
    if (last_error_ != modules::RegistryError::none) {
        canvas.text({layout.settings_list.x, layout.settings_list.y + layout.settings_list.height - 16.0f * scale},
                    modules::error_message(last_error_), 10.0f * scale,
                    with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    }
    if (!captured_keybind_id_.empty()) {
        canvas.text({layout.settings_list.x + layout.settings_list.width - 180.0f * scale,
                     layout.settings_list.y + 54.0f * scale}, "Press a key to bind; Esc cancels.",
                    10.0f * scale, with_alpha(theme_.accent, open_progress_), TextWeight::regular);
    }
}

void ClickGui::draw_setting(Canvas& canvas, const modules::SettingDescriptor& setting, const Rect& row,
                            Color ink, bool expanded) {
    const float scale = row.height / 58.0f;
    canvas.fill_rounded_rect(row, with_alpha(theme_.surface, open_progress_), 6.0f * scale);
    canvas.text({row.x + 12.0f * scale, row.y + 11.0f * scale}, setting.label,
                12.0f * scale, ink, TextWeight::semibold);
    if (!setting.description.empty()) {
        canvas.text({row.x + 12.0f * scale, row.y + 33.0f * scale}, setting.description,
                    10.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    }
    if (setting.planned) {
        const Rect badge{row.x + row.width - 81.0f * scale, row.y + 15.0f * scale,
                         68.0f * scale, 27.0f * scale};
        canvas.fill_rounded_rect(badge, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
        canvas.text({badge.x + 9.0f * scale, badge.y + 8.0f * scale}, "Planned",
                    10.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        return;
    }

    const Rect control = setting_control(row, scale, 210.0f);
    switch (setting.kind) {
    case modules::SettingKind::toggle: {
        const bool enabled = std::get<bool>(setting.value);
        canvas.fill_rounded_rect(control, with_alpha(enabled ? theme_.accent : theme_.disabled, open_progress_),
                                 6.0f * scale);
        canvas.text({control.x + 12.0f * scale, control.y + 10.0f * scale},
                    enabled ? "On" : "Off", 11.0f * scale,
                    enabled ? contrast_ink(theme_.accent, open_progress_) : ink,
                    TextWeight::semibold);
        break;
    }
    case modules::SettingKind::slider: {
        const auto range = std::get<modules::SliderRange>(setting.constraints);
        const double value = std::get<double>(setting.value);
        const float fraction = range.maximum > range.minimum
            ? static_cast<float>((value - range.minimum) / (range.maximum - range.minimum))
            : 0.0f;
        const Rect track{control.x, row.y + row.height - 17.0f * scale, 136.0f * scale, 6.0f * scale};
        canvas.fill_rounded_rect(track, with_alpha(theme_.disabled, open_progress_), 3.0f * scale);
        canvas.fill_rounded_rect({track.x, track.y, track.width * fraction, track.height},
                                 with_alpha(theme_.accent, open_progress_), 3.0f * scale);
        canvas.fill_rounded_rect({track.x + track.width * fraction - 5.0f * scale,
                                  track.y - 4.0f * scale, 10.0f * scale, 14.0f * scale},
                                 with_alpha(theme_.text, open_progress_), 5.0f * scale);
        std::array<char, 48> buffer{};
        const auto value_label = editing_number_ && active_setting_id_ == setting.id
            ? std::string_view(edit_buffer_)
            : number_text(value, buffer, 2);
        const Rect numeric{row.x + row.width - 68.0f * scale, row.y + 12.0f * scale,
                           62.0f * scale, 32.0f * scale};
        canvas.fill_rounded_rect(numeric, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
        canvas.text({numeric.x + 5.0f * scale, numeric.y + 10.0f * scale}, value_label,
                    10.0f * scale, ink, TextWeight::regular);
        break;
    }
    case modules::SettingKind::dropdown: {
        const auto& selected = std::get<std::string>(setting.value);
        canvas.fill_rounded_rect(control, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
        canvas.text({control.x + 10.0f * scale, control.y + 10.0f * scale}, selected,
                    10.0f * scale, ink, TextWeight::regular);
        canvas.draw_icon(ResourceId::control_chevron_down,
                         {control.x + control.width - 25.0f * scale, control.y + 8.0f * scale,
                          16.0f * scale, 16.0f * scale}, ink);
        if (expanded && expanded_dropdown_id_ == setting.id) {
            const auto& options = std::get<modules::DropdownOptions>(setting.constraints).values;
            const float option_height = 28.0f * scale;
            for (std::size_t i = 0; i < options.size(); ++i) {
                const Rect option{row.x + row.width - 230.0f * scale,
                                  row.y + row.height + static_cast<float>(i) * option_height,
                                  210.0f * scale, option_height};
                canvas.fill_rounded_rect(option, with_alpha(theme_.elevated, open_progress_), 4.0f * scale);
                canvas.text({option.x + 9.0f * scale, option.y + 8.0f * scale}, options[i],
                            10.0f * scale, ink, TextWeight::regular);
            }
        }
        break;
    }
    case modules::SettingKind::keybind: {
        const auto keybind = std::get<modules::KeybindValue>(setting.value);
        const std::string label = captured_keybind_id_ == setting.id
            ? std::string("Press a key...")
            : format_keybind(keybind);
        canvas.fill_rounded_rect(control, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
        const bool keybind_icon = canvas.draw_icon(
            ResourceId::control_keybind,
            {control.x + 9.0f * scale, control.y + 8.0f * scale,
             17.0f * scale, 17.0f * scale}, with_alpha(theme_.muted, open_progress_));
        canvas.text({control.x + (keybind_icon ? 32.0f : 10.0f) * scale, control.y + 10.0f * scale}, label,
                    10.0f * scale, ink, TextWeight::regular);
        break;
    }
    case modules::SettingKind::color: {
        const auto value = std::get<modules::ColorValue>(setting.value);
        canvas.fill_rounded_rect(control, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
        canvas.draw_icon(ResourceId::control_palette,
                         {control.x + 9.0f * scale, control.y + 8.0f * scale,
                          17.0f * scale, 17.0f * scale}, with_alpha(theme_.muted, open_progress_));
        canvas.fill_rounded_rect({control.x + control.width - 34.0f * scale, control.y + 4.0f * scale,
                                  26.0f * scale, 24.0f * scale},
                                 with_alpha(from_color_value(value), open_progress_), 4.0f * scale);
        if (expanded && open_color_picker_id_ == setting.id) {
            const float swatch_size = 22.0f * scale;
            const float start_x = row.x + row.width - 8.0f * scale -
                                  swatch_size * static_cast<float>(ui_color_swatches.size());
            for (std::size_t i = 0; i < ui_color_swatches.size(); ++i) {
                canvas.fill_rounded_rect({start_x + static_cast<float>(i) * swatch_size,
                                          row.y + row.height, swatch_size - 3.0f * scale,
                                          swatch_size - 3.0f * scale},
                                         with_alpha(from_color_value(ui_color_swatches[i]), open_progress_),
                                         4.0f * scale);
            }
        }
        break;
    }
    case modules::SettingKind::text: {
        canvas.fill_rounded_rect(control, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
        const auto value = editing_text_ && active_setting_id_ == setting.id
            ? std::string_view(edit_buffer_) : std::string_view(std::get<std::string>(setting.value));
        const auto available = value.size() > 25 ? value.substr(value.size() - 25) : value;
        canvas.text({control.x + 10.0f * scale, control.y + 10.0f * scale}, available,
                    10.0f * scale, ink, TextWeight::regular);
        break;
    }
    }
}

void ClickGui::draw_hud_editor(Canvas& canvas, const modules::ModuleRegistry& registry,
                               const Layout& layout, Color ink, Viewport viewport) {
    const float scale = layout.scale;
    const float r = ui_radius * scale;
    const Rect preview = layout.hud_canvas;
    canvas.fill_rounded_rect(preview, with_alpha(theme_.surface, open_progress_), r);
    canvas.stroke_rounded_rect(preview, with_alpha(theme_.separator, open_progress_), r,
                               1.0f * scale);
    canvas.text({preview.x + 12.0f * scale, preview.y + 10.0f * scale},
                "Drag widgets to position; snap-to-grid and guides active.", 11.0f * scale,
                with_alpha(theme_.muted, open_progress_), TextWeight::regular);

    const auto preview_layout = make_hud_preview_layout(preview, scale, viewport);
    const auto bounds = preview_layout.bounds;
    const float preview_scale = preview_layout.scale;
    const Rect game_viewport{bounds.x, bounds.y, bounds.width, bounds.height};
    canvas.fill_rounded_rect(game_viewport, with_alpha({0, 0, 0, 255}, open_progress_), r);
    canvas.stroke_rounded_rect(game_viewport, with_alpha(theme_.separator, open_progress_),
                               r, 1.0f * scale);
    if (dragging_hud_ && hud_studio_.grid_spacing_pixels() > 0.0f) {
        const float step_x = std::max(16.0f * scale, hud_studio_.grid_spacing_pixels() * preview_scale * 2.0f);
        const float step_y = step_x;
        const Color grid_color = with_alpha({26, 26, 26, 255}, open_progress_);
        for (float gx = bounds.x + step_x; gx < bounds.x + bounds.width; gx += step_x) {
            canvas.line({gx, bounds.y}, {gx, bounds.y + bounds.height}, grid_color, 1.0f);
        }
        for (float gy = bounds.y + step_y; gy < bounds.y + bounds.height; gy += step_y) {
            canvas.line({bounds.x, gy}, {bounds.x + bounds.width, gy}, grid_color, 1.0f);
        }
    }

    const auto elements = hud_studio_.elements();
    if (elements.empty()) {
        canvas.text({preview.x + 18.0f * scale, preview.y + 80.0f * scale},
                    "No HUD elements are registered.", 13.0f * scale,
                    with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    } else {
        for (const auto& element : elements) {
            if (!element.visible || !element.enabled) continue;
            const auto element_rect = HudStudio::element_bounds(element, bounds);
            const Rect rect{element_rect.x, element_rect.y, element_rect.width, element_rect.height};
            const bool selected = hud_studio_.selected_id() == element.id;
            Color widget_color{255, 255, 255, 255};
            Color widget_background{0, 0, 0, 140};
            bool bg_enabled = true;
            if (const auto* color_setting = registry.find_setting(element.id, "color")) {
                if (const auto* value = std::get_if<modules::ColorValue>(&color_setting->value)) {
                    widget_color = from_color_value(*value);
                }
            }
            if (const auto* bg_toggle = registry.find_setting(element.id, "background-enabled")) {
                if (const auto* value = std::get_if<bool>(&bg_toggle->value)) {
                    bg_enabled = *value;
                }
            }
            if (const auto* background_setting = registry.find_setting(element.id, "background-color")) {
                if (const auto* value = std::get_if<modules::ColorValue>(&background_setting->value)) {
                    widget_background = from_color_value(*value);
                }
            }
            widget_color = with_alpha(widget_color, open_progress_ * element.opacity);
            const float widget_scale = preview_scale * element.scale;
            const float widget_r = 6.0f * widget_scale;

            if (element.id == "hud.keystrokes") {
                if (bg_enabled) {
                    canvas.fill_rounded_rect(
                        rect, with_alpha(widget_background, open_progress_ * element.opacity), widget_r);
                }
                const auto bool_opt = [&](std::string_view sid, bool fb) {
                    const auto* s = registry.find_setting(element.id, sid);
                    const auto* v = s ? std::get_if<bool>(&s->value) : nullptr;
                    return v ? *v : fb;
                };
                const bool show_mouse = bool_opt("show-mouse", true);
                const bool show_cps = bool_opt("show-cps", true);
                const bool show_space = bool_opt("show-space", true);
                const float pad = 4.0f * widget_scale;
                const float gap = 4.0f * widget_scale;
                const float inner_w = std::max(12.0f, rect.width - 2.0f * pad);
                const float cap = (inner_w - 2.0f * gap) / 3.0f;
                const float mouse_h = cap * 0.9f;
                const float space_h = cap * 0.78f;
                const float left = rect.x + pad;
                float cy = rect.y + pad;
                const auto draw_preview_cap = [&](float x, float y, float w, float h,
                                                  std::string_view label, bool pressed) {
                    const Color cbg = pressed
                        ? with_alpha({255, 255, 255, 255}, open_progress_ * element.opacity)
                        : with_alpha({0, 0, 0, 150}, open_progress_ * element.opacity);
                    const Color cfg = pressed
                        ? with_alpha({0, 0, 0, 255}, open_progress_ * element.opacity)
                        : widget_color;
                    canvas.fill_rounded_rect({x, y, w, h}, cbg, widget_r);
                    const TextStyle ks{std::max(7.0f, 10.5f * widget_scale), cfg, TextWeight::semibold, ui_font_family};
                    const auto m = canvas.measure_text(label, ks);
                    canvas.draw_text({x + (w - m.width) * 0.5f, y + (h - m.height) * 0.5f}, label, ks);
                };
                draw_preview_cap(left + cap + gap, cy, cap, cap, "W", false);
                cy += cap + gap;
                draw_preview_cap(left, cy, cap, cap, "A", false);
                draw_preview_cap(left + cap + gap, cy, cap, cap, "S", false);
                draw_preview_cap(left + 2.0f * (cap + gap), cy, cap, cap, "D", false);
                cy += cap + gap;
                if (show_mouse) {
                    const float mw = (inner_w - gap) * 0.5f;
                    draw_preview_cap(left, cy, mw, mouse_h, show_cps ? "LMB 0" : "LMB", false);
                    draw_preview_cap(left + mw + gap, cy, mw, mouse_h, show_cps ? "RMB 0" : "RMB", false);
                    cy += mouse_h + gap;
                }
                if (show_space) {
                    draw_preview_cap(left, cy, inner_w, space_h, "SPACE", false);
                }
            } else {
                if (bg_enabled) {
                    canvas.fill_rounded_rect(
                        rect, with_alpha(widget_background, open_progress_ * element.opacity), widget_r);
                }
                const auto preview_text = element.preview_text.empty()
                    ? std::string_view(element.label) : std::string_view(element.preview_text);
                TextStyle text_style{
                    13.0f * widget_scale,
                    widget_color,
                    TextWeight::semibold,
                    ui_font_family,
                    std::max(1.0f, rect.width - 2.0f * element.padding_x * widget_scale),
                    std::max(1.0f, rect.height - 2.0f * element.padding_y * widget_scale),
                    true
                };
                const auto metrics = canvas.measure_text(preview_text, text_style);
                if (metrics.width > 0.0f && metrics.height > 0.0f) {
                    const float baseline_y = rect.y + element.padding_y * widget_scale + metrics.baseline;
                    canvas.draw_text({rect.x + element.padding_x * widget_scale,
                                      baseline_y - metrics.baseline}, preview_text, text_style);
                }
            }
            if (selected) {
                canvas.stroke_rounded_rect(rect, with_alpha(theme_.accent, open_progress_),
                                           widget_r, 1.5f * scale);
                if (element.resizable) {
                    canvas.fill_rounded_rect({rect.x + rect.width - 10.0f * scale,
                                              rect.y + rect.height - 10.0f * scale,
                                              10.0f * scale, 10.0f * scale},
                                             with_alpha(theme_.accent, open_progress_), 2.0f * scale);
                }
            }
        }
    }

    const Rect sidebar = layout.hud_sidebar;
    canvas.fill_rounded_rect(sidebar, with_alpha(theme_.surface, open_progress_), 7.0f * scale);
    canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 14.0f * scale},
                "HUD Studio", 16.0f * scale, ink, TextWeight::semibold);
    canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 44.0f * scale},
                "Drag to position; scroll to scale.", 11.0f * scale,
                with_alpha(theme_.muted, open_progress_), TextWeight::regular);

    const auto selected_id = hud_studio_.selected_id();
    const HudElement* selected = nullptr;
    for (const auto& element : elements) {
        if (element.id == selected_id) {
            selected = &element;
            break;
        }
    }
    if (selected == nullptr) {
        canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 84.0f * scale},
                    "Select an element to edit.", 11.0f * scale,
                    with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    } else {
        std::array<char, 48> x_buffer{};
        std::array<char, 48> y_buffer{};
        std::array<char, 48> scale_buffer{};
        canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 82.0f * scale}, selected->label,
                    13.0f * scale, ink, TextWeight::semibold);
        canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 96.0f * scale}, "X",
                    10.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        canvas.text({sidebar.x + 65.0f * scale, sidebar.y + 96.0f * scale}, "Y",
                    10.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        canvas.text({sidebar.x + 116.0f * scale, sidebar.y + 96.0f * scale}, "Scale",
                    10.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 108.0f * scale},
                    number_text(selected->x, x_buffer) , 10.0f * scale,
                    with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        canvas.text({sidebar.x + 65.0f * scale, sidebar.y + 108.0f * scale},
                    number_text(selected->y, y_buffer), 10.0f * scale,
                    with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        canvas.text({sidebar.x + 116.0f * scale, sidebar.y + 108.0f * scale},
                    number_text(selected->scale, scale_buffer), 10.0f * scale,
                    with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    }

    const float button_y = sidebar.y + 118.0f * scale;
    const std::array<std::string_view, 3> labels{"Reset all", "Reset position", selected && selected->visible
                                                        ? "Hide element" : "Show element"};
    for (std::size_t i = 0; i < labels.size(); ++i) {
        const Rect button{sidebar.x + 12.0f * scale,
                          button_y + static_cast<float>(i) * 42.0f * scale,
                          sidebar.width - 24.0f * scale, 34.0f * scale};
        canvas.fill_rounded_rect(button, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
        const auto button_icon = i == 0 ? ResourceId::control_reset : ResourceId::control_eye;
        const bool icon_drawn = i != 1 && canvas.draw_icon(
            button_icon, {button.x + 9.0f * scale, button.y + 8.0f * scale,
                          17.0f * scale, 17.0f * scale},
            selected || i == 0 ? ink : with_alpha(theme_.muted, open_progress_));
        canvas.text({button.x + (icon_drawn ? 32.0f : 9.0f) * scale, button.y + 10.0f * scale}, labels[i],
                    11.0f * scale, selected || i == 0 ? ink : with_alpha(theme_.muted, open_progress_),
                    TextWeight::regular);
    }

    const HudElement* selected_for_controls = nullptr;
    for (const auto& element : elements) {
        if (element.id == selected_id) {
            selected_for_controls = &element;
            break;
        }
    }
    const Rect anchor_button{sidebar.x + 12.0f * scale,
                             sidebar.y + hud_anchor_control_y * scale,
                             sidebar.width - 24.0f * scale, 32.0f * scale};
    const Rect lock_button{sidebar.x + 12.0f * scale,
                           sidebar.y + hud_lock_control_y * scale,
                           sidebar.width - 24.0f * scale, 32.0f * scale};
    canvas.fill_rounded_rect(anchor_button,
        with_alpha(theme_.elevated, open_progress_ * (selected_for_controls ? 1.0f : 0.5f)),
        5.0f * scale);
    canvas.text({anchor_button.x + 10.0f * scale, anchor_button.y + 10.0f * scale},
                selected_for_controls ? anchor_label(selected_for_controls->anchor) : "Anchor: select an element",
                10.0f * scale, selected_for_controls ? ink : with_alpha(theme_.muted, open_progress_),
                TextWeight::regular);
    canvas.fill_rounded_rect(lock_button,
        with_alpha(selected_for_controls && selected_for_controls->locked
                       ? theme_.accent : theme_.elevated,
                   open_progress_ * (selected_for_controls ? 1.0f : 0.5f)),
        5.0f * scale);
    canvas.text({lock_button.x + 10.0f * scale, lock_button.y + 10.0f * scale},
                selected_for_controls && selected_for_controls->locked
                    ? "Unlock position" : "Lock position",
                11.0f * scale,
                selected_for_controls && selected_for_controls->locked
                    ? contrast_ink(theme_.accent, open_progress_)
                    : selected_for_controls ? ink : with_alpha(theme_.muted, open_progress_),
                TextWeight::regular);

    canvas.text({sidebar.x + 12.0f * scale, sidebar.y + hud_element_heading_y * scale}, "ELEMENTS",
                11.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::semibold);
    const Rect element_list{sidebar.x + 8.0f * scale,
                            sidebar.y + hud_element_list_y * scale,
                            sidebar.width - 16.0f * scale,
                            std::max(0.0f, sidebar.height -
                                hud_element_list_bottom_padding * scale)};
    canvas.push_clip(element_list);
    for (std::size_t i = 0; i < elements.size(); ++i) {
        const auto& element = elements[i];
        const Rect row{element_list.x,
                       element_list.y + static_cast<float>(i) * 26.0f * scale - hud_list_scroll_,
                       element_list.width, 24.0f * scale};
        if (row.y + row.height < element_list.y || row.y > element_list.y + element_list.height) continue;
        if (element.id == selected_id)
            canvas.fill_rounded_rect(row, with_alpha(theme_.elevated, open_progress_), 4.0f * scale);
        canvas.text({row.x + 7.0f * scale, row.y + 5.0f * scale}, element.label,
                    11.0f * scale, element.visible ? ink : with_alpha(theme_.muted, open_progress_),
                    TextWeight::regular);
        if (!element.visible) {
            canvas.text({row.x + row.width - 101.0f * scale, row.y + 6.0f * scale}, "Hidden",
                        9.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        }
        const Rect enabled_button{row.x + row.width - 48.0f * scale,
                                  row.y + 2.0f * scale, 42.0f * scale, 20.0f * scale};
        canvas.fill_rounded_rect(enabled_button,
            with_alpha(element.enabled ? theme_.accent : theme_.disabled, open_progress_),
            5.0f * scale);
        canvas.text({enabled_button.x + (element.enabled ? 11.0f : 8.0f) * scale,
                     enabled_button.y + 3.0f * scale},
                    element.enabled ? "ON" : "OFF", 9.0f * scale,
                    element.enabled ? contrast_ink(theme_.accent, open_progress_) : ink,
                    TextWeight::semibold);
    }
    canvas.pop_clip();

    const auto guides = hud_studio_.guides();
    if (guides.vertical) {
        const float x = bounds.x + guides.vertical_x * bounds.width;
        canvas.line({x, bounds.y}, {x, bounds.y + bounds.height}, with_alpha(theme_.accent, open_progress_),
                    1.0f * scale);
    }
    if (guides.horizontal) {
        const float y = bounds.y + guides.horizontal_y * bounds.height;
        canvas.line({bounds.x, y}, {bounds.x + bounds.width, y}, with_alpha(theme_.accent, open_progress_),
                    1.0f * scale);
    }
}

void ClickGui::draw_context_menu(Canvas& canvas, const modules::ModuleRegistry& registry,
                                 const Layout& layout) {
    if (!context_menu_open_) return;
    const auto* module = registry.find_module(context_module_id_);
    if (module == nullptr) return;

    std::array<ModuleContextItem, 4> items{};
    const auto item_count = module_context_items(*module, items);
    if (item_count == 0) return;
    const float scale = layout.scale;
    const Color ink = with_alpha(theme_.text, open_progress_);
    const auto bounds = context_menu_bounds(context_menu_x_, context_menu_y_,
        layout.viewport_width, layout.viewport_height, item_count, scale);
    draw_glass_surface(canvas, bounds,
        {theme_.background, theme_.separator,
         10.0f * scale, theme_.border_thickness * scale, open_progress_,
         theme_.border_enabled});

    const float row_height = 38.0f * scale;
    for (std::size_t i = 0; i < item_count; ++i) {
        const Rect row{bounds.x + 6.0f * scale,
                       bounds.y + 6.0f * scale + static_cast<float>(i) * row_height,
                       bounds.width - 12.0f * scale, row_height};
        const bool hovered = contains(row, pointer_x_, pointer_y_);
        if (hovered) {
            canvas.fill_rounded_rect(row, with_alpha(theme_.elevated, open_progress_), 6.0f * scale);
        }
        canvas.text({row.x + 12.0f * scale, row.y + 11.0f * scale}, items[i].label,
                    12.0f * scale, hovered ? ink : with_alpha(theme_.text, open_progress_),
                    hovered ? TextWeight::semibold : TextWeight::regular);
        const float indicator_x = row.x + row.width - 23.0f * scale;
        switch (items[i].action) {
        case ModuleContextAction::toggle:
            canvas.fill_rounded_rect({indicator_x, row.y + 12.0f * scale,
                                      8.0f * scale, 8.0f * scale},
                with_alpha(module->enabled ? theme_.accent : theme_.disabled, open_progress_),
                4.0f * scale);
            break;
        case ModuleContextAction::open_settings:
            canvas.draw_icon(ResourceId::nav_settings,
                {indicator_x - 2.0f * scale, row.y + 9.0f * scale,
                 15.0f * scale, 15.0f * scale}, with_alpha(theme_.muted, open_progress_));
            break;
        case ModuleContextAction::favorite:
            canvas.text({indicator_x - 2.0f * scale, row.y + 9.0f * scale},
                        module->favorite ? "*" : "+", 15.0f * scale,
                        with_alpha(theme_.accent, open_progress_), TextWeight::semibold);
            break;
        case ModuleContextAction::toggle_visibility:
            canvas.text({indicator_x - 2.0f * scale, row.y + 10.0f * scale},
                        module->visible ? "ON" : "OFF", 9.0f * scale,
                        with_alpha(module->visible ? theme_.accent : theme_.muted, open_progress_),
                        TextWeight::semibold);
            break;
        }
    }
}

void ClickGui::draw_profiles(Canvas& canvas, const Layout& layout, Color ink) {
    const float scale = layout.scale;
    const float radius = ui_radius * scale;
    const Rect area = layout.settings_list;
    canvas.text({area.x, area.y}, "Profiles", 17.0f * scale, ink, TextWeight::semibold);
    canvas.text({area.x, area.y + 27.0f * scale},
                "Save or restore module and interface configurations.",
                12.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);

    canvas.fill_rounded_rect(layout.profile_save_button,
                             with_alpha(theme_.accent, open_progress_), radius);
    canvas.text({layout.profile_save_button.x + 14.0f * scale,
                 layout.profile_save_button.y + 11.0f * scale},
                "Save new profile", 12.0f * scale,
                contrast_ink(theme_.accent, open_progress_), TextWeight::semibold);
    canvas.fill_rounded_rect(layout.profile_reset_button,
                             with_alpha(theme_.surface, open_progress_), radius);
    canvas.text({layout.profile_reset_button.x + 14.0f * scale,
                 layout.profile_reset_button.y + 11.0f * scale},
                "Reset defaults", 12.0f * scale, ink, TextWeight::regular);

    if (available_profiles_.empty()) {
        canvas.text({layout.profile_list.x, layout.profile_list.y + 8.0f * scale},
                    "No saved profiles are available.", 12.0f * scale,
                    with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        return;
    }

    constexpr float row_height = 56.0f;
    constexpr float row_gap = 8.0f;
    canvas.push_clip(layout.profile_list);
    for (std::size_t i = 0; i < available_profiles_.size(); ++i) {
        const Rect row{layout.profile_list.x,
                       layout.profile_list.y + static_cast<float>(i) *
                           (row_height + row_gap) * scale,
                       layout.profile_list.width, row_height * scale};
        if (row.y > layout.profile_list.y + layout.profile_list.height) break;
        draw_glass_surface(canvas, row,
            {theme_.surface, theme_.separator, radius,
             theme_.border_thickness * scale, open_progress_, true});
        canvas.draw_text({row.x + 14.0f * scale, row.y + 18.0f * scale},
                         available_profiles_[i],
                         {13.0f * scale, ink, TextWeight::semibold, ui_font_family,
                          std::max(40.0f, row.width - 132.0f * scale), 20.0f * scale, false});
        canvas.text({row.x + row.width - 76.0f * scale, row.y + 19.0f * scale},
                    "LOAD", 10.5f * scale, with_alpha(theme_.accent, open_progress_),
                    TextWeight::semibold);
    }
    canvas.pop_clip();
}

void ClickGui::draw_global_settings(Canvas& canvas, const Layout& layout, Color ink) {
    const float scale = layout.scale;
    const float r = ui_radius * scale;
    const auto controls = make_settings_layout(layout.settings_list, scale);
    const auto draw_tab = [&](Rect rect, std::string_view label, bool active) {
        canvas.text({rect.x + 14.0f * scale, rect.y + 10.0f * scale}, label,
                    12.5f * scale, active ? ink : with_alpha(theme_.muted, open_progress_),
                    active ? TextWeight::semibold : TextWeight::regular);
        if (active) {
            canvas.line({rect.x + 10.0f * scale, rect.y + rect.height - 1.0f * scale},
                        {rect.x + rect.width - 10.0f * scale, rect.y + rect.height - 1.0f * scale},
                        with_alpha(theme_.accent, open_progress_), 2.0f * scale);
        }
    };
    draw_tab(controls.appearance_tab, "Appearance", settings_page_ == SettingsPage::appearance);
    draw_tab(controls.interface_tab, "Interface", settings_page_ == SettingsPage::interface);
    canvas.fill_rounded_rect(controls.reset_theme, with_alpha(theme_.elevated, open_progress_), r);
    canvas.text({controls.reset_theme.x + 12.0f * scale, controls.reset_theme.y + 10.0f * scale},
                "Reset appearance", 11.0f * scale, ink, TextWeight::regular);
    canvas.text({layout.settings_list.x, layout.settings_list.y + 42.0f * scale},
                settings_page_ == SettingsPage::appearance
                    ? "High-contrast pure black theme; each HUD widget keeps its own settings."
                    : "Motion, UI scale, keybinds, frame pacing, and module order.",
                12.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);

    const float row_y = layout.settings_list.y + 72.0f * scale;
    const float row_stride = 48.0f * scale;
    const float row_height = 42.0f * scale;
    const auto draw_row = [&](std::size_t index, std::string_view label) {
        const Rect row{layout.settings_list.x, row_y + static_cast<float>(index) * row_stride,
                       layout.settings_list.width, row_height};
        draw_glass_surface(canvas, row,
            {theme_.surface, theme_.separator,
             r, theme_.border_thickness * scale, open_progress_,
             theme_.border_enabled});
        canvas.text({row.x + 14.0f * scale, row.y + 13.0f * scale}, label,
                    13.0f * scale, ink, TextWeight::semibold);
    };
    const auto draw_slider = [&](Rect track, float value, float minimum, float maximum) {
        const float fraction = maximum > minimum
            ? std::clamp((value - minimum) / (maximum - minimum), 0.0f, 1.0f) : 0.0f;
        canvas.fill_rounded_rect(track, with_alpha(theme_.disabled, open_progress_), 3.0f * scale);
        canvas.fill_rounded_rect({track.x, track.y, track.width * fraction, track.height},
                                 with_alpha(theme_.accent, open_progress_), 3.0f * scale);
        canvas.fill_rounded_rect({track.x + track.width * fraction - 5.0f * scale,
                                  track.y - 4.0f * scale, 10.0f * scale, 14.0f * scale},
                                 with_alpha(theme_.text, open_progress_), 5.0f * scale);
    };
    const auto draw_slider_value = [&](Rect track, float value, int precision, std::string_view suffix) {
        std::array<char, 48> buffer{};
        const auto text = number_text(value, buffer, precision);
        canvas.text({track.x + track.width + 10.0f * scale, track.y - 5.0f * scale},
                    text, 11.0f * scale, ink, TextWeight::regular);
        if (!suffix.empty()) {
            const auto metrics = canvas.measure_text(text, {11.0f * scale, ink, TextWeight::regular});
            canvas.text({track.x + track.width + 13.0f * scale + metrics.width,
                         track.y - 5.0f * scale}, suffix, 10.0f * scale,
                        with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        }
    };

    if (settings_page_ == SettingsPage::appearance) {
        constexpr std::array<std::string_view, 3> labels{
            "Panel opacity", "Corner radius", "Border and weight"
        };
        for (std::size_t i = 0; i < labels.size(); ++i) draw_row(i, labels[i]);

        draw_slider(controls.background_opacity_track, theme_.background_opacity, 0.55f, 1.0f);
        draw_slider_value(controls.background_opacity_track, theme_.background_opacity * 100.0f, 0, "%");
        draw_slider(controls.corner_radius_track, theme_.corner_radius, 4.0f, 24.0f);
        draw_slider_value(controls.corner_radius_track, theme_.corner_radius, 0, "px");
        canvas.fill_rounded_rect(controls.border_toggle,
            with_alpha(theme_.border_enabled ? theme_.accent : theme_.disabled, open_progress_), r);
        canvas.text({controls.border_toggle.x + 12.0f * scale,
                     controls.border_toggle.y + 10.0f * scale},
                    theme_.border_enabled ? "Enabled" : "Disabled",
                    11.0f * scale,
                    theme_.border_enabled ? contrast_ink(theme_.accent, open_progress_) : ink,
                    TextWeight::regular);
        canvas.text({controls.border_thickness_track.x - 42.0f * scale,
                     controls.border_thickness_track.y - 5.0f * scale},
                    "Weight", 11.0f * scale, with_alpha(theme_.muted, open_progress_),
                    TextWeight::regular);
        draw_slider(controls.border_thickness_track, theme_.border_thickness, 0.5f, 2.5f);
        draw_slider_value(controls.border_thickness_track, theme_.border_thickness, 1, "px");
    } else {
        constexpr std::array<std::string_view, 5> labels{
            "Motion", "UI scale", "Menu keybind", "Frame pacing",
            "Module order / emote wheel"
        };
        for (std::size_t i = 0; i < labels.size(); ++i) draw_row(i, labels[i]);
        canvas.fill_rounded_rect(controls.animation_toggle,
            with_alpha(animations_enabled_ ? theme_.accent : theme_.disabled, open_progress_), r);
        canvas.text({controls.animation_toggle.x + 12.0f * scale,
                     controls.animation_toggle.y + 10.0f * scale},
                    animations_enabled_ ? "Enabled" : "Disabled",
                    11.0f * scale,
                    animations_enabled_ ? contrast_ink(theme_.accent, open_progress_) : ink,
                    TextWeight::regular);
        canvas.fill_rounded_rect(controls.scale_down, with_alpha(theme_.elevated, open_progress_), r);
        canvas.fill_rounded_rect(controls.scale_up, with_alpha(theme_.elevated, open_progress_), r);
        canvas.text({controls.scale_down.x + 18.0f * scale, controls.scale_down.y + 9.0f * scale},
                    "-", 14.0f * scale, ink, TextWeight::semibold);
        canvas.text({controls.scale_up.x + 18.0f * scale, controls.scale_up.y + 9.0f * scale},
                    "+", 14.0f * scale, ink, TextWeight::semibold);
        std::array<char, 48> scale_buffer{};
        canvas.text({controls.scale_up.x + 58.0f * scale, controls.scale_up.y + 10.0f * scale},
                    number_text(ui_scale_, scale_buffer, 2), 11.0f * scale, ink, TextWeight::regular);
        canvas.fill_rounded_rect(controls.keybind_button, with_alpha(theme_.elevated, open_progress_), r);
        std::array<char, 48> key_buffer{};
        const std::string key_label = capturing_gui_keybind_
            ? std::string("Press a key...")
            : std::string(key_code_name(gui_toggle_key_, key_buffer));
        canvas.text({controls.keybind_button.x + 12.0f * scale, controls.keybind_button.y + 10.0f * scale},
                    key_label, 11.0f * scale, ink, TextWeight::regular);
        canvas.fill_rounded_rect(controls.vsync_button,
            with_alpha(vsync_enabled_ ? theme_.accent : theme_.elevated, open_progress_), r);
        canvas.text({controls.vsync_button.x + 8.0f * scale, controls.vsync_button.y + 10.0f * scale},
                    vsync_enabled_ ? "VSync on" : "VSync off",
                    10.0f * scale,
                    vsync_enabled_ ? contrast_ink(theme_.accent, open_progress_) : ink,
                    TextWeight::regular);
        canvas.fill_rounded_rect(controls.frame_limit_button,
                                 with_alpha(theme_.elevated, open_progress_), r);
        std::array<char, 48> limit_buffer{};
        canvas.text({controls.frame_limit_button.x + 9.0f * scale,
                     controls.frame_limit_button.y + 10.0f * scale},
                    frame_limit_ == 0 ? std::string_view("Uncapped")
                                      : number_text(frame_limit_, limit_buffer),
                    10.0f * scale, ink, TextWeight::regular);
        if (frame_limit_ != 0) {
            canvas.text({controls.frame_limit_button.x + 48.0f * scale,
                         controls.frame_limit_button.y + 10.0f * scale},
                        "FPS", 9.0f * scale, ink, TextWeight::regular);
        }
        canvas.fill_rounded_rect(controls.favorites_first_button,
            with_alpha(theme_.elevated, open_progress_), r);
        canvas.text({controls.favorites_first_button.x + 8.0f * scale,
                     controls.favorites_first_button.y + 10.0f * scale},
                    "Favorites first", 9.0f * scale, ink, TextWeight::regular);
        canvas.fill_rounded_rect(controls.emote_keybind_button,
            with_alpha(theme_.elevated, open_progress_), r);
        std::array<char, 48> emote_key_buffer{};
        const std::string emote_key_label = capturing_emote_keybind_
            ? std::string("Press a key...")
            : std::string(key_code_name(emote_wheel_key_, emote_key_buffer));
        canvas.text({controls.emote_keybind_button.x + 8.0f * scale,
                     controls.emote_keybind_button.y + 10.0f * scale},
                    emote_key_label, 10.0f * scale, ink, TextWeight::regular);
        canvas.fill_rounded_rect(controls.emote_mode_button,
            with_alpha(theme_.elevated, open_progress_), r);
        canvas.text({controls.emote_mode_button.x + 8.0f * scale,
                     controls.emote_mode_button.y + 10.0f * scale},
                    emote_wheel_hold_to_open_ ? "Hold" : "Toggle",
                    10.0f * scale, ink, TextWeight::regular);
        if (capturing_gui_keybind_) {
            canvas.text({layout.settings_list.x, row_y + row_stride * 6.0f},
                        "Press a key to bind; Escape cancels.", 11.0f * scale,
                        with_alpha(theme_.accent, open_progress_), TextWeight::regular);
        } else {
            canvas.text({layout.settings_list.x, row_y + row_stride * 6.0f},
                        "Ctrl+Shift+S saves a profile; Ctrl+Shift+O loads one.",
                        11.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        }
    }
}

} // namespace aqua::ui
