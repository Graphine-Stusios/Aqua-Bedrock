#pragma once

#include "aqua/hud_studio.hpp"
#include "aqua/input_event.hpp"
#include "aqua/module_registry.hpp"
#include "aqua/resource_catalog.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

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

inline constexpr std::string_view ui_font_family = "Segoe UI";

struct TextStyle {
    float size{};
    Color color{};
    TextWeight weight{TextWeight::regular};
    std::string_view family{ui_font_family};
};

class Canvas {
public:
    virtual ~Canvas() = default;
    virtual void fill_rounded_rect(Rect rect, Color color, float radius) = 0;
    virtual void stroke_rounded_rect(Rect rect, Color color, float radius, float thickness) = 0;
    virtual void line(Point from, Point to, Color color, float thickness) = 0;
    virtual void draw_text(Point origin, std::string_view value, const TextStyle& style) = 0;
    virtual bool draw_image(ResourceId, Rect, ImageFit, float) {
        return false;
    }
    virtual bool draw_icon(ResourceId, Rect, Color) {
        return false;
    }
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
    settings
};

enum class GrainTexture {
    standard,
    soft
};

struct Theme {
    Color background{20, 20, 23};
    Color surface{28, 28, 33};
    Color elevated{37, 37, 43};
    Color separator{53, 53, 61};
    Color accent{43, 118, 251};
    Color text{243, 243, 246};
    Color muted{151, 151, 160};
    Color disabled{83, 83, 92};
    float grain_opacity{0.025f};
    GrainTexture grain_texture{GrainTexture::soft};
};

class ClickGui {
public:
    explicit ClickGui(Theme theme = {});

    void open() noexcept;
    void close() noexcept;
    bool target_visible() const noexcept { return target_visible_; }
    float grain_opacity() const noexcept { return theme_.grain_opacity; }
    GrainTexture grain_texture() const noexcept { return theme_.grain_texture; }
    bool set_grain_opacity(float opacity) noexcept;
    void set_grain_texture(GrainTexture texture) noexcept { theme_.grain_texture = texture; }
    float ui_scale() const noexcept { return ui_scale_; }
    void set_ui_scale(float scale) noexcept;
    bool animations_enabled() const noexcept { return animations_enabled_; }
    void set_animations_enabled(bool enabled) noexcept { animations_enabled_ = enabled; }
    std::uint32_t gui_toggle_key() const noexcept { return gui_toggle_key_; }
    void set_gui_toggle_key(std::uint32_t key_code) noexcept;
    Screen screen() const noexcept { return screen_; }
    std::string_view search_query() const noexcept { return search_query_; }
    std::string_view category_filter() const noexcept { return category_filter_; }
    std::string_view selected_module_id() const noexcept { return selected_module_id_; }
    bool capturing_keybind() const noexcept {
        return capturing_gui_keybind_ || !captured_module_keybind_id_.empty() || !captured_keybind_id_.empty();
    }
    modules::RegistryError last_error() const noexcept { return last_error_; }
    HudStudio& hud_studio() noexcept { return hud_studio_; }
    const HudStudio& hud_studio() const noexcept { return hud_studio_; }

    bool handle_event(const input::Event& event, modules::ModuleRegistry& registry, Viewport viewport);
    void render(Canvas& canvas, const modules::ModuleRegistry& registry, Viewport viewport, float delta_seconds);

private:
    struct Layout;

    Layout make_layout(Viewport viewport) const noexcept;
    void handle_pointer_down(const input::Event& event, modules::ModuleRegistry& registry, const Layout& layout);
    void handle_pointer_move(const input::Event& event, modules::ModuleRegistry& registry, const Layout& layout);
    void handle_key(const input::Event& event, modules::ModuleRegistry& registry);
    void draw_modules(Canvas& canvas, const modules::ModuleRegistry& registry, const Layout& layout, Color ink);
    void draw_module_settings(Canvas& canvas, const modules::ModuleRegistry& registry, const Layout& layout, Color ink);
    void draw_hud_editor(Canvas& canvas, const Layout& layout, Color ink);
    void draw_global_settings(Canvas& canvas, const Layout& layout, Color ink);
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
    std::string search_query_;
    std::string category_filter_;
    std::string selected_module_id_;
    std::string active_setting_id_;
    std::string edit_buffer_;
    std::string expanded_dropdown_id_;
    std::string open_color_picker_id_;
    std::string captured_keybind_id_;
    std::string captured_module_keybind_id_;
    float scroll_offset_{};
    float module_settings_scroll_{};
    float hud_list_scroll_{};
    float open_progress_{};
    float pointer_x_{};
    float pointer_y_{};
    float slider_start_x_{};
    float slider_end_x_{};
    bool target_visible_{};
    bool search_focused_{};
    bool dragging_slider_{};
    bool dragging_global_grain_{};
    bool editing_number_{};
    bool editing_text_{};
    bool dragging_hud_{};
    bool resizing_hud_{};
    bool capturing_gui_keybind_{};
    bool animations_enabled_{true};
    float ui_scale_{1.0f};
    std::uint32_t gui_toggle_key_{0xA1};
    modules::RegistryError last_error_{modules::RegistryError::none};
};

} // namespace aqua::ui
