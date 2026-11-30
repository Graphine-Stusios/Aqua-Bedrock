#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aqua::ui {

struct HudBounds {
    float x{};
    float y{};
    float width{};
    float height{};
};

enum class HudAnchor {
    top_left,
    top_center,
    top_right,
    center_left,
    center,
    center_right,
    bottom_left,
    bottom_center,
    bottom_right
};

struct HudElement {
    std::string id;
    std::string label;
    float x{};
    float y{};
    float width{0.2f};
    float height{0.08f};
    float scale{1.0f};
    float default_x{};
    float default_y{};
    float default_scale{1.0f};
    bool visible{true};
    bool default_visible{true};
    bool resizable{};
    bool enabled{true};
    bool default_enabled{true};
    bool locked{};
    float opacity{1.0f};
    float default_opacity{1.0f};
    float padding_x{8.0f};
    float padding_y{7.0f};
    float default_padding_x{8.0f};
    float default_padding_y{7.0f};
    HudAnchor anchor{HudAnchor::top_left};
    HudAnchor default_anchor{HudAnchor::top_left};
    bool simulated{};
    std::string preview_text;
};

struct SnapGuides {
    bool vertical{};
    bool horizontal{};
    float vertical_x{};
    float horizontal_y{};
};

class HudStudio {
public:
    bool register_element(HudElement element);
    bool select(std::string_view id);
    void clear_selection() noexcept;
    bool begin_drag(std::string_view id, float pointer_x, float pointer_y, HudBounds canvas);
    bool begin_resize(std::string_view id, float pointer_x, float pointer_y, HudBounds canvas);
    void pointer_move(float pointer_x, float pointer_y, HudBounds canvas) noexcept;
    void end_pointer_action() noexcept;
    bool adjust_scale(std::string_view id, float delta) noexcept;
    bool set_position(std::string_view id, float x, float y) noexcept;
    bool set_scale(std::string_view id, float scale) noexcept;
    bool set_opacity(std::string_view id, float opacity) noexcept;
    bool set_padding(std::string_view id, float horizontal, float vertical) noexcept;
    bool set_content_size(std::string_view id, float width, float height,
                          float canvas_width, float canvas_height) noexcept;
    bool set_enabled(std::string_view id, bool enabled) noexcept;
    bool set_visible(std::string_view id, bool visible) noexcept;
    bool set_locked(std::string_view id, bool locked) noexcept;
    bool set_anchor(std::string_view id, HudAnchor anchor) noexcept;
    bool set_preview_text(std::string_view id, std::string_view text, bool simulated);
    bool reset_position(std::string_view id) noexcept;
    void reset_all() noexcept;
    void set_grid_spacing_pixels(float spacing) noexcept;
    float grid_spacing_pixels() const noexcept { return grid_spacing_pixels_; }
    static HudBounds element_bounds(const HudElement& element, HudBounds canvas) noexcept;
    std::string_view selected_id() const noexcept { return selected_id_; }
    SnapGuides guides() const noexcept { return guides_; }
    std::span<const HudElement> elements() const noexcept { return elements_; }

private:
    HudElement* find(std::string_view id) noexcept;
    const HudElement* find(std::string_view id) const noexcept;
    void apply_snap(HudElement& element, HudBounds canvas) noexcept;

    std::vector<HudElement> elements_;
    std::string selected_id_;
    float pointer_offset_x_{};
    float pointer_offset_y_{};
    float resize_origin_x_{};
    float resize_origin_y_{};
    float resize_origin_scale_{1.0f};
    float grid_spacing_pixels_{16.0f};
    bool dragging_{};
    bool resizing_{};
    SnapGuides guides_;
};

} // namespace aqua::ui
