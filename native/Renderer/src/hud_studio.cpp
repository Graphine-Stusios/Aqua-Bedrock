#include "aqua/hud_studio.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace aqua::ui {
namespace {

constexpr float snap_distance_pixels = 8.0f;
constexpr float minimum_scale = 0.25f;
constexpr float maximum_scale = 4.0f;

std::pair<float, float> anchor_factors(HudAnchor anchor) noexcept {
    switch (anchor) {
    case HudAnchor::top_left: return {0.0f, 0.0f};
    case HudAnchor::top_center: return {0.5f, 0.0f};
    case HudAnchor::top_right: return {1.0f, 0.0f};
    case HudAnchor::center_left: return {0.0f, 0.5f};
    case HudAnchor::center: return {0.5f, 0.5f};
    case HudAnchor::center_right: return {1.0f, 0.5f};
    case HudAnchor::bottom_left: return {0.0f, 1.0f};
    case HudAnchor::bottom_center: return {0.5f, 1.0f};
    case HudAnchor::bottom_right: return {1.0f, 1.0f};
    }
    return {0.0f, 0.0f};
}

}

bool HudStudio::register_element(HudElement element) {
    if (element.id.empty() || element.label.empty() || !std::isfinite(element.x) ||
        !std::isfinite(element.y) || !std::isfinite(element.width) || !std::isfinite(element.height) ||
        !std::isfinite(element.scale) || !std::isfinite(element.default_x) ||
        !std::isfinite(element.default_y) || !std::isfinite(element.default_scale) ||
        !std::isfinite(element.opacity) || !std::isfinite(element.default_opacity) ||
        !std::isfinite(element.padding_x) || !std::isfinite(element.padding_y) ||
        !std::isfinite(element.default_padding_x) || !std::isfinite(element.default_padding_y) ||
        element.width <= 0.0f || element.height <= 0.0f ||
        element.scale < minimum_scale || element.scale > maximum_scale ||
        element.default_scale < minimum_scale || element.default_scale > maximum_scale ||
        element.opacity < 0.0f || element.opacity > 1.0f ||
        element.default_opacity < 0.0f || element.default_opacity > 1.0f ||
        element.padding_x < 0.0f || element.padding_x > 32.0f ||
        element.padding_y < 0.0f || element.padding_y > 32.0f ||
        element.default_padding_x < 0.0f || element.default_padding_x > 32.0f ||
        element.default_padding_y < 0.0f || element.default_padding_y > 32.0f ||
        element.width * element.scale > 1.0f || element.height * element.scale > 1.0f ||
        element.width * element.default_scale > 1.0f || element.height * element.default_scale > 1.0f) return false;
    if (find(element.id) != nullptr) return false;

    const auto [anchor_x, anchor_y] = anchor_factors(element.anchor);
    const auto [default_anchor_x, default_anchor_y] = anchor_factors(element.default_anchor);
    const float element_width = element.width * element.scale;
    const float element_height = element.height * element.scale;
    const float default_width = element.width * element.default_scale;
    const float default_height = element.height * element.default_scale;
    element.x = std::clamp(element.x, element_width * anchor_x, 1.0f - element_width * (1.0f - anchor_x));
    element.y = std::clamp(element.y, element_height * anchor_y, 1.0f - element_height * (1.0f - anchor_y));
    element.default_x = std::clamp(element.default_x, default_width * default_anchor_x,
                                   1.0f - default_width * (1.0f - default_anchor_x));
    element.default_y = std::clamp(element.default_y, default_height * default_anchor_y,
                                   1.0f - default_height * (1.0f - default_anchor_y));
    elements_.push_back(std::move(element));
    return true;
}

bool HudStudio::select(std::string_view id) {
    if (find(id) == nullptr) return false;
    selected_id_ = id;
    return true;
}

void HudStudio::clear_selection() noexcept {
    selected_id_.clear();
    end_pointer_action();
}

bool HudStudio::begin_drag(std::string_view id, float pointer_x, float pointer_y, HudBounds canvas) {
    auto* element = find(id);
    if (element == nullptr || element->locked || !std::isfinite(pointer_x) || !std::isfinite(pointer_y) ||
        !std::isfinite(canvas.x) || !std::isfinite(canvas.y) ||
        !std::isfinite(canvas.width) || !std::isfinite(canvas.height) ||
        canvas.width <= 0.0f || canvas.height <= 0.0f) return false;
    selected_id_ = id;
    const auto bounds = element_bounds(*element, canvas);
    pointer_offset_x_ = pointer_x - bounds.x;
    pointer_offset_y_ = pointer_y - bounds.y;
    dragging_ = true;
    resizing_ = false;
    guides_ = {};
    return true;
}

bool HudStudio::begin_resize(std::string_view id, float pointer_x, float pointer_y, HudBounds canvas) {
    auto* element = find(id);
    if (element == nullptr || element->locked || !element->resizable ||
        !std::isfinite(pointer_x) || !std::isfinite(pointer_y) ||
        !std::isfinite(canvas.width) || !std::isfinite(canvas.height) ||
        canvas.width <= 0.0f || canvas.height <= 0.0f) return false;
    selected_id_ = id;
    resize_origin_x_ = pointer_x;
    resize_origin_y_ = pointer_y;
    resize_origin_scale_ = element->scale;
    resizing_ = true;
    dragging_ = false;
    guides_ = {};
    return true;
}

void HudStudio::pointer_move(float pointer_x, float pointer_y, HudBounds canvas) noexcept {
    auto* element = find(selected_id_);
    if (element == nullptr || !std::isfinite(pointer_x) || !std::isfinite(pointer_y) ||
        !std::isfinite(canvas.x) || !std::isfinite(canvas.y) ||
        !std::isfinite(canvas.width) || !std::isfinite(canvas.height) ||
        canvas.width <= 0.0f || canvas.height <= 0.0f) return;

    if (dragging_) {
        const auto [anchor_x, anchor_y] = anchor_factors(element->anchor);
        const float width = element->width * element->scale;
        const float height = element->height * element->scale;
        const float left = (pointer_x - pointer_offset_x_ - canvas.x) / canvas.width;
        const float top = (pointer_y - pointer_offset_y_ - canvas.y) / canvas.height;
        element->x = left + width * anchor_x;
        element->y = top + height * anchor_y;
        element->x = std::clamp(element->x, width * anchor_x, 1.0f - width * (1.0f - anchor_x));
        element->y = std::clamp(element->y, height * anchor_y, 1.0f - height * (1.0f - anchor_y));
        apply_snap(*element, canvas);
    } else if (resizing_ && element->resizable) {
        const float delta_x = (pointer_x - resize_origin_x_) / canvas.width;
        const float delta_y = (pointer_y - resize_origin_y_) / canvas.height;
        const float maximum = std::min({maximum_scale, 1.0f / element->width, 1.0f / element->height});
        element->scale = std::clamp(resize_origin_scale_ + (delta_x + delta_y), minimum_scale, maximum);
        const auto [anchor_x, anchor_y] = anchor_factors(element->anchor);
        const float width = element->width * element->scale;
        const float height = element->height * element->scale;
        element->x = std::clamp(element->x, width * anchor_x, 1.0f - width * (1.0f - anchor_x));
        element->y = std::clamp(element->y, height * anchor_y, 1.0f - height * (1.0f - anchor_y));
    }
}

void HudStudio::end_pointer_action() noexcept {
    dragging_ = false;
    resizing_ = false;
    guides_ = {};
}

bool HudStudio::adjust_scale(std::string_view id, float delta) noexcept {
    auto* element = find(id);
    if (element == nullptr || element->locked || !element->resizable || !std::isfinite(delta)) return false;
    const float maximum = std::min({maximum_scale, 1.0f / element->width, 1.0f / element->height});
    element->scale = std::clamp(element->scale + delta, minimum_scale, maximum);
    const auto [anchor_x, anchor_y] = anchor_factors(element->anchor);
    const float width = element->width * element->scale;
    const float height = element->height * element->scale;
    element->x = std::clamp(element->x, width * anchor_x, 1.0f - width * (1.0f - anchor_x));
    element->y = std::clamp(element->y, height * anchor_y, 1.0f - height * (1.0f - anchor_y));
    return true;
}

bool HudStudio::set_position(std::string_view id, float x, float y) noexcept {
    auto* element = find(id);
    if (element == nullptr || !std::isfinite(x) || !std::isfinite(y)) return false;
    const auto [anchor_x, anchor_y] = anchor_factors(element->anchor);
    const float width = element->width * element->scale;
    const float height = element->height * element->scale;
    element->x = std::clamp(x, width * anchor_x, 1.0f - width * (1.0f - anchor_x));
    element->y = std::clamp(y, height * anchor_y, 1.0f - height * (1.0f - anchor_y));
    return true;
}

bool HudStudio::set_scale(std::string_view id, float scale) noexcept {
    auto* element = find(id);
    if (element == nullptr || !element->resizable || !std::isfinite(scale)) return false;
    const float maximum = std::min({maximum_scale, 1.0f / element->width, 1.0f / element->height});
    element->scale = std::clamp(scale, minimum_scale, maximum);
    return set_position(id, element->x, element->y);
}

bool HudStudio::set_opacity(std::string_view id, float opacity) noexcept {
    auto* element = find(id);
    if (element == nullptr || !std::isfinite(opacity)) return false;
    element->opacity = std::clamp(opacity, 0.0f, 1.0f);
    return true;
}

bool HudStudio::set_padding(std::string_view id, float horizontal, float vertical) noexcept {
    auto* element = find(id);
    if (element == nullptr || !std::isfinite(horizontal) || !std::isfinite(vertical)) return false;
    element->padding_x = std::clamp(horizontal, 0.0f, 32.0f);
    element->padding_y = std::clamp(vertical, 0.0f, 32.0f);
    return true;
}

bool HudStudio::set_content_size(std::string_view id, float width, float height,
                                 float canvas_width, float canvas_height) noexcept {
    auto* element = find(id);
    if (element == nullptr || !std::isfinite(width) || !std::isfinite(height) ||
        !std::isfinite(canvas_width) || !std::isfinite(canvas_height) ||
        width <= 0.0f || height <= 0.0f || canvas_width <= 0.0f || canvas_height <= 0.0f) {
        return false;
    }

    element->width = std::min(width / canvas_width, 1.0f / element->scale);
    element->height = std::min(height / canvas_height, 1.0f / element->scale);
    const auto [anchor_x, anchor_y] = anchor_factors(element->anchor);
    element->x = std::clamp(element->x, element->width * element->scale * anchor_x,
                            1.0f - element->width * element->scale * (1.0f - anchor_x));
    element->y = std::clamp(element->y, element->height * element->scale * anchor_y,
                            1.0f - element->height * element->scale * (1.0f - anchor_y));
    return true;
}

bool HudStudio::set_enabled(std::string_view id, bool enabled) noexcept {
    auto* element = find(id);
    if (element == nullptr) return false;
    element->enabled = enabled;
    return true;
}

bool HudStudio::set_visible(std::string_view id, bool visible) noexcept {
    auto* element = find(id);
    if (element == nullptr) return false;
    element->visible = visible;
    return true;
}

bool HudStudio::set_locked(std::string_view id, bool locked) noexcept {
    auto* element = find(id);
    if (element == nullptr) return false;
    element->locked = locked;
    if (selected_id_ == id && locked) end_pointer_action();
    return true;
}

bool HudStudio::set_anchor(std::string_view id, HudAnchor anchor) noexcept {
    auto* element = find(id);
    if (element == nullptr) return false;
    const auto previous = element_bounds(*element, {0.0f, 0.0f, 1.0f, 1.0f});
    const auto [anchor_x, anchor_y] = anchor_factors(anchor);
    element->anchor = anchor;
    element->x = previous.x + element->width * element->scale * anchor_x;
    element->y = previous.y + element->height * element->scale * anchor_y;
    return set_position(id, element->x, element->y);
}

bool HudStudio::set_preview_text(std::string_view id, std::string_view text, bool simulated) {
    auto* element = find(id);
    if (element == nullptr) return false;
    if (element->preview_text != text) element->preview_text.assign(text);
    element->simulated = simulated;
    return true;
}

bool HudStudio::reset_position(std::string_view id) noexcept {
    auto* element = find(id);
    if (element == nullptr) return false;
    element->x = element->default_x;
    element->y = element->default_y;
    return true;
}

void HudStudio::reset_all() noexcept {
    for (auto& element : elements_) {
        element.x = element.default_x;
        element.y = element.default_y;
        element.scale = element.default_scale;
        element.visible = element.default_visible;
        element.opacity = element.default_opacity;
        element.padding_x = element.default_padding_x;
        element.padding_y = element.default_padding_y;
        element.anchor = element.default_anchor;
        element.locked = false;
    }
    guides_ = {};
    end_pointer_action();
}

void HudStudio::set_grid_spacing_pixels(float spacing) noexcept {
    if (std::isfinite(spacing)) grid_spacing_pixels_ = std::clamp(spacing, 0.0f, 128.0f);
}

HudBounds HudStudio::element_bounds(const HudElement& element, HudBounds canvas) noexcept {
    const auto [anchor_x, anchor_y] = anchor_factors(element.anchor);
    const float width = element.width * element.scale * canvas.width;
    const float height = element.height * element.scale * canvas.height;
    return {canvas.x + element.x * canvas.width - anchor_x * width,
            canvas.y + element.y * canvas.height - anchor_y * height, width, height};
}

HudElement* HudStudio::find(std::string_view id) noexcept {
    for (auto& element : elements_) {
        if (element.id == id) return &element;
    }
    return nullptr;
}

const HudElement* HudStudio::find(std::string_view id) const noexcept {
    for (const auto& element : elements_) {
        if (element.id == id) return &element;
    }
    return nullptr;
}

void HudStudio::apply_snap(HudElement& element, HudBounds canvas) noexcept {
    guides_ = {};
    const float width = element.width * element.scale;
    const float height = element.height * element.scale;
    const float snap_x = snap_distance_pixels / canvas.width;
    const float snap_y = snap_distance_pixels / canvas.height;
    const auto [anchor_x, anchor_y] = anchor_factors(element.anchor);
    float left = element.x - width * anchor_x;
    float top = element.y - height * anchor_y;

    if (grid_spacing_pixels_ > 0.0f) {
        const float grid_x = grid_spacing_pixels_ / canvas.width;
        const float grid_y = grid_spacing_pixels_ / canvas.height;
        const float snapped_x = std::round(left / grid_x) * grid_x;
        const float snapped_y = std::round(top / grid_y) * grid_y;
        if (std::abs(snapped_x - left) <= grid_x * 0.5f) left = snapped_x;
        if (std::abs(snapped_y - top) <= grid_y * 0.5f) top = snapped_y;
    }

    const float left_distance = left;
    const float center_distance = std::abs((left + width * 0.5f) - 0.5f);
    const float right_distance = std::abs((left + width) - 1.0f);
    if (left_distance <= snap_x) {
        left = 0.0f;
        guides_.vertical = true;
        guides_.vertical_x = 0.0f;
    } else if (center_distance <= snap_x) {
        left = 0.5f - width * 0.5f;
        guides_.vertical = true;
        guides_.vertical_x = 0.5f;
    } else if (right_distance <= snap_x) {
        left = 1.0f - width;
        guides_.vertical = true;
        guides_.vertical_x = 1.0f;
    }

    const float top_distance = top;
    const float center_y_distance = std::abs((top + height * 0.5f) - 0.5f);
    const float bottom_distance = std::abs((top + height) - 1.0f);
    if (top_distance <= snap_y) {
        top = 0.0f;
        guides_.horizontal = true;
        guides_.horizontal_y = 0.0f;
    } else if (center_y_distance <= snap_y) {
        top = 0.5f - height * 0.5f;
        guides_.horizontal = true;
        guides_.horizontal_y = 0.5f;
    } else if (bottom_distance <= snap_y) {
        top = 1.0f - height;
        guides_.horizontal = true;
        guides_.horizontal_y = 1.0f;
    }
    element.x = left + width * anchor_x;
    element.y = top + height * anchor_y;
}

} // namespace aqua::ui
