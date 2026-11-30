#include "aqua/clickgui.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cctype>
#include <limits>
#include <string_view>
#include <type_traits>

namespace aqua::ui {
namespace {

constexpr float base_panel_width = 960.0f;
constexpr float base_panel_height = 600.0f;
constexpr float module_row_height = 76.0f;
constexpr float setting_row_height = 66.0f;

bool contains(const Rect& rect, float x, float y) noexcept {
    return x >= rect.x && y >= rect.y && x <= rect.x + rect.width && y <= rect.y + rect.height;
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

Color from_color_value(const modules::ColorValue& value) noexcept {
    return {value.red, value.green, value.blue, value.alpha};
}

constexpr std::array<modules::ColorValue, 8> color_choices{{
    {255, 255, 255, 255}, {43, 118, 251, 255}, {255, 89, 89, 255}, {255, 184, 77, 255},
    {255, 221, 77, 255}, {90, 205, 120, 255}, {160, 115, 255, 255}, {20, 20, 23, 255}
}};

} // namespace

struct ClickGui::Layout {
    float scale{};
    Rect panel;
    Rect header;
    Rect modules_tab;
    Rect hud_tab;
    Rect settings_tab;
    Rect close_button;
    Rect search;
    Rect category_list;
    Rect module_list;
    Rect settings_list;
    Rect hud_canvas;
    Rect hud_sidebar;
};

ClickGui::ClickGui(Theme theme) : theme_(theme) {
    if (!std::isfinite(theme_.grain_opacity)) theme_.grain_opacity = 0.0f;
    theme_.grain_opacity = std::clamp(theme_.grain_opacity, 0.0f, 0.1f);
}

void ClickGui::set_ui_scale(float scale) noexcept {
    if (std::isfinite(scale)) ui_scale_ = std::clamp(scale, 0.65f, 1.35f);
}

void ClickGui::set_gui_toggle_key(std::uint32_t key_code) noexcept {
    if (key_code <= 0xFFFFU) gui_toggle_key_ = key_code;
}

bool ClickGui::set_grain_opacity(float opacity) noexcept {
    if (!std::isfinite(opacity)) return false;
    theme_.grain_opacity = std::clamp(opacity, 0.0f, 0.1f);
    return true;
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
    captured_module_keybind_id_.clear();
    captured_keybind_id_.clear();
    hud_studio_.end_pointer_action();
}

ClickGui::Layout ClickGui::make_layout(Viewport viewport) const noexcept {
    if (!std::isfinite(viewport.width) || !std::isfinite(viewport.height) ||
        viewport.width <= 0.0f || viewport.height <= 0.0f) return {};
    const float available_width = std::max(1.0f, viewport.width - 32.0f);
    const float available_height = std::max(1.0f, viewport.height - 32.0f);
    const float requested_scale = std::isfinite(viewport.user_scale)
        ? std::clamp(viewport.user_scale * ui_scale_, 0.65f, 1.35f) : ui_scale_;
    const float scale = std::max(0.35f, std::min({requested_scale, available_width / base_panel_width,
                                                 available_height / base_panel_height}));
    const float width = base_panel_width * scale;
    const float height = base_panel_height * scale;
    const Rect panel{(viewport.width - width) * 0.5f, (viewport.height - height) * 0.5f, width, height};
    const Rect header{panel.x, panel.y, panel.width, 62.0f * scale};
    return {
        scale,
        panel,
        header,
        {panel.x + 212.0f * scale, panel.y + 13.0f * scale, 120.0f * scale, 36.0f * scale},
        {panel.x + 342.0f * scale, panel.y + 13.0f * scale, 148.0f * scale, 36.0f * scale},
        {panel.x + 500.0f * scale, panel.y + 13.0f * scale, 126.0f * scale, 36.0f * scale},
        {panel.x + panel.width - 48.0f * scale, panel.y + 14.0f * scale, 30.0f * scale, 30.0f * scale},
        {panel.x + 212.0f * scale, panel.y + 76.0f * scale, panel.width - 236.0f * scale, 38.0f * scale},
        {panel.x + 24.0f * scale, panel.y + 128.0f * scale, 166.0f * scale, panel.height - 152.0f * scale},
        {panel.x + 207.0f * scale, panel.y + 128.0f * scale, panel.width - 231.0f * scale,
         panel.height - 152.0f * scale},
        {panel.x + 24.0f * scale, panel.y + 128.0f * scale, panel.width - 48.0f * scale,
         panel.height - 152.0f * scale},
        {panel.x + 24.0f * scale, panel.y + 128.0f * scale, panel.width - 324.0f * scale,
         panel.height - 152.0f * scale},
        {panel.x + panel.width - 284.0f * scale, panel.y + 128.0f * scale, 260.0f * scale,
         panel.height - 152.0f * scale}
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

    if (event.type == input::EventType::pointer_move) {
        handle_pointer_move(event, registry, layout);
        return true;
    }
    if (event.type == input::EventType::pointer_up) {
        if ((dragging_slider_ || dragging_hud_ || resizing_hud_) &&
            std::isfinite(event.x) && std::isfinite(event.y))
            handle_pointer_move(event, registry, layout);
        dragging_slider_ = false;
        dragging_global_grain_ = false;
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
            const float content_height = static_cast<float>(count) * module_row_height * layout.scale;
            scroll_offset_ = std::clamp(scroll_offset_ - event.scroll_delta * 32.0f * layout.scale, 0.0f,
                                        std::max(0.0f, content_height - layout.module_list.height));
        } else if (screen_ == Screen::module_settings) {
            const Rect content{layout.settings_list.x, layout.settings_list.y + 98.0f * layout.scale,
                               layout.settings_list.width,
                               std::max(0.0f, layout.settings_list.height - 98.0f * layout.scale)};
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
            hud_studio_.adjust_scale(hud_studio_.selected_id(), event.scroll_delta * 0.05f);
        } else if (screen_ == Screen::hud_editor && contains(layout.hud_sidebar, event.x, event.y)) {
            const float list_top = layout.hud_sidebar.y + 270.0f * layout.scale;
            if (event.y >= list_top) {
                const float list_height = std::max(0.0f, layout.hud_sidebar.height - 282.0f * layout.scale);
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

void ClickGui::handle_pointer_down(const input::Event& event, modules::ModuleRegistry& registry,
                                  const Layout& layout) {
    if (event.button == input::MouseButton::none) return;
    const bool primary = event.button == input::MouseButton::left;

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
    if (contains(layout.settings_tab, event.x, event.y) && primary) {
        screen_ = Screen::settings;
        search_focused_ = false;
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

        const float category_start_y = layout.category_list.y + 20.0f * layout.scale;
        const float category_height = 34.0f * layout.scale;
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

        std::size_t visible_index = 0;
        for (const auto& module : registry.modules()) {
            if (!matches_filter(module)) continue;
            const float y = layout.module_list.y + static_cast<float>(visible_index) * module_row_height * layout.scale -
                            scroll_offset_;
            const Rect row{layout.module_list.x, y, layout.module_list.width, 68.0f * layout.scale};
            ++visible_index;
            if (!contains(row, event.x, event.y)) continue;

            const Rect settings_button{row.x + row.width - 158.0f * layout.scale, row.y + 17.0f * layout.scale,
                                       82.0f * layout.scale, 34.0f * layout.scale};
            const Rect toggle_button{row.x + row.width - 66.0f * layout.scale, row.y + 17.0f * layout.scale,
                                     54.0f * layout.scale, 34.0f * layout.scale};
            const Rect favorite_button{row.x + row.width - 210.0f * layout.scale,
                                       row.y + 17.0f * layout.scale, 44.0f * layout.scale,
                                       34.0f * layout.scale};
            const Rect visibility_button{row.x + row.width - 262.0f * layout.scale,
                                         row.y + 17.0f * layout.scale, 44.0f * layout.scale,
                                         34.0f * layout.scale};
            if (primary && contains(toggle_button, event.x, event.y)) {
                const bool enabled = !module.enabled;
                last_error_ = registry.set_enabled(module.id, enabled);
                hud_studio_.set_enabled(module.id, enabled);
                return;
            }
            if (primary && contains(settings_button, event.x, event.y)) {
                selected_module_id_ = module.id;
                screen_ = Screen::module_settings;
                module_settings_scroll_ = 0.0f;
                expanded_dropdown_id_.clear();
                open_color_picker_id_.clear();
                return;
            }
            if (primary && contains(favorite_button, event.x, event.y)) {
                last_error_ = registry.set_favorite(module.id, !module.favorite);
                return;
            }
            if (primary && contains(visibility_button, event.x, event.y)) {
                const bool visible = !module.visible;
                last_error_ = registry.set_visible(module.id, visible);
                hud_studio_.set_visible(module.id, visible);
                return;
            }
            return;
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
                                      swatch_size * static_cast<float>(color_choices.size());
                const float start_y = row.y + row.height;
                for (std::size_t i = 0; i < color_choices.size(); ++i) {
                    const Rect swatch{start_x + static_cast<float>(i) * swatch_size, start_y,
                                      swatch_size - 3.0f * layout.scale, swatch_size - 3.0f * layout.scale};
                    if (primary && contains(swatch, event.x, event.y)) {
                        last_error_ = registry.set_value(module->id, setting.id, color_choices[i]);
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
        const HudBounds canvas{layout.hud_canvas.x + 12.0f * layout.scale,
                               layout.hud_canvas.y + 42.0f * layout.scale,
                               layout.hud_canvas.width - 24.0f * layout.scale,
                               layout.hud_canvas.height - 54.0f * layout.scale};
        if (contains(layout.hud_sidebar, event.x, event.y)) {
            const auto selected_id = hud_studio_.selected_id();
            const float button_y = layout.hud_sidebar.y + 118.0f * layout.scale;
            const float list_top = layout.hud_sidebar.y + 270.0f * layout.scale;
            if (primary && event.y >= list_top) {
                const auto index = static_cast<std::size_t>((event.y - list_top + hud_list_scroll_) /
                                                            (26.0f * layout.scale));
                if (index < hud_studio_.elements().size()) {
                    hud_studio_.select(hud_studio_.elements()[index].id);
                    return;
                }
            }
            if (primary && event.y >= button_y && event.y < button_y + 34.0f * layout.scale) {
                hud_studio_.reset_all();
                for (const auto& element : hud_studio_.elements())
                    registry.set_visible(element.id, element.default_visible);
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
        const float scale = layout.scale;
        const float start_y = layout.settings_list.y + 60.0f * scale;
        const float control_x = layout.settings_list.x + layout.settings_list.width - 180.0f * scale;
        const Rect grain_track{layout.settings_list.x + layout.settings_list.width - 210.0f * scale,
                               start_y + 25.0f * scale, 160.0f * scale, 14.0f * scale};
        const Rect texture_button{control_x, start_y + 72.0f * scale, 160.0f * scale, 34.0f * scale};
        const Rect animation_button{control_x, start_y + 134.0f * scale, 160.0f * scale, 34.0f * scale};
        const Rect scale_down{control_x + 38.0f * scale, start_y + 196.0f * scale,
                              48.0f * scale, 34.0f * scale};
        const Rect scale_up{control_x + 94.0f * scale, start_y + 196.0f * scale,
                            48.0f * scale, 34.0f * scale};
        const Rect keybind_button{control_x, start_y + 258.0f * scale,
                                  160.0f * scale, 34.0f * scale};
        if (contains(grain_track, event.x, event.y)) {
            dragging_global_grain_ = true;
            const float fraction = std::clamp(
                (event.x - grain_track.x) / grain_track.width, 0.0f, 1.0f);
            set_grain_opacity(fraction * 0.1f);
        } else if (contains(texture_button, event.x, event.y)) {
            set_grain_texture(theme_.grain_texture == GrainTexture::soft
                                  ? GrainTexture::standard : GrainTexture::soft);
        } else if (contains(animation_button, event.x, event.y)) {
            set_animations_enabled(!animations_enabled_);
        } else if (contains(scale_down, event.x, event.y)) {
            set_ui_scale(ui_scale_ - 0.05f);
        } else if (contains(scale_up, event.x, event.y)) {
            set_ui_scale(ui_scale_ + 0.05f);
        } else if (contains(keybind_button, event.x, event.y)) {
            capturing_gui_keybind_ = true;
        }
        return;
    }
}

void ClickGui::handle_pointer_move(const input::Event& event, modules::ModuleRegistry& registry,
                                  const Layout& layout) {
    if (dragging_global_grain_) {
        const float track_left = layout.settings_list.x + layout.settings_list.width - 210.0f * layout.scale;
        const float track_width = 160.0f * layout.scale;
        const float fraction = std::clamp((event.x - track_left) / track_width, 0.0f, 1.0f);
        set_grain_opacity(fraction * 0.1f);
    } else if (dragging_slider_) {
        set_slider_value(registry, event.x);
    } else if (dragging_hud_ || resizing_hud_) {
        const HudBounds canvas{layout.hud_canvas.x + 12.0f * layout.scale,
                               layout.hud_canvas.y + 42.0f * layout.scale,
                               layout.hud_canvas.width - 24.0f * layout.scale,
                               layout.hud_canvas.height - 54.0f * layout.scale};
        hud_studio_.pointer_move(event.x, event.y, canvas);
    }
}

void ClickGui::handle_key(const input::Event& event, modules::ModuleRegistry& registry) {
    if (capturing_gui_keybind_) {
        if (event.key != input::Key::escape) set_gui_toggle_key(event.key_code);
        capturing_gui_keybind_ = false;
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
    return (category_filter_.empty() || module.category == category_filter_) &&
           (search_query_.empty() || contains_case_insensitive(module.name, search_query_) ||
            contains_case_insensitive(module.description, search_query_) ||
            contains_case_insensitive(module.id, search_query_));
}

bool ClickGui::is_category_first(std::span<const modules::ModuleDescriptor> module_list,
                                 std::size_t index) const noexcept {
    if (index >= module_list.size()) return false;
    for (std::size_t i = 0; i < index; ++i) {
        if (module_list[i].category == module_list[index].category) return false;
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

void ClickGui::render(Canvas& canvas, const modules::ModuleRegistry& registry, Viewport viewport,
                      float delta_seconds) {
    if (!std::isfinite(viewport.width) || !std::isfinite(viewport.height) ||
        viewport.width <= 0.0f || viewport.height <= 0.0f) return;
    const float dt = std::isfinite(delta_seconds) ? std::clamp(delta_seconds, 0.0f, 0.1f) : 0.0f;
    const float target = target_visible_ ? 1.0f : 0.0f;
    if (animations_enabled_) {
        const float blend = 1.0f - std::exp(-18.0f * dt);
        open_progress_ += (target - open_progress_) * blend;
    } else {
        open_progress_ = target;
    }
    if (!target_visible_ && open_progress_ < 0.002f) {
        open_progress_ = 0.0f;
        return;
    }

    const auto layout = make_layout(viewport);
    const float translate_y = (1.0f - open_progress_) * 8.0f * layout.scale;
    Rect panel = layout.panel;
    panel.y += translate_y;
    const Color ink = with_alpha(theme_.text, open_progress_);
    canvas.fill_rounded_rect(panel, with_alpha(theme_.background, open_progress_), 12.0f * layout.scale);
    if (theme_.grain_opacity > 0.0f) {
        const float inset = 12.0f * layout.scale;
        const Rect grain_area{panel.x + inset, panel.y + inset,
                              panel.width - 2.0f * inset, panel.height - 2.0f * inset};
        const auto preferred = theme_.grain_texture == GrainTexture::soft
            ? ResourceId::grain_soft : ResourceId::grain;
        const auto fallback = theme_.grain_texture == GrainTexture::soft
            ? ResourceId::grain : ResourceId::grain_soft;
        if (!canvas.draw_image(preferred, grain_area, ImageFit::tile,
                               theme_.grain_opacity * open_progress_)) {
            canvas.draw_image(fallback, grain_area, ImageFit::tile,
                              theme_.grain_opacity * open_progress_);
        }
    }
    canvas.stroke_rounded_rect(panel, with_alpha(theme_.separator, open_progress_), 12.0f * layout.scale,
                               1.0f * layout.scale);
    canvas.fill_rounded_rect({panel.x, panel.y, panel.width, layout.header.height},
                             with_alpha(theme_.surface, open_progress_), 12.0f * layout.scale);
    const Rect logo{panel.x + 12.0f * layout.scale, panel.y + 7.0f * layout.scale,
                    48.0f * layout.scale, 48.0f * layout.scale};
    const bool logo_drawn = canvas.draw_image(ResourceId::aqua_logo, logo, ImageFit::contain, open_progress_);
    canvas.text({panel.x + (logo_drawn ? 64.0f : 24.0f) * layout.scale, panel.y + 21.0f * layout.scale}, "Aqua",
                17.0f * layout.scale, ink, TextWeight::semibold);
    canvas.line({panel.x, panel.y + layout.header.height}, {panel.x + panel.width, panel.y + layout.header.height},
                with_alpha(theme_.separator, open_progress_), 1.0f * layout.scale);

    const auto draw_tab = [&](const Rect& rect, ResourceId icon, std::string_view label, bool active) {
        const bool hovered = contains(rect, pointer_x_, pointer_y_);
        if (active || hovered) {
            canvas.fill_rounded_rect(rect, with_alpha(active ? theme_.elevated : theme_.surface, open_progress_),
                                     7.0f * layout.scale);
        }
        const bool icon_drawn = canvas.draw_icon(
            icon, {rect.x + 10.0f * layout.scale, rect.y + 9.0f * layout.scale,
                  17.0f * layout.scale, 17.0f * layout.scale}, ink);
        canvas.text({rect.x + (icon_drawn ? 34.0f : 12.0f) * layout.scale, rect.y + 11.0f * layout.scale}, label,
                    13.0f * layout.scale, ink, active ? TextWeight::semibold : TextWeight::regular);
    };
    draw_tab(layout.modules_tab, ResourceId::nav_modules, "Modules",
             screen_ == Screen::modules || screen_ == Screen::module_settings);
    draw_tab(layout.hud_tab, ResourceId::nav_hud_editor, "HUD Editor", screen_ == Screen::hud_editor);
    draw_tab(layout.settings_tab, ResourceId::nav_settings, "Settings", screen_ == Screen::settings);
    canvas.fill_rounded_rect(layout.close_button, with_alpha(theme_.elevated, open_progress_), 7.0f * layout.scale);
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
    case Screen::hud_editor: draw_hud_editor(canvas, layout, ink); break;
    case Screen::settings: draw_global_settings(canvas, layout, ink); break;
    }
}

void ClickGui::draw_modules(Canvas& canvas, const modules::ModuleRegistry& registry,
                            const Layout& layout, Color ink) {
    const float scale = layout.scale;
    canvas.fill_rounded_rect(layout.search, with_alpha(theme_.surface, open_progress_), 7.0f * scale);
    canvas.stroke_rounded_rect(layout.search,
                               with_alpha(search_focused_ ? theme_.accent : theme_.separator, open_progress_),
                               7.0f * scale, search_focused_ ? 1.5f * scale : 1.0f * scale);
    const bool search_icon = canvas.draw_icon(
        ResourceId::control_search,
        {layout.search.x + 10.0f * scale, layout.search.y + 9.0f * scale,
         16.0f * scale, 16.0f * scale}, with_alpha(theme_.muted, open_progress_));
    canvas.text({layout.search.x + (search_icon ? 36.0f : 14.0f) * scale, layout.search.y + 11.0f * scale},
                search_query_.empty() ? "Search modules..." : search_query_,
                13.0f * scale, search_query_.empty() ? with_alpha(theme_.muted, open_progress_) : ink,
                TextWeight::regular);

    canvas.text({layout.category_list.x + 8.0f * scale, layout.category_list.y},
                "CATEGORIES", 10.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::semibold);
    const float category_start_y = layout.category_list.y + 20.0f * scale;
    const float category_height = 34.0f * scale;
    const Rect all_rect{layout.category_list.x, category_start_y, layout.category_list.width, category_height};
    if (category_filter_.empty()) canvas.fill_rounded_rect(all_rect, with_alpha(theme_.elevated, open_progress_), 6.0f * scale);
    canvas.text({all_rect.x + 10.0f * scale, all_rect.y + 10.0f * scale}, "All modules",
                12.0f * scale, ink, category_filter_.empty() ? TextWeight::semibold : TextWeight::regular);

    std::size_t category_index = 0;
    for (std::size_t i = 0; i < registry.modules().size(); ++i) {
        if (!is_category_first(registry.modules(), i)) continue;
        const auto& category = registry.modules()[i].category;
        const Rect rect{layout.category_list.x, category_start_y + static_cast<float>(++category_index) * category_height,
                        layout.category_list.width, category_height};
        if (category_filter_ == category)
            canvas.fill_rounded_rect(rect, with_alpha(theme_.elevated, open_progress_), 6.0f * scale);
        canvas.text({rect.x + 10.0f * scale, rect.y + 10.0f * scale}, category,
                    12.0f * scale, ink, category_filter_ == category ? TextWeight::semibold : TextWeight::regular);
    }

    canvas.text({layout.module_list.x, layout.module_list.y - 22.0f * scale},
                "Browse modules", 16.0f * scale, ink, TextWeight::semibold);
    canvas.push_clip(layout.module_list);
    std::size_t visible_index = 0;
    for (const auto& module : registry.modules()) {
        if (!matches_filter(module)) continue;
        const float y = layout.module_list.y + static_cast<float>(visible_index++) * module_row_height * scale -
                        scroll_offset_;
        const Rect row{layout.module_list.x, y, layout.module_list.width, 68.0f * scale};
        if (row.y + row.height < layout.module_list.y || row.y > layout.module_list.y + layout.module_list.height)
            continue;
        const bool hovered = contains(row, pointer_x_, pointer_y_);
        canvas.fill_rounded_rect(row, with_alpha(hovered ? theme_.elevated : theme_.surface, open_progress_),
                                 7.0f * scale);
        canvas.text({row.x + 16.0f * scale, row.y + 15.0f * scale}, module.name,
                    14.0f * scale, ink, TextWeight::semibold);
        canvas.text({row.x + 16.0f * scale, row.y + 39.0f * scale}, module.description,
                    11.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);

        const Rect settings_button{row.x + row.width - 158.0f * scale, row.y + 17.0f * scale,
                                   82.0f * scale, 34.0f * scale};
        const Rect toggle_button{row.x + row.width - 66.0f * scale, row.y + 17.0f * scale,
                                 54.0f * scale, 34.0f * scale};
        const Rect favorite_button{row.x + row.width - 210.0f * scale, row.y + 17.0f * scale,
                                   44.0f * scale, 34.0f * scale};
        const Rect visibility_button{row.x + row.width - 262.0f * scale, row.y + 17.0f * scale,
                                     44.0f * scale, 34.0f * scale};
        canvas.fill_rounded_rect(visibility_button,
                                 with_alpha(module.visible ? theme_.elevated : theme_.disabled, open_progress_),
                                 6.0f * scale);
        canvas.text({visibility_button.x + 7.0f * scale, visibility_button.y + 10.0f * scale},
                    module.visible ? "Show" : "Hide", 9.0f * scale, ink, TextWeight::regular);
        canvas.fill_rounded_rect(favorite_button,
                                 with_alpha(module.favorite ? theme_.accent : theme_.elevated, open_progress_),
                                 6.0f * scale);
        canvas.text({favorite_button.x + 6.0f * scale, favorite_button.y + 10.0f * scale},
                    module.favorite ? "Fav*" : "Fav", 9.0f * scale, ink, TextWeight::regular);
        canvas.fill_rounded_rect(settings_button, with_alpha(theme_.elevated, open_progress_), 6.0f * scale);
        const bool settings_icon = canvas.draw_icon(
            ResourceId::nav_settings,
            {settings_button.x + 9.0f * scale, settings_button.y + 9.0f * scale,
             16.0f * scale, 16.0f * scale}, ink);
        canvas.text({settings_button.x + (settings_icon ? 29.0f : 10.0f) * scale,
                     settings_button.y + 10.0f * scale},
                    "Settings", 11.0f * scale, ink, TextWeight::regular);
        canvas.fill_rounded_rect(toggle_button,
                                 with_alpha(module.enabled ? theme_.accent : theme_.disabled, open_progress_),
                                 6.0f * scale);
        canvas.text({toggle_button.x + (module.enabled ? 11.0f : 15.0f) * scale, toggle_button.y + 10.0f * scale},
                    module.enabled ? "On" : "Off", 11.0f * scale, ink, TextWeight::semibold);
    }
    canvas.pop_clip();
    bool any_module = false;
    for (const auto& module : registry.modules()) {
        if (matches_filter(module)) {
            any_module = true;
            break;
        }
    }
    if (!any_module) {
        const std::string_view message = registry.modules().empty()
            ? "No native modules are registered."
            : "No modules match this search.";
        canvas.text({layout.module_list.x + 4.0f * scale, layout.module_list.y + 16.0f * scale},
                    message, 13.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    }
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
    const Rect keybind_button{layout.settings_list.x + layout.settings_list.width - 172.0f * scale,
                              layout.settings_list.y + 48.0f * scale,
                              172.0f * scale, 31.0f * scale};
    canvas.fill_rounded_rect(keybind_button, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
    std::array<char, 48> key_buffer{};
    const std::string_view key_label = captured_module_keybind_id_ == module->id
        ? std::string_view("Press a key...")
        : module->keybind.key_code == 0 ? std::string_view("Unbound")
                                        : number_text(module->keybind.key_code, key_buffer);
    canvas.text({keybind_button.x + 8.0f * scale, keybind_button.y + 9.0f * scale},
                key_label, 9.0f * scale, ink, TextWeight::regular);

    const Rect content{layout.settings_list.x, layout.settings_list.y + 98.0f * scale,
                       layout.settings_list.width,
                       std::max(0.0f, layout.settings_list.height - 98.0f * scale)};
    float y = content.y - module_settings_scroll_;
    canvas.push_clip(content);
    for (const auto& setting : module->settings) {
        const Rect row{layout.settings_list.x, y, layout.settings_list.width, 58.0f * scale};
        draw_setting(canvas, setting, row, ink, expanded_dropdown_id_ == setting.id ||
                     open_color_picker_id_ == setting.id);
        y += setting_row_height * scale;
        if (expanded_dropdown_id_ == setting.id && setting.kind == modules::SettingKind::dropdown)
            y += 28.0f * scale * static_cast<float>(
                std::get<modules::DropdownOptions>(setting.constraints).values.size());
        if (open_color_picker_id_ == setting.id && setting.kind == modules::SettingKind::color)
            y += 25.0f * scale;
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
                    enabled ? "On" : "Off", 11.0f * scale, ink, TextWeight::semibold);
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
        std::array<char, 48> buffer{};
        const std::string_view label = captured_keybind_id_ == setting.id
            ? std::string_view("Press a key...")
            : keybind.key_code == 0 ? std::string_view("Unbound") : number_text(keybind.key_code, buffer);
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
                                  swatch_size * static_cast<float>(color_choices.size());
            for (std::size_t i = 0; i < color_choices.size(); ++i) {
                canvas.fill_rounded_rect({start_x + static_cast<float>(i) * swatch_size,
                                          row.y + row.height, swatch_size - 3.0f * scale,
                                          swatch_size - 3.0f * scale},
                                         with_alpha(from_color_value(color_choices[i]), open_progress_),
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

void ClickGui::draw_hud_editor(Canvas& canvas, const Layout& layout, Color ink) {
    const float scale = layout.scale;
    const Rect preview = layout.hud_canvas;
    canvas.fill_rounded_rect(preview, with_alpha(theme_.surface, open_progress_), 7.0f * scale);
    canvas.stroke_rounded_rect(preview, with_alpha(theme_.separator, open_progress_), 7.0f * scale,
                               1.0f * scale);
    canvas.text({preview.x + 14.0f * scale, preview.y + 12.0f * scale},
                "Layout bounds only - not a live game preview.", 10.0f * scale,
                with_alpha(theme_.muted, open_progress_), TextWeight::regular);

    const HudBounds bounds{preview.x + 12.0f * scale, preview.y + 42.0f * scale,
                           preview.width - 24.0f * scale, preview.height - 54.0f * scale};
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
            canvas.fill_rounded_rect(
                rect, with_alpha(selected ? theme_.elevated : theme_.surface,
                                 open_progress_ * element.opacity), 5.0f * scale);
            canvas.stroke_rounded_rect(rect, with_alpha(selected ? theme_.accent : theme_.separator, open_progress_),
                                       5.0f * scale, 1.0f * scale);
            const auto preview_text = element.preview_text.empty()
                ? std::string_view(element.label) : std::string_view(element.preview_text);
            canvas.text({rect.x + 8.0f * scale, rect.y + 8.0f * scale}, preview_text,
                        10.0f * scale, ink, TextWeight::regular);
            if (selected && element.resizable) {
                canvas.fill_rounded_rect({rect.x + rect.width - 10.0f * scale,
                                          rect.y + rect.height - 10.0f * scale,
                                          10.0f * scale, 10.0f * scale},
                                         with_alpha(theme_.accent, open_progress_), 2.0f * scale);
            }
        }
    }

    const Rect sidebar = layout.hud_sidebar;
    canvas.fill_rounded_rect(sidebar, with_alpha(theme_.surface, open_progress_), 7.0f * scale);
    canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 14.0f * scale},
                "HUD Studio", 14.0f * scale, ink, TextWeight::semibold);
    canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 44.0f * scale},
                "Drag to position; scroll to scale.", 10.0f * scale,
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
                    "Select an element to edit.", 10.0f * scale,
                    with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    } else {
        std::array<char, 48> x_buffer{};
        std::array<char, 48> y_buffer{};
        std::array<char, 48> scale_buffer{};
        canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 82.0f * scale}, selected->label,
                    11.0f * scale, ink, TextWeight::semibold);
        canvas.text({sidebar.x + 14.0f * scale, sidebar.y + 96.0f * scale}, "X",
                    9.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        canvas.text({sidebar.x + 65.0f * scale, sidebar.y + 96.0f * scale}, "Y",
                    9.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        canvas.text({sidebar.x + 116.0f * scale, sidebar.y + 96.0f * scale}, "Scale",
                    9.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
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
            selected || i == 0 ? ink : with_alpha(theme_.disabled, open_progress_));
        canvas.text({button.x + (icon_drawn ? 32.0f : 9.0f) * scale, button.y + 10.0f * scale}, labels[i],
                    10.0f * scale, selected || i == 0 ? ink : with_alpha(theme_.disabled, open_progress_),
                    TextWeight::regular);
    }

    canvas.text({sidebar.x + 12.0f * scale, sidebar.y + 250.0f * scale}, "ELEMENTS",
                9.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::semibold);
    const Rect element_list{sidebar.x + 8.0f * scale, sidebar.y + 270.0f * scale,
                            sidebar.width - 16.0f * scale,
                            std::max(0.0f, sidebar.height - 282.0f * scale)};
    canvas.push_clip(element_list);
    for (std::size_t i = 0; i < elements.size(); ++i) {
        const auto& element = elements[i];
        const Rect row{element_list.x,
                       element_list.y + static_cast<float>(i) * 26.0f * scale - hud_list_scroll_,
                       element_list.width, 24.0f * scale};
        if (row.y + row.height < element_list.y || row.y > element_list.y + element_list.height) continue;
        if (element.id == selected_id)
            canvas.fill_rounded_rect(row, with_alpha(theme_.elevated, open_progress_), 4.0f * scale);
        canvas.text({row.x + 7.0f * scale, row.y + 7.0f * scale}, element.label,
                    9.0f * scale, element.visible ? ink : with_alpha(theme_.muted, open_progress_),
                    TextWeight::regular);
        if (!element.enabled || !element.visible || element.locked || element.simulated) {
            const std::string_view state = !element.enabled ? "Off"
                : !element.visible ? "Hidden" : element.locked ? "Locked" : "[SIM]";
            canvas.text({row.x + row.width - 44.0f * scale, row.y + 7.0f * scale}, state,
                        8.0f * scale, with_alpha(theme_.muted, open_progress_), TextWeight::regular);
        }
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

void ClickGui::draw_global_settings(Canvas& canvas, const Layout& layout, Color ink) {
    const float scale = layout.scale;
    canvas.text({layout.settings_list.x, layout.settings_list.y + 2.0f * scale},
                "Settings", 17.0f * scale, ink, TextWeight::semibold);
    canvas.text({layout.settings_list.x, layout.settings_list.y + 28.0f * scale},
                "Standalone harness settings are active; Minecraft integration is not connected.", 11.0f * scale,
                with_alpha(theme_.muted, open_progress_), TextWeight::regular);
    const float start_y = layout.settings_list.y + 60.0f * scale;
    const float control_x = layout.settings_list.x + layout.settings_list.width - 180.0f * scale;
    const std::array<std::string_view, 5> labels{
        "Grain opacity", "Grain texture", "Animations", "UI scale", "ClickGUI keybind"
    };
    for (std::size_t i = 0; i < labels.size(); ++i) {
        const float y = start_y + static_cast<float>(i) * 62.0f * scale;
        const Rect row{layout.settings_list.x, y, layout.settings_list.width, 54.0f * scale};
        canvas.fill_rounded_rect(row, with_alpha(theme_.surface, open_progress_), 6.0f * scale);
        canvas.text({row.x + 12.0f * scale, row.y + 9.0f * scale}, labels[i],
                    11.0f * scale, ink, TextWeight::semibold);
    }
    const Rect grain_track{layout.settings_list.x + layout.settings_list.width - 210.0f * scale,
                           start_y + 25.0f * scale, 160.0f * scale, 6.0f * scale};
    canvas.fill_rounded_rect(grain_track, with_alpha(theme_.disabled, open_progress_), 3.0f * scale);
    canvas.fill_rounded_rect({grain_track.x, grain_track.y,
                              grain_track.width * (theme_.grain_opacity / 0.1f), grain_track.height},
                             with_alpha(theme_.accent, open_progress_), 3.0f * scale);
    canvas.fill_rounded_rect({grain_track.x + grain_track.width * (theme_.grain_opacity / 0.1f) -
                                  5.0f * scale, grain_track.y - 4.0f * scale,
                              10.0f * scale, 14.0f * scale},
                             with_alpha(theme_.text, open_progress_), 5.0f * scale);
    std::array<char, 48> opacity_buffer{};
    const auto opacity_text = number_text(theme_.grain_opacity * 100.0f, opacity_buffer, 1);
    canvas.text({grain_track.x + grain_track.width + 10.0f * scale, start_y + 18.0f * scale},
                opacity_text, 9.0f * scale, ink, TextWeight::regular);

    const Rect texture_button{control_x, start_y + 72.0f * scale, 160.0f * scale, 34.0f * scale};
    canvas.fill_rounded_rect(texture_button, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
    canvas.text({texture_button.x + 12.0f * scale, texture_button.y + 11.0f * scale},
                theme_.grain_texture == GrainTexture::soft ? "Soft grain" : "Standard grain",
                10.0f * scale, ink, TextWeight::regular);

    const Rect animation_button{control_x, start_y + 134.0f * scale, 160.0f * scale, 34.0f * scale};
    canvas.fill_rounded_rect(animation_button,
                             with_alpha(animations_enabled_ ? theme_.accent : theme_.disabled, open_progress_),
                             5.0f * scale);
    canvas.text({animation_button.x + 12.0f * scale, animation_button.y + 11.0f * scale},
                animations_enabled_ ? "Enabled" : "Disabled", 10.0f * scale, ink, TextWeight::regular);

    const Rect scale_down{control_x + 38.0f * scale, start_y + 196.0f * scale,
                          48.0f * scale, 34.0f * scale};
    const Rect scale_up{control_x + 94.0f * scale, start_y + 196.0f * scale,
                        48.0f * scale, 34.0f * scale};
    canvas.fill_rounded_rect(scale_down, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
    canvas.fill_rounded_rect(scale_up, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
    canvas.text({scale_down.x + 20.0f * scale, scale_down.y + 10.0f * scale}, "-",
                12.0f * scale, ink, TextWeight::semibold);
    canvas.text({scale_up.x + 20.0f * scale, scale_up.y + 10.0f * scale}, "+",
                12.0f * scale, ink, TextWeight::semibold);
    std::array<char, 48> scale_buffer{};
    canvas.text({scale_up.x + 54.0f * scale, scale_up.y + 11.0f * scale},
                number_text(ui_scale_, scale_buffer, 2), 9.0f * scale, ink, TextWeight::regular);

    const Rect keybind_button{control_x, start_y + 258.0f * scale, 160.0f * scale, 34.0f * scale};
    canvas.fill_rounded_rect(keybind_button, with_alpha(theme_.elevated, open_progress_), 5.0f * scale);
    std::array<char, 48> key_buffer{};
    const std::string_view key_label = capturing_gui_keybind_ ? std::string_view("Press a key...")
        : gui_toggle_key_ == 0xA1 ? std::string_view("Right Shift")
                                  : number_text(gui_toggle_key_, key_buffer);
    canvas.text({keybind_button.x + 10.0f * scale, keybind_button.y + 11.0f * scale},
                key_label, 10.0f * scale, ink, TextWeight::regular);
    if (capturing_gui_keybind_) {
        canvas.text({layout.settings_list.x, start_y + 320.0f * scale},
                    "Press a key; Escape cancels.", 10.0f * scale,
                    with_alpha(theme_.accent, open_progress_), TextWeight::regular);
    }
}

} // namespace aqua::ui
