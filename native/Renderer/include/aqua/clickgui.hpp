#pragma once

#include "aqua/hud_studio.hpp"
#include "aqua/input_event.hpp"
#include "aqua/module_registry.hpp"
#include "aqua/resource_catalog.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace aqua::ui {

struct Point {
    float x{};
    float y{};
};

struct Rect {
    float x{};
    float y{};
    float width{};
    float height{};
};

struct Color {
    std::uint8_t red{};
    std::uint8_t green{};
    std::uint8_t blue{};
    std::uint8_t alpha{255};
};

enum class TextWeight {
    regular,
    semibold
};

inline constexpr std::string_view ui_font_family = "Inter";

// Text smaller than this is hard to read at 1280x720 and 1920x1080. Every
// ClickGui text request is raised to at least this size (scaled with the UI).
inline constexpr float ui_min_font_size = 12.5f;
// Body text used by HUD widgets and menu copy.
inline constexpr float ui_body_font_size = 14.0f;
// Slightly larger default so the menu and widgets are readable without zoom.
inline constexpr float ui_default_scale = 1.1f;

// Muted palette for the pure black theme. Every swatch keeps at least 4.5:1
// contrast against black, and none of them is a bright/neon accent.
inline constexpr std::array<modules::ColorValue, 8> ui_color_swatches{{
    {240, 240, 244, 255}, {104, 162, 176, 255}, {204, 122, 122, 255}, {196, 150, 92, 255},
    {190, 178, 96, 255},  {108, 166, 132, 255}, {150, 126, 190, 255}, {138, 142, 150, 255}
}};

struct TextStyle {
    float size{};
    Color color{};
    TextWeight weight{TextWeight::regular};
    std::string_view family{ui_font_family};
    float max_width{4096.0f};
    float max_height{4096.0f};
    bool wrap{};
};

struct TextMetrics {
    float width{};
    float height{};
    float baseline{};
};

class Canvas {
public:
    virtual ~Canvas() = default;
    virtual void fill_rounded_rect(Rect rect, Color color, float radius) = 0;
    virtual void stroke_rounded_rect(Rect rect, Color color, float radius, float thickness) = 0;
    virtual void line(Point from, Point to, Color color, float thickness) = 0;
    virtual void draw_text(Point origin, std::string_view value, const TextStyle& style) = 0;
    virtual TextMetrics measure_text(std::string_view value, const TextStyle& style) = 0;
    virtual bool draw_image(ResourceId, Rect, ImageFit, float) {
        return false;
    }
    virtual bool draw_image_file(const std::filesystem::path&, Rect, ImageFit, float) {
        return false;
    }
    virtual bool draw_icon(ResourceId, Rect, Color) {
        return false;
    }
    virtual void draw_frost_backdrop(Rect, float, float) {}
    virtual void push_clip(Rect rect) = 0;
    virtual void pop_clip() = 0;

    void text(Point origin, std::string_view value, float size, Color color, TextWeight weight) {
        draw_text(origin, value, {size, color, weight, ui_font_family});
    }
};

struct Viewport {
    float width{};
    float height{};
    float user_scale{1.0f};
};

enum class Screen {
    modules,
    module_settings,
    hud_editor,
    profiles,
    settings
};

enum class GrainTexture {
    standard,
    soft
};

struct Theme {
    Color background{0, 0, 0, 255};
    Color surface{0, 0, 0, 255};
    Color elevated{0, 0, 0, 255};
    Color separator{34, 34, 34, 255};
    Color accent{104, 162, 176, 255};
    Color text{255, 255, 255, 255};
    Color muted{161, 161, 170, 255};
    Color disabled{63, 63, 70, 255};
    float grain_opacity{};
    float background_opacity{1.0f};
    float corner_radius{6.0f};
    float border_thickness{1.0f};
    bool border_enabled{true};
    bool frost_enabled{false};
    GrainTexture grain_texture{GrainTexture::soft};
};

enum class SettingsPage {
    appearance,
    interface
};

class ClickGui {
public:
    explicit ClickGui(Theme theme = {});

    void open() noexcept;
    void close() noexcept;
    bool target_visible() const noexcept { return target_visible_; }
    bool render_active() const noexcept { return target_visible_ || open_progress_ >= 0.002f; }
    float grain_opacity() const noexcept { return theme_.grain_opacity; }
    GrainTexture grain_texture() const noexcept { return theme_.grain_texture; }
    bool set_grain_opacity(float opacity) noexcept;
    void set_grain_texture(GrainTexture texture) noexcept { theme_.grain_texture = texture; }
    const Theme& theme() const noexcept { return theme_; }
    void set_theme(Theme theme) noexcept;
    bool set_background_opacity(float opacity) noexcept;
    bool set_corner_radius(float radius) noexcept;
    bool set_border_thickness(float thickness) noexcept;
    void set_border_enabled(bool enabled) noexcept { theme_.border_enabled = enabled; }
    bool frost_enabled() const noexcept { return theme_.frost_enabled; }
    void set_frost_enabled(bool enabled) noexcept { theme_.frost_enabled = enabled; }
    void set_player_name(std::string name) { player_name_ = std::move(name); }
    std::string_view player_name() const noexcept {
        return player_name_.empty() ? std::string_view("Player") : std::string_view(player_name_);
    }
    void push_toast(std::string_view title, std::string_view detail = {});
    enum class ProfileCommand {
        none,
        save_new,
        load_named,
        reset_defaults
    };
    void set_available_profiles(std::vector<std::string> names) {
        available_profiles_ = std::move(names);
    }
    bool take_profile_command(ProfileCommand& command, std::string& name);
    void set_measured_frame_time_ms(float ms) noexcept { measured_frame_time_ms_ = ms; }
    float measured_frame_time_ms() const noexcept { return measured_frame_time_ms_; }
    void set_accent_color(Color color) noexcept { theme_.accent = color; }
    void set_background_color(Color color) noexcept { theme_.background = color; }
    void set_text_color(Color color) noexcept { theme_.text = color; }
    void reset_theme() noexcept;
    float ui_scale() const noexcept { return ui_scale_; }
    void set_ui_scale(float scale) noexcept;
    bool animations_enabled() const noexcept { return animations_enabled_; }
    bool animations_active() const noexcept { return animations_enabled_ && !system_reduced_motion_; }
    void set_animations_enabled(bool enabled) noexcept { animations_enabled_ = enabled; }
    void set_system_reduced_motion(bool reduced) noexcept { system_reduced_motion_ = reduced; }
    bool vsync_enabled() const noexcept { return vsync_enabled_; }
    void set_vsync_enabled(bool enabled) noexcept { vsync_enabled_ = enabled; }
    std::uint32_t frame_limit() const noexcept { return frame_limit_; }
    bool set_frame_limit(std::uint32_t frames_per_second) noexcept;
    std::uint32_t gui_toggle_key() const noexcept { return gui_toggle_key_; }
    void set_gui_toggle_key(std::uint32_t key_code) noexcept;
    std::uint32_t emote_wheel_key() const noexcept { return emote_wheel_key_; }
    void set_emote_wheel_key(std::uint32_t key_code) noexcept;
    bool emote_wheel_hold_to_open() const noexcept { return emote_wheel_hold_to_open_; }
    void set_emote_wheel_hold_to_open(bool enabled) noexcept {
        emote_wheel_hold_to_open_ = enabled;
    }
    bool rickroll_enabled() const noexcept { return rickroll_enabled_; }
    void set_rickroll_enabled(bool enabled) noexcept { rickroll_enabled_ = enabled; }
    bool take_rickroll_open_request() noexcept {
        const bool requested = rickroll_open_requested_;
        rickroll_open_requested_ = false;
        return requested;
    }
    void set_rickroll_open_failed(bool failed) noexcept { rickroll_open_failed_ = failed; }
    Screen screen() const noexcept { return screen_; }
    std::string_view search_query() const noexcept { return search_query_; }
    std::string_view category_filter() const noexcept { return category_filter_; }
    std::string_view selected_module_id() const noexcept { return selected_module_id_; }
    bool capturing_keybind() const noexcept {
        return capturing_gui_keybind_ || capturing_emote_keybind_ ||
            !captured_module_keybind_id_.empty() || !captured_keybind_id_.empty();
    }
    bool context_menu_open() const noexcept { return context_menu_open_; }
    modules::RegistryError last_error() const noexcept { return last_error_; }
    HudStudio& hud_studio() noexcept { return hud_studio_; }
    const HudStudio& hud_studio() const noexcept { return hud_studio_; }

    bool handle_event(const input::Event& event, modules::ModuleRegistry& registry, Viewport viewport);
    void render(Canvas& canvas, const modules::ModuleRegistry& registry, Viewport viewport, float delta_seconds);

private:
    struct Layout;
    struct ToastSlot {
        std::array<char, 64> title{};
        std::array<char, 96> detail{};
        float remaining_seconds{};
        float progress{};
        bool active{};
    };
    struct ModuleAnimation {
        float toggle_progress{};
        float hover_progress{};
        bool toggle_initialized{};
    };
    enum class GlobalSlider {
        none,
        background_opacity,
        corner_radius,
        border_thickness,
        grain_opacity
    };

    Layout make_layout(Viewport viewport) const noexcept;
    void handle_pointer_down(const input::Event& event, modules::ModuleRegistry& registry, const Layout& layout);
    void handle_pointer_move(const input::Event& event, modules::ModuleRegistry& registry, const Layout& layout);
    void handle_key(const input::Event& event, modules::ModuleRegistry& registry);
    void draw_modules(Canvas& canvas, const modules::ModuleRegistry& registry, const Layout& layout, Color ink);
    void draw_module_settings(Canvas& canvas, const modules::ModuleRegistry& registry, const Layout& layout, Color ink);
    void draw_hud_editor(Canvas& canvas, const modules::ModuleRegistry& registry,
                         const Layout& layout, Color ink, Viewport viewport);
    void draw_global_settings(Canvas& canvas, const Layout& layout, Color ink);
    void draw_profiles(Canvas& canvas, const Layout& layout, Color ink);
    void draw_toasts(Canvas& canvas, Viewport viewport, Color ink);
    void draw_context_menu(Canvas& canvas, const modules::ModuleRegistry& registry,
                           const Layout& layout);
    void draw_setting(Canvas& canvas, const modules::SettingDescriptor& setting, const Rect& row,
                      Color ink, bool expanded);
    void set_slider_value(modules::ModuleRegistry& registry, float pointer_x);
    bool matches_filter(const modules::ModuleDescriptor& module) const noexcept;
    bool is_category_first(std::span<const modules::ModuleDescriptor> modules, std::size_t index) const noexcept;
    static bool contains_case_insensitive(std::string_view text, std::string_view query) noexcept;
    static Color with_alpha(Color color, float opacity) noexcept;

    Theme theme_;
    HudStudio hud_studio_;
    Screen screen_{Screen::modules};
    SettingsPage settings_page_{SettingsPage::appearance};
    std::string search_query_;
    std::string category_filter_;
    std::string selected_module_id_;
    std::string drawer_module_id_;
    std::string active_setting_id_;
    std::string edit_buffer_;
    std::string expanded_dropdown_id_;
    std::string open_color_picker_id_;
    std::string captured_keybind_id_;
    std::string captured_module_keybind_id_;
    std::string context_module_id_;
    float scroll_offset_{};
    float module_settings_scroll_{};
    float hud_list_scroll_{};
    float open_progress_{};
    float pointer_x_{};
    float pointer_y_{};
    float context_menu_x_{};
    float context_menu_y_{};
    float slider_start_x_{};
    float slider_end_x_{};
    bool target_visible_{};
    bool search_focused_{};
    bool dragging_slider_{};
    GlobalSlider dragging_global_slider_{GlobalSlider::none};
    bool editing_number_{};
    bool editing_text_{};
    bool dragging_hud_{};
    bool resizing_hud_{};
    bool capturing_gui_keybind_{};
    bool capturing_emote_keybind_{};
    bool context_menu_open_{};
    bool animations_enabled_{true};
    bool system_reduced_motion_{};
    bool vsync_enabled_{true};
    float ui_scale_{ui_default_scale};
    std::uint32_t frame_limit_{};
    std::uint32_t gui_toggle_key_{0xA1};
    std::uint32_t emote_wheel_key_{'U'};
    bool emote_wheel_hold_to_open_{true};
    bool rickroll_enabled_{};
    bool rickroll_open_requested_{};
    bool rickroll_open_failed_{};
    modules::RegistryError last_error_{modules::RegistryError::none};
    float tab_indicator_x_{};
    float tab_indicator_width_{};
    bool tab_indicator_initialized_{};
    float drawer_progress_{};
    std::unordered_map<std::string, ModuleAnimation> module_animations_;
    std::array<ToastSlot, 4> toasts_{};
    std::string player_name_;
    std::vector<std::string> available_profiles_;
    ProfileCommand pending_profile_command_{ProfileCommand::none};
    std::string pending_profile_name_;
    float measured_frame_time_ms_{};
};

} // namespace aqua::ui
