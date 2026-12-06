#include "aqua/clickgui.hpp"
#include "aqua/emote_wheel.hpp"
#include "aqua/hud_studio.hpp"
#include "aqua/hud_widgets.hpp"
#include "aqua/hud_module_registry.hpp"
#include "aqua/input_state.hpp"
#include "aqua/module_registry.hpp"
#include "harness_state.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class RecordingCanvas final : public aqua::ui::Canvas {
public:
    struct ImageRequest {
        aqua::ui::ResourceId id;
        aqua::ui::Rect destination;
        aqua::ui::ImageFit fit;
        float opacity;
    };
    struct LineRequest {
        aqua::ui::Point from;
        aqua::ui::Point to;
        aqua::ui::Color color;
    };

    void fill_rounded_rect(aqua::ui::Rect rect, aqua::ui::Color color, float radius) override {
        fills.push_back(rect);
        fill_colors.push_back(color);
        fill_radii.push_back(radius);
    }

    void stroke_rounded_rect(aqua::ui::Rect rect, aqua::ui::Color color, float, float) override {
        stroke_rects.push_back(rect);
        stroke_colors.push_back(color);
    }
    void line(aqua::ui::Point from, aqua::ui::Point to, aqua::ui::Color color, float) override {
        lines.push_back({from, to, color});
    }

    void draw_text(aqua::ui::Point origin, std::string_view value,
                   const aqua::ui::TextStyle& style) override {
        labels.emplace_back(value);
        label_origins.push_back(origin);
        font_families.emplace_back(style.family);
        font_sizes.push_back(style.size);
        text_colors.push_back(style.color);
    }

    aqua::ui::TextMetrics measure_text(std::string_view value,
                                       const aqua::ui::TextStyle& style) override {
        const float glyph_width = style.size * 0.55f;
        const float line_height = style.size * 1.25f;
        float line_width = 0.0f;
        float widest_line = 0.0f;
        float lines = 1.0f;
        for (const char character : value) {
            if (character == '\n' || (style.wrap && line_width + glyph_width > style.max_width)) {
                widest_line = std::max(widest_line, line_width);
                line_width = character == '\n' ? 0.0f : glyph_width;
                lines += 1.0f;
            } else {
                line_width += glyph_width;
            }
        }
        widest_line = std::max(widest_line, line_width);
        return {widest_line, std::min(lines * line_height, style.max_height), style.size * 0.82f};
    }

    bool draw_image(aqua::ui::ResourceId id, aqua::ui::Rect destination,
                    aqua::ui::ImageFit fit, float opacity) override {
        images.push_back({id, destination, fit, opacity});
        return false;
    }

    bool draw_image_file(const std::filesystem::path& path, aqua::ui::Rect,
                         aqua::ui::ImageFit, float) override {
        file_images.push_back(path);
        return true;
    }

    bool draw_icon(aqua::ui::ResourceId id, aqua::ui::Rect, aqua::ui::Color) override {
        icons.push_back(id);
        return false;
    }

    void push_clip(aqua::ui::Rect rect) override { clips.push_back(rect); }
    void pop_clip() override {}

    std::vector<aqua::ui::Rect> fills;
    std::vector<aqua::ui::Color> fill_colors;
    std::vector<aqua::ui::Rect> stroke_rects;
    std::vector<aqua::ui::Color> stroke_colors;
    std::vector<LineRequest> lines;
    std::vector<std::string> labels;
    std::vector<aqua::ui::Point> label_origins;
    std::vector<std::string> font_families;
    std::vector<float> font_sizes;
    std::vector<aqua::ui::Color> text_colors;
    std::vector<float> fill_radii;
    std::vector<ImageRequest> images;
    std::vector<std::filesystem::path> file_images;
    std::vector<aqua::ui::ResourceId> icons;
    std::vector<aqua::ui::Rect> clips;
};

std::optional<aqua::ui::Color> fill_color_at(const RecordingCanvas& canvas,
                                              float width, float height, float y) {
    for (std::size_t i = 0; i < canvas.fills.size(); ++i) {
        const auto& rect = canvas.fills[i];
        if (std::abs(rect.width - width) < 0.01f &&
            std::abs(rect.height - height) < 0.01f &&
            std::abs(rect.y - y) < 0.01f) {
            return canvas.fill_colors[i];
        }
    }
    return std::nullopt;
}

std::optional<aqua::ui::Rect> fill_rect_at(const RecordingCanvas& canvas,
                                           float width, float height, float y) {
    for (const auto& rect : canvas.fills) {
        if (std::abs(rect.width - width) < 0.01f &&
            std::abs(rect.height - height) < 0.01f &&
            std::abs(rect.y - y) < 0.01f) {
            return rect;
        }
    }
    return std::nullopt;
}

std::optional<aqua::ui::Rect> drawer_rect_at(const RecordingCanvas& canvas) {
    for (const auto& rect : canvas.fills) {
        if (std::abs(rect.y - 344.0f) < 0.01f &&
            std::abs(rect.height - 512.0f) < 0.01f &&
            rect.width > 0.0f && rect.width <= 340.0f) {
            return rect;
        }
    }
    return std::nullopt;
}

std::optional<aqua::ui::Color> stroke_color_at(const RecordingCanvas& canvas,
                                                float x, float y, float width, float height) {
    for (std::size_t i = 0; i < canvas.stroke_rects.size(); ++i) {
        const auto& rect = canvas.stroke_rects[i];
        if (std::abs(rect.x - x) < 0.01f && std::abs(rect.y - y) < 0.01f &&
            std::abs(rect.width - width) < 0.01f &&
            std::abs(rect.height - height) < 0.01f) {
            return canvas.stroke_colors[i];
        }
    }
    return std::nullopt;
}

float color_distance(aqua::ui::Color left, aqua::ui::Color right) {
    const float red = static_cast<float>(left.red) - right.red;
    const float green = static_cast<float>(left.green) - right.green;
    const float blue = static_cast<float>(left.blue) - right.blue;
    return std::sqrt(red * red + green * green + blue * blue);
}

class TestResourceBackend final : public aqua::ui::ResourceBackend {
public:
    aqua::ui::ResourceLoadResult load(std::string_view resource_root,
                                      const aqua::ui::ResourceDescriptor& descriptor) override {
        roots.emplace_back(resource_root);
        if (descriptor.id == aqua::ui::ResourceId::aqua_logo) return {false, "logo is unavailable"};
        return {true, {}};
    }

    void unload(aqua::ui::ResourceId) noexcept override {
        ++unloaded;
    }

    std::vector<std::string> roots;
    std::size_t unloaded{};
};

aqua::modules::ModuleDescriptor make_module(std::string id, std::string name, std::string category) {
    using namespace aqua::modules;
    return {
        std::move(id),
        std::move(name),
        "Registered test descriptor; it has no game-side behavior.",
        std::move(category),
        false,
        {
            {"enabled_option", "Enabled option", "A test toggle.", SettingKind::toggle,
             false, false, {}, false},
            {"strength", "Strength", "A bounded test value.", SettingKind::slider,
             5.0, 5.0, SliderRange{0.0, 10.0}, false},
            {"mode", "Mode", "A test dropdown.", SettingKind::dropdown,
             std::string("First"), std::string("First"),
             DropdownOptions{{"First", "Second"}}, false},
            {"activation_key", "Activation key", "A test keybind.", SettingKind::keybind,
             KeybindValue{}, KeybindValue{}, {}, false},
            {"tint", "Tint", "A test color.", SettingKind::color,
             ColorValue{255, 255, 255, 255}, ColorValue{255, 255, 255, 255}, {}, false},
            {"planned_option", "Planned option", "Not active yet.", SettingKind::toggle,
             false, false, {}, true}
        }
    };
}

aqua::input::Event pointer_event(aqua::input::EventType type, float x, float y,
                                 aqua::input::MouseButton button = aqua::input::MouseButton::left) {
    aqua::input::Event event;
    event.type = type;
    event.x = x;
    event.y = y;
    event.button = button;
    return event;
}

void test_registry_validation_and_reset() {
    using namespace aqua::modules;
    ModuleRegistry registry;
    require(registry.register_module(make_module("alpha", "Alpha module", "Visual")) == RegistryError::none,
            "valid module should register");
    require(registry.register_module(make_module("alpha", "Duplicate", "Visual")) == RegistryError::duplicate_id,
            "duplicate module IDs should fail");
    require(registry.set_value("alpha", "strength", 11.0) == RegistryError::value_out_of_range,
            "slider values must respect declared bounds");
    require(registry.set_value("alpha", "strength", true) == RegistryError::wrong_value_type,
            "setting types must be checked");
    require(registry.set_value("alpha", "mode", std::string("Missing")) == RegistryError::option_not_found,
            "dropdown values must be declared options");
    require(registry.set_value("alpha", "planned_option", true) == RegistryError::planned_setting,
            "planned settings must not mutate");
    auto preview = make_module("preview", "Preview module", "HUD");
    preview.availability = ModuleAvailability::preview_only;
    require(registry.register_module(std::move(preview)) == RegistryError::none &&
            registry.set_enabled("preview", true) == RegistryError::module_unavailable,
            "preview-only modules must not report active runtime behavior");
    require(registry.set_value("alpha", "enabled_option", true) == RegistryError::none,
            "valid setting changes should succeed");
    require(registry.reset_setting("alpha", "enabled_option") == RegistryError::none,
            "settings should reset");
    const auto* setting = registry.find_setting("alpha", "enabled_option");
    require(setting != nullptr && std::get<bool>(setting->value) == false,
            "reset should restore the schema default");
}

void test_input_state_transitions() {
    aqua::input::InputState state;
    require(state.press_key(0xA1) && state.is_key_down(0xA1),
            "a newly pressed right-side modifier should become active");
    require(!state.press_key(0xA1),
            "repeated key-down messages must not create additional transitions");
    require(state.press_key(0xA0) && state.is_key_down(0xA0) && state.is_key_down(0xA1),
            "left and right modifiers should be tracked independently");
    require(state.release_key(0xA1) && !state.is_key_down(0xA1) && state.is_key_down(0xA0),
            "releasing one modifier must not release the other");
    require(!state.release_key(0xA1),
            "duplicate key-up messages must not create additional transitions");
    require(state.press_mouse_button(aqua::input::MouseButton::left) &&
            state.any_mouse_button_down(),
            "mouse button state should transition on press");
    require(!state.press_mouse_button(aqua::input::MouseButton::left),
            "duplicate mouse-down messages must not create extra clicks");
    require(state.press_mouse_button(aqua::input::MouseButton::right),
            "mouse buttons should be tracked independently");
    state.release_all();
    require(!state.is_key_down(0xA0) && !state.is_key_down(0xA1) &&
            !state.any_mouse_button_down(),
            "focus-loss cleanup should clear every held input");
}

void test_resource_catalog_and_fallbacks() {
    using namespace aqua::ui;
    const auto resources = aqua_ui_resources();
    require(resources.size() == static_cast<std::size_t>(ResourceId::count),
            "resource manifest should cover every declared resource ID");
    require(resources.front().relative_path == "branding/logo.png" &&
            resources.front().kind == ResourceKind::raster_texture && resources.front().optional,
            "Aqua logo should be registered as an optional raster resource");
    require(resources[1].relative_path == "textures/aqua-grain.png" &&
            resources[2].relative_path == "textures/aqua-grain-soft.png",
            "both supplied grain variants should be registered");

    ResourceCatalog catalog;
    TestResourceBackend backend;
    const auto report = catalog.load_all(backend, "ui-resources");
    require(report.loaded == resources.size() - 1 && report.optional_failures == 1 &&
            report.required_failures == 0,
            "optional resource failures must not block other registered resources");
    require(catalog.status(ResourceId::aqua_logo) == ResourceStatus::failed &&
            catalog.error(ResourceId::aqua_logo) == "logo is unavailable",
            "resource failures should retain explicit status and diagnostics");
    require(catalog.status(ResourceId::nav_modules) == ResourceStatus::loaded &&
            backend.roots.size() == resources.size() && backend.roots.front() == "ui-resources",
            "catalog should register each relative resource against the supplied root");
    const std::array<std::pair<ResourceId, std::string_view>, 13> new_icons{{
        {ResourceId::nav_profiles, "icons/nav-profiles.svg"},
        {ResourceId::cat_utility, "icons/cat-utility.svg"},
        {ResourceId::cat_info, "icons/cat-info.svg"},
        {ResourceId::cat_input, "icons/cat-input.svg"},
        {ResourceId::cat_interface, "icons/cat-interface.svg"},
        {ResourceId::module_stopwatch, "icons/module-stopwatch.svg"},
        {ResourceId::module_hourglass, "icons/module-hourglass.svg"},
        {ResourceId::module_music, "icons/module-music.svg"},
        {ResourceId::module_notes, "icons/module-notes.svg"},
        {ResourceId::module_tag, "icons/module-tag.svg"},
        {ResourceId::module_history, "icons/module-history.svg"},
        {ResourceId::module_crosshair, "icons/module-crosshair.svg"},
        {ResourceId::module_camera, "icons/module-camera.svg"}
    }};
    for (const auto& [id, path] : new_icons) {
        const auto descriptor = std::find_if(resources.begin(), resources.end(),
            [id](const ResourceDescriptor& item) { return item.id == id; });
        require(descriptor != resources.end() && descriptor->relative_path == path &&
                descriptor->kind == ResourceKind::svg_icon &&
                catalog.status(id) == ResourceStatus::loaded,
                "new module SVGs should be registered and loaded by the resource catalog");
    }
    catalog.unload_all(backend);
    require(backend.unloaded == report.loaded &&
            catalog.status(ResourceId::nav_modules) == ResourceStatus::not_loaded,
            "loaded resources should be released and reset for renderer shutdown");

    aqua::modules::ModuleRegistry registry;
    ClickGui gui;
    require(std::abs(gui.grain_opacity()) < 0.0001f,
            "grain should default to disabled");
    require(gui.set_grain_opacity(0.08f) && std::abs(gui.grain_opacity() - 0.08f) < 0.0001f,
            "grain opacity should be configurable");
    require(!gui.set_grain_opacity(std::numeric_limits<float>::quiet_NaN()) &&
            std::abs(gui.grain_opacity() - 0.08f) < 0.0001f,
            "non-finite grain opacity should be rejected without changing the setting");
    require(gui.set_grain_opacity(1.0f) && std::abs(gui.grain_opacity() - 0.1f) < 0.0001f,
            "grain opacity should be capped at a restrained maximum");
    gui.set_grain_opacity(0.025f);
    gui.open();
    RecordingCanvas canvas;
    gui.render(canvas, registry, {1920.0f, 1080.0f, 1.0f}, 0.1f);

    bool found_logo_contain = false;
    bool found_soft_grain = false;
    bool found_standard_fallback = false;
    for (const auto& image : canvas.images) {
        if (image.id == ResourceId::aqua_logo) {
            found_logo_contain = image.fit == ImageFit::contain;
        }
        if (image.id == ResourceId::grain_soft) {
            found_soft_grain = image.fit == ImageFit::tile && image.opacity > 0.0f &&
                               image.opacity <= 0.025f;
        }
        found_standard_fallback = found_standard_fallback || image.id == ResourceId::grain;
    }
    require(found_logo_contain, "logo draw requests must preserve aspect ratio using contain fit");
    bool found_brand_fallback = false;
    bool found_search_fallback = false;
    for (const auto& label : canvas.labels) found_brand_fallback = found_brand_fallback || label == "Aqua";
    for (const auto& label : canvas.labels) {
        found_search_fallback = found_search_fallback || label == "Search modules...";
    }
    require(found_brand_fallback && found_search_fallback,
            "failed image/icon drawing should leave branding and search controls usable");
    require(!canvas.font_families.empty() &&
            std::all_of(canvas.font_families.begin(), canvas.font_families.end(),
                        [](const auto& family) { return family == "Inter"; }),
            "UI text should request the Inter font family");
}

void test_new_module_icons_render() {
    using namespace aqua;
    modules::ModuleRegistry registry;
    const std::array<std::pair<std::string_view, ui::ResourceId>, 8> module_icons{{
        {"hud.stopwatch", ui::ResourceId::module_stopwatch},
        {"hud.countdown", ui::ResourceId::module_hourglass},
        {"hud.now_playing", ui::ResourceId::module_music},
        {"hud.notes", ui::ResourceId::module_notes},
        {"hud.custom_label", ui::ResourceId::module_tag},
        {"hud.key_history", ui::ResourceId::module_history},
        {"hud.crosshair", ui::ResourceId::module_crosshair},
        {"hud.screenshot", ui::ResourceId::module_camera}
    }};
    for (const auto& module : module_icons) {
        require(registry.register_module(
                    make_module(std::string(module.first), std::string(module.first), "Utility")) ==
                    modules::RegistryError::none,
                "new icon test module should register");
    }
    for (const auto category : {"Info", "Input", "Interface"}) {
        require(registry.register_module(make_module(
                    std::string("category.") + category, category, category)) ==
                    modules::RegistryError::none,
                "category icon test module should register");
    }

    ui::ClickGui gui;
    gui.open();
    RecordingCanvas canvas;
    gui.render(canvas, registry, {1920.0f, 1080.0f, 1.0f}, 0.1f);
    for (const auto& module : module_icons) {
        require(std::find(canvas.icons.begin(), canvas.icons.end(), module.second) != canvas.icons.end(),
                "each new module icon should be requested while drawing its menu card");
    }
    for (const auto icon : {ui::ResourceId::cat_utility, ui::ResourceId::cat_info,
                            ui::ResourceId::cat_input, ui::ResourceId::cat_interface,
                            ui::ResourceId::nav_profiles}) {
        require(std::find(canvas.icons.begin(), canvas.icons.end(), icon) != canvas.icons.end(),
                "category and Profiles icons should be requested while drawing the menu");
    }
}

void test_not_implemented_modules_hidden() {
    using namespace aqua;
    modules::ModuleRegistry registry;

    auto hidden_category = make_module("internal.unavailable", "Unavailable implementation",
                                      "Unavailable");
    hidden_category.availability = modules::ModuleAvailability::not_implemented;
    require(registry.register_module(std::move(hidden_category)) == modules::RegistryError::none,
            "not-implemented module should remain registered for the test");

    auto hidden_shared = make_module("internal.shared", "Hidden shared implementation", "Shared");
    hidden_shared.availability = modules::ModuleAvailability::not_implemented;
    require(registry.register_module(std::move(hidden_shared)) == modules::RegistryError::none,
            "hidden shared-category module should register");

    for (int index = 0; index < 16; ++index) {
        auto hidden = make_module("internal.extra." + std::to_string(index),
                                  "Hidden extra " + std::to_string(index), "Unavailable");
        hidden.availability = modules::ModuleAvailability::not_implemented;
        require(registry.register_module(std::move(hidden)) == modules::RegistryError::none,
                "additional not-implemented module should register");
    }

    require(registry.register_module(make_module("visible", "Visible module", "Shared")) ==
                modules::RegistryError::none,
            "implemented module sharing a hidden category should register");
    auto preview = make_module("preview", "Preview-only module", "Preview");
    preview.availability = modules::ModuleAvailability::preview_only;
    require(registry.register_module(std::move(preview)) == modules::RegistryError::none,
            "preview-only module should register");

    ui::ClickGui gui;
    gui.set_animations_enabled(false);
    gui.set_ui_scale(1.0f); // geometry assertions below use the unit-scale layout
    gui.open();
    const ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    RecordingCanvas canvas;
    gui.render(canvas, registry, viewport, 0.016f);
    const auto has_label = [&canvas](std::string_view expected) {
        return std::find(canvas.labels.begin(), canvas.labels.end(), expected) != canvas.labels.end();
    };
    require(!has_label("Unavailable implementation") &&
            !has_label("Hidden shared implementation") &&
            !has_label("Unavailable") &&
            has_label("Visible module") && has_label("Preview-only module"),
            "the browser should omit not-implemented modules but retain available and preview entries");
    require(std::count(canvas.labels.begin(), canvas.labels.end(), "Shared") == 1,
            "category enumeration should ignore hidden entries when choosing the category label");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 500.0f, 420.0f),
                     registry, viewport);
    require(gui.category_filter() == "Shared",
            "a visible category should remain selectable when a hidden entry declares it first");
    input::Event scroll;
    scroll.type = input::EventType::scroll;
    scroll.x = 700.0f;
    scroll.y = 500.0f;
    scroll.scroll_delta = -50.0f;
    gui.handle_event(scroll, registry, viewport);
    gui.handle_event(pointer_event(input::EventType::pointer_down, 836.0f, 368.0f),
                     registry, viewport);
    require(registry.find_module("visible")->enabled &&
            !registry.find_module("internal.shared")->enabled,
            "hidden entries should neither occupy hit-test slots nor affect module scrolling");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1100.0f, 236.0f),
                     registry, viewport);
    input::Event search;
    search.type = input::EventType::text_input;
    search.text = "Hidden shared";
    gui.handle_event(search, registry, viewport);
    canvas.labels.clear();
    gui.render(canvas, registry, viewport, 0.016f);
    require(!has_label("Hidden shared implementation"),
            "search should not reveal a not-implemented module");

    modules::ModuleRegistry only_hidden_registry;
    auto only_hidden = make_module("internal.only", "Only hidden module", "Internal");
    only_hidden.availability = modules::ModuleAvailability::not_implemented;
    require(only_hidden_registry.register_module(std::move(only_hidden)) ==
                modules::RegistryError::none,
            "hidden-only registry should contain its internal module");
    ui::ClickGui hidden_only_gui;
    hidden_only_gui.set_animations_enabled(false);
    hidden_only_gui.open();
    RecordingCanvas hidden_only_canvas;
    hidden_only_gui.render(hidden_only_canvas, only_hidden_registry, viewport, 0.016f);
    require(std::find(hidden_only_canvas.labels.begin(), hidden_only_canvas.labels.end(),
                      "No native modules are available.") != hidden_only_canvas.labels.end() &&
            std::find(hidden_only_canvas.labels.begin(), hidden_only_canvas.labels.end(),
                      "Only hidden module") == hidden_only_canvas.labels.end(),
            "a registry containing only hidden modules should show no module details");
}

void test_toasts() {
    using namespace aqua;
    modules::ModuleRegistry registry;
    ui::ClickGui gui;
    gui.open();
    const ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    gui.push_toast("Profile saved", "My profile");
    RecordingCanvas canvas;
    gui.render(canvas, registry, viewport, 0.1f);
    require(std::find(canvas.labels.begin(), canvas.labels.end(), "Profile saved") != canvas.labels.end() &&
            std::find(canvas.labels.begin(), canvas.labels.end(), "My profile") != canvas.labels.end(),
            "a pushed toast must be drawn while the GUI is open");
    for (int i = 0; i < 50; ++i) {
        RecordingCanvas frame;
        gui.render(frame, registry, viewport, 0.1f);
    }
    RecordingCanvas after;
    gui.render(after, registry, viewport, 0.1f);
    require(std::find(after.labels.begin(), after.labels.end(), "Profile saved") == after.labels.end(),
            "a toast must expire after a few seconds");
}

void test_profiles_tab() {
    using namespace aqua;
    modules::ModuleRegistry registry;
    ui::ClickGui gui;
    gui.set_ui_scale(1.0f); // hard-coded navigation coordinates below use the unit-scale layout
    gui.set_available_profiles({"Default"});
    gui.open();
    const ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    gui.handle_event(pointer_event(input::EventType::pointer_down, 820.0f, 236.0f),
                     registry, viewport);
    require(gui.screen() == ui::Screen::profiles,
            "Profiles should be available from the top navigation");

    RecordingCanvas canvas;
    gui.render(canvas, registry, viewport, 0.1f);
    require(std::find(canvas.labels.begin(), canvas.labels.end(), "Profiles") != canvas.labels.end() &&
            std::find(canvas.labels.begin(), canvas.labels.end(), "Default") != canvas.labels.end(),
            "the Profiles page should show its title and available profile names");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 516.0f, 379.0f),
                     registry, viewport);
    ui::ClickGui::ProfileCommand command{};
    std::string name;
    require(gui.take_profile_command(command, name) &&
            command == ui::ClickGui::ProfileCommand::save_new && name.empty(),
            "Save new profile should emit a one-shot save command");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 500.0f, 448.0f),
                     registry, viewport);
    require(gui.take_profile_command(command, name) &&
            command == ui::ClickGui::ProfileCommand::load_named && name == "Default",
            "Selecting a listed profile should emit its load command");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 700.0f, 379.0f),
                     registry, viewport);
    require(gui.take_profile_command(command, name) &&
            command == ui::ClickGui::ProfileCommand::reset_defaults,
            "Reset defaults should emit a one-shot profile command");
    require(!gui.take_profile_command(command, name),
            "profile commands should be consumed only once");
}

void test_clickgui_interactions() {
    using namespace aqua;
    modules::ModuleRegistry registry;
    require(registry.register_module(make_module("alpha", "Alpha module", "Visual")) == modules::RegistryError::none,
            "test module registration failed");
    auto other = make_module("beta", "Beta module", "Utility");
    require(registry.register_module(std::move(other)) == modules::RegistryError::none,
            "second test module registration failed");

    ui::ClickGui gui;
    gui.set_ui_scale(1.0f); // coordinate assertions below use the unit-scale layout
    gui.open();
    const ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    RecordingCanvas canvas;
    gui.render(canvas, registry, viewport, 0.1f);
    require(!canvas.fills.empty(), "visible GUI should emit structural draw commands");
    require(std::abs(canvas.fills.front().x - 410.0f) < 0.01f,
            "panel should be centered at the reference resolution");
    const auto search_label = std::find(canvas.labels.begin(), canvas.labels.end(), "Search modules...");
    require(search_label != canvas.labels.end(),
            "search input placeholder should be rendered");

    require(gui.handle_event(pointer_event(input::EventType::pointer_down, 1100.0f, 236.0f), registry, viewport),
            "open GUI should consume pointer input");
    input::Event search_text;
    search_text.type = input::EventType::text_input;
    search_text.text = "ALPHA";
    gui.handle_event(search_text, registry, viewport);
    require(gui.search_query() == "ALPHA", "search text should be captured");

    canvas.labels.clear();
    gui.render(canvas, registry, viewport, 1.0f);
    bool found_alpha = false;
    bool found_beta = false;
    for (const auto& label : canvas.labels) {
        found_alpha = found_alpha || label == "Alpha module";
        found_beta = found_beta || label == "Beta module";
    }
    require(found_alpha && !found_beta, "module search should filter names without case sensitivity");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1100.0f, 236.0f,
                                   input::MouseButton::right), registry, viewport);
    gui.handle_event(pointer_event(input::EventType::pointer_down, 500.0f, 420.0f), registry, viewport);
    require(gui.search_query().empty() && gui.category_filter() == "Visual",
            "category filtering should use registered module categories");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 840.0f, 372.0f), registry, viewport);
    const auto* alpha = registry.find_module("alpha");
    require(alpha != nullptr && alpha->enabled, "module row toggle should update registry state");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 885.0f, 372.0f), registry, viewport);
    require(gui.screen() == ui::Screen::modules && gui.selected_module_id() == "alpha",
            "settings action should select the module in the right-hand settings pane");
    for (int frame = 0; frame < 6; ++frame) gui.render(canvas, registry, viewport, 0.1f);

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1350.0f, 455.0f), registry, viewport);
    const auto* toggle = registry.find_setting("alpha", "enabled_option");
    require(toggle != nullptr && std::get<bool>(toggle->value),
            "module setting toggle should update its typed value");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1410.0f, 531.0f), registry, viewport);
    input::Event slider_release = pointer_event(input::EventType::pointer_up, 1410.0f, 531.0f);
    gui.handle_event(slider_release, registry, viewport);
    const auto* slider = registry.find_setting("alpha", "strength");
    require(slider != nullptr && std::get<double>(slider->value) > 9.0,
            "slider dragging should update the setting within its declared range");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1445.0f, 516.0f), registry, viewport);
    input::Event numeric_text;
    numeric_text.type = input::EventType::text_input;
    numeric_text.text = "3.5";
    gui.handle_event(numeric_text, registry, viewport);
    input::Event enter;
    enter.type = input::EventType::key_down;
    enter.key = input::Key::enter;
    gui.handle_event(enter, registry, viewport);
    slider = registry.find_setting("alpha", "strength");
    require(slider != nullptr && std::abs(std::get<double>(slider->value) - 3.5) < 0.001,
            "numeric slider entry should update the typed setting");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1350.0f, 579.0f), registry, viewport);
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1350.0f, 648.0f), registry, viewport);
    const auto* dropdown = registry.find_setting("alpha", "mode");
    require(dropdown != nullptr && std::get<std::string>(dropdown->value) == "Second",
            "dropdown option selection should update the setting");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1350.0f, 641.0f), registry, viewport);
    input::Event key;
    key.type = input::EventType::key_down;
    key.key_code = 65;
    key.control = true;
    gui.handle_event(key, registry, viewport);
    const auto* keybind = registry.find_setting("alpha", "activation_key");
    require(keybind != nullptr && std::get<modules::KeybindValue>(keybind->value).key_code == 65,
            "keybind capture should store the selected key");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1350.0f, 703.0f), registry, viewport);
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1336.0f, 738.0f), registry, viewport);
    const auto* color = registry.find_setting("alpha", "tint");
    require(color != nullptr && std::get<modules::ColorValue>(color->value).blue == 176,
            "color palette selection should update the setting");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1200.0f, 703.0f,
                                   input::MouseButton::right), registry, viewport);
    color = registry.find_setting("alpha", "tint");
    require(color != nullptr && std::get<modules::ColorValue>(color->value).red == 255 &&
            std::get<modules::ColorValue>(color->value).green == 255,
            "right-click reset should restore the color default");

    input::Event escape;
    escape.type = input::EventType::key_down;
    escape.key = input::Key::escape;
    gui.handle_event(escape, registry, viewport);
    require(!gui.target_visible(), "Escape should close the GUI from the modules screen");
    gui.close();
    canvas.fills.clear();
    gui.render(canvas, registry, viewport, 0.016f);
    require(gui.render_active() && !canvas.fills.empty(),
            "closing the GUI should continue drawing during its fade-out");
    for (int frame = 0; frame < 5; ++frame) gui.render(canvas, registry, viewport, 0.1f);
    require(!gui.render_active(), "the close animation should finish without leaving a visible panel");
    gui.open();

    ui::HudElement hidden_element;
    hidden_element.id = "hidden-test-element";
    hidden_element.label = "Hidden test element";
    hidden_element.x = 0.2f;
    hidden_element.y = 0.2f;
    hidden_element.width = 0.2f;
    hidden_element.height = 0.1f;
    hidden_element.visible = false;
    hidden_element.default_visible = false;
    require(gui.hud_studio().register_element(hidden_element), "test HUD descriptor should register");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 700.0f, 235.0f), registry, viewport);
    require(gui.screen() == ui::Screen::hud_editor, "HUD Studio should be a separate top-level screen");
    canvas.labels.clear();
    gui.render(canvas, registry, {1280.0f, 720.0f, 0.75f}, 0.016f);
    bool found_hud_hint = false;
    for (const auto& label : canvas.labels) {
        found_hud_hint = found_hud_hint ||
            label.find("Drag widgets to position") != std::string::npos;
    }
    require(found_hud_hint, "HUD preview must show the editor guidance hint");
    require(std::any_of(canvas.fills.begin(), canvas.fills.end(), [](const aqua::ui::Rect& rect) {
                return rect.height > 0.0f &&
                       std::abs(rect.width / rect.height - 16.0f / 9.0f) < 0.01f;
            }), "HUD preview should preserve the game's viewport aspect ratio");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1250.0f, 638.0f), registry, viewport);
    require(gui.hud_studio().selected_id() == "hidden-test-element",
            "HUD element list should allow selecting hidden elements");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1245.0f, 505.0f), registry, viewport);
    require(gui.hud_studio().elements().front().visible,
            "selected hidden HUD elements should be showable from the editor");

    gui.close();
    require(!gui.target_visible(), "close should disable the GUI input target");
}

void test_clickgui_animations() {
    using namespace aqua;
    modules::ModuleRegistry registry;
    require(registry.register_module(make_module("alpha", "Alpha module", "Visual")) ==
                modules::RegistryError::none,
            "animation test module should register");

    ui::ClickGui gui;
    gui.set_ui_scale(1.0f); // geometry assertions below use the unit-scale layout
    gui.open();
    const ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    RecordingCanvas canvas;
    gui.render(canvas, registry, viewport, 0.1f);
    gui.handle_event(pointer_event(input::EventType::pointer_move, 700.0f, 390.0f),
                     registry, viewport);
    canvas.fills.clear();
    canvas.fill_colors.clear();
    canvas.stroke_rects.clear();
    canvas.stroke_colors.clear();
    gui.render(canvas, registry, viewport, 0.01f);
    const auto early_hover = stroke_color_at(canvas, 622.0f, 344.0f, 284.0f, 76.0f);
    require(early_hover.has_value(),
            "hovering a module card should draw its animated accent border");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 840.0f, 368.0f),
                     registry, viewport);
    require(registry.find_module("alpha")->enabled,
            "animation test should enable the module through its card toggle");
    canvas.fills.clear();
    canvas.fill_colors.clear();
    canvas.stroke_rects.clear();
    canvas.stroke_colors.clear();
    gui.render(canvas, registry, viewport, 0.01f);
    const auto early_toggle = fill_color_at(canvas, 48.0f, 24.0f, 356.0f);
    require(early_toggle.has_value(),
            "module card toggle should render an animated color transition");

    canvas.fills.clear();
    canvas.fill_colors.clear();
    canvas.stroke_rects.clear();
    canvas.stroke_colors.clear();
    gui.render(canvas, registry, viewport, 0.1f);
    const auto late_toggle = fill_color_at(canvas, 48.0f, 24.0f, 356.0f);
    const auto late_hover = stroke_color_at(canvas, 622.0f, 344.0f, 284.0f, 76.0f);
    require(late_toggle.has_value() && late_hover.has_value() &&
            color_distance(*late_toggle, gui.theme().accent) <
                color_distance(*early_toggle, gui.theme().accent) &&
            color_distance(*late_hover, gui.theme().accent) <
                color_distance(*early_hover, gui.theme().accent),
            "toggle and card-hover states should advance over elapsed time");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 884.0f, 368.0f),
                     registry, viewport);
    canvas.fills.clear();
    canvas.fill_colors.clear();
    gui.render(canvas, registry, viewport, 0.02f);
    const auto opening_drawer = drawer_rect_at(canvas);
    require(opening_drawer.has_value() && opening_drawer->width < 340.0f,
            "the settings drawer should begin at an intermediate width");

    canvas.fills.clear();
    canvas.fill_colors.clear();
    gui.render(canvas, registry, viewport, 0.1f);
    const auto open_drawer = drawer_rect_at(canvas);
    require(open_drawer.has_value() && open_drawer->width > opening_drawer->width,
            "the settings drawer should slide toward its full width");

    const auto gear = fill_rect_at(canvas, 24.0f, 28.0f, 354.0f);
    require(gear.has_value(), "the selected card should keep its settings control visible");
    gui.handle_event(pointer_event(input::EventType::pointer_down,
                                   gear->x + gear->width * 0.5f,
                                   gear->y + gear->height * 0.5f),
                     registry, viewport);
    canvas.fills.clear();
    canvas.fill_colors.clear();
    gui.render(canvas, registry, viewport, 0.02f);
    const auto closing_drawer = drawer_rect_at(canvas);
    require(closing_drawer.has_value() && closing_drawer->width < open_drawer->width,
            "the settings drawer should animate closed after its gear is toggled");

    modules::ModuleRegistry reduced_registry;
    require(reduced_registry.register_module(make_module("alpha", "Alpha module", "Visual")) ==
                modules::RegistryError::none,
            "reduced-motion test module should register");
    ui::ClickGui reduced_motion_gui;
    reduced_motion_gui.set_ui_scale(1.0f); // geometry assertions below use the unit-scale layout
    reduced_motion_gui.set_animations_enabled(false);
    require(!reduced_motion_gui.animations_active(),
            "the interface animation switch should disable UI animation");
    reduced_motion_gui.set_animations_enabled(true);
    reduced_motion_gui.set_system_reduced_motion(true);
    require(!reduced_motion_gui.animations_active(),
            "the system reduced-motion preference should disable UI animation");
    reduced_motion_gui.open();
    reduced_motion_gui.handle_event(pointer_event(input::EventType::pointer_move, 700.0f, 390.0f),
                                     reduced_registry, viewport);
    RecordingCanvas reduced_canvas;
    reduced_motion_gui.render(reduced_canvas, reduced_registry, viewport, 0.01f);
    const auto reduced_hover = stroke_color_at(reduced_canvas, 622.0f, 344.0f, 284.0f, 76.0f);
    require(reduced_hover.has_value() &&
            reduced_hover->red == reduced_motion_gui.theme().accent.red &&
            reduced_hover->green == reduced_motion_gui.theme().accent.green &&
            reduced_hover->blue == reduced_motion_gui.theme().accent.blue,
            "reduced motion should apply the card-hover state immediately");

    reduced_motion_gui.handle_event(pointer_event(input::EventType::pointer_down, 840.0f, 368.0f),
                                    reduced_registry, viewport);
    reduced_canvas.fills.clear();
    reduced_canvas.fill_colors.clear();
    reduced_canvas.stroke_rects.clear();
    reduced_canvas.stroke_colors.clear();
    reduced_motion_gui.render(reduced_canvas, reduced_registry, viewport, 0.01f);
    const auto immediate_toggle = fill_color_at(reduced_canvas, 48.0f, 24.0f, 356.0f);
    require(immediate_toggle.has_value() &&
            immediate_toggle->red == reduced_motion_gui.theme().accent.red &&
            immediate_toggle->green == reduced_motion_gui.theme().accent.green &&
            immediate_toggle->blue == reduced_motion_gui.theme().accent.blue,
            "reduced motion should apply a module toggle immediately");

    reduced_motion_gui.handle_event(pointer_event(input::EventType::pointer_down, 884.0f, 368.0f),
                                    reduced_registry, viewport);
    reduced_canvas.fills.clear();
    reduced_canvas.fill_colors.clear();
    reduced_motion_gui.render(reduced_canvas, reduced_registry, viewport, 0.01f);
    const auto immediate_drawer = drawer_rect_at(reduced_canvas);
    require(immediate_drawer.has_value() &&
            std::abs(immediate_drawer->width - 340.0f) < 0.01f,
            "reduced motion should open the settings drawer without sliding");

    reduced_motion_gui.handle_event(pointer_event(input::EventType::pointer_down, 820.0f, 236.0f),
                                    reduced_registry, viewport);
    reduced_canvas.lines.clear();
    reduced_motion_gui.render(reduced_canvas, reduced_registry, viewport, 0.01f);
    require(std::any_of(reduced_canvas.lines.begin(), reduced_canvas.lines.end(),
                [](const RecordingCanvas::LineRequest& line) {
                    return std::abs(line.from.x - 776.0f) < 0.01f &&
                           std::abs(line.to.x - 860.0f) < 0.01f &&
                           std::abs(line.from.y - 254.0f) < 0.01f &&
                           std::abs(line.to.y - 254.0f) < 0.01f;
                }),
            "reduced motion should place the active tab underline immediately");
    reduced_motion_gui.close();
    reduced_motion_gui.render(reduced_canvas, reduced_registry, viewport, 0.01f);
    require(!reduced_motion_gui.render_active(),
            "reduced motion should close the panel without a fade");
}

void test_context_menu_and_appearance_settings() {
    using namespace aqua;
    modules::ModuleRegistry registry;
    require(registry.register_module(make_module("alpha", "Alpha module", "Visual")) ==
                modules::RegistryError::none,
            "context-menu test module should register");

    ui::ClickGui gui;
    gui.set_ui_scale(1.0f); // geometry assertions below use the unit-scale layout
    gui.open();
    const ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    gui.handle_event(pointer_event(input::EventType::pointer_down, 700.0f, 392.0f,
                                   input::MouseButton::right), registry, viewport);
    require(gui.context_menu_open(), "right-clicking a module card should open its context menu");
    RecordingCanvas canvas;
    gui.render(canvas, registry, viewport, 0.1f);
    const auto has_label = [&canvas](std::string_view expected) {
        return std::find(canvas.labels.begin(), canvas.labels.end(), expected) != canvas.labels.end();
    };
    require(has_label("Open settings") && has_label("Add to favorites"),
            "module context menu should render real module actions");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 720.0f, 485.0f), registry, viewport);
    require(!gui.context_menu_open() && registry.find_module("alpha")->favorite,
            "context-menu favorite action should update module state and close the menu");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 950.0f, 235.0f), registry, viewport);
    require(gui.screen() == ui::Screen::settings, "Settings navigation should open the settings page");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1294.0f, 471.0f), registry, viewport);
    require(gui.theme().background_opacity > 0.75f && gui.theme().background_opacity < 0.80f,
            "appearance slider should update the selected theme value");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1420.0f, 393.0f), registry, viewport);
    require(gui.theme().accent.red == ui::Theme{}.accent.red &&
            gui.theme().accent.green == ui::Theme{}.accent.green &&
            std::abs(gui.theme().background_opacity - ui::Theme{}.background_opacity) < 0.001f,
            "reset appearance should restore the shared default theme");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 640.0f, 393.0f), registry, viewport);
    canvas.labels.clear();
    gui.render(canvas, registry, viewport, 0.016f);
    require(!has_label("Fun: Rick Roll") && has_label("Module order / emote wheel"),
            "Interface settings should not contain joke or placeholder entries");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1350.0f, 471.0f), registry, viewport);
    require(!gui.animations_enabled(),
            "interface settings should toggle Aqua UI animations");

    ui::HudElement element;
    element.id = "hud.test";
    element.label = "Test HUD";
    element.x = element.default_x = 0.2f;
    element.y = element.default_y = 0.2f;
    require(gui.hud_studio().register_element(element),
            "HUD Studio anchor test element should register");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 700.0f, 325.0f), registry, viewport);
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1250.0f, 638.0f), registry, viewport);
    require(gui.hud_studio().selected_id() == "hud.test",
            "HUD Studio list should select an element before editing its anchor");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1245.0f, 542.0f), registry, viewport);
    require(gui.hud_studio().elements().front().anchor == ui::HudAnchor::top_center,
            "HUD Studio anchor control should cycle the selected element anchor");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1245.0f, 580.0f), registry, viewport);
    require(gui.hud_studio().elements().front().locked,
            "HUD Studio lock control should lock the selected element");
}

void test_hud_studio_geometry_and_reset() {
    using namespace aqua::ui;
    HudStudio studio;
    HudElement element;
    element.id = "test-hud";
    element.label = "Test HUD";
    element.x = 0.2f;
    element.y = 0.3f;
    element.width = 0.2f;
    element.height = 0.1f;
    element.default_x = 0.1f;
    element.default_y = 0.2f;
    element.resizable = true;
    require(studio.register_element(element), "valid HUD descriptor should register");
    require(!studio.register_element(element), "duplicate HUD elements should be rejected");

    const HudBounds canvas{100.0f, 200.0f, 1000.0f, 500.0f};
    require(studio.begin_drag("test-hud", 300.0f, 350.0f, canvas), "HUD drag should start");
    studio.pointer_move(495.0f, 250.0f, canvas);
    require(studio.guides().vertical, "dragging should expose a viewport alignment guide");
    studio.end_pointer_action();
    const auto current = studio.elements().front();
    require(std::abs(current.x - 0.4f) < 0.001f && !studio.guides().vertical,
            "dragging should snap to the viewport center and clear transient guides on release");

    require(studio.begin_resize("test-hud", 600.0f, 300.0f, canvas), "resizable element should begin resizing");
    studio.pointer_move(700.0f, 350.0f, canvas);
    studio.end_pointer_action();
    require(studio.elements().front().scale > 1.0f, "resize handle should change element scale");
    require(studio.set_visible("test-hud", false), "visibility should be editable");
    require(studio.reset_position("test-hud"), "element position should reset");
    require(std::abs(studio.elements().front().x - 0.1f) < 0.001f,
            "position reset should restore the default coordinates");
    studio.reset_all();
    require(studio.elements().front().visible && std::abs(studio.elements().front().scale - 1.0f) < 0.001f,
            "reset all should restore default visibility and scale");

    HudStudio anchored;
    HudElement anchored_element;
    anchored_element.id = "anchored";
    anchored_element.label = "Anchored HUD";
    anchored_element.x = 0.5f;
    anchored_element.y = 0.5f;
    anchored_element.default_x = 0.5f;
    anchored_element.default_y = 0.5f;
    anchored_element.width = 0.2f;
    anchored_element.height = 0.1f;
    anchored_element.anchor = HudAnchor::center;
    anchored_element.default_anchor = HudAnchor::center;
    anchored_element.resizable = true;
    require(anchored.register_element(anchored_element), "center-anchored HUD element should register");
    const HudBounds unit_canvas{0.0f, 0.0f, 1.0f, 1.0f};
    const auto before_anchor_change = HudStudio::element_bounds(anchored.elements().front(), unit_canvas);
    require(std::abs(before_anchor_change.x - 0.4f) < 0.001f &&
            std::abs(before_anchor_change.y - 0.45f) < 0.001f,
            "center anchor should treat x and y as the element center");
    require(anchored.set_anchor("anchored", HudAnchor::bottom_right),
            "HUD elements should support changing anchors");
    const auto after_anchor_change = HudStudio::element_bounds(anchored.elements().front(), unit_canvas);
    require(std::abs(after_anchor_change.x - before_anchor_change.x) < 0.001f &&
            std::abs(after_anchor_change.y - before_anchor_change.y) < 0.001f,
            "changing anchors should preserve the visible element position");
    require(anchored.set_locked("anchored", true), "HUD elements should support locking");
    require(!anchored.begin_drag("anchored", 0.5f, 0.5f, unit_canvas) &&
            !anchored.begin_resize("anchored", 0.5f, 0.5f, unit_canvas) &&
            !anchored.adjust_scale("anchored", 0.1f),
            "locked HUD elements must reject pointer movement and scaling");
}

void test_dynamic_hud_measurement_bounds() {
    aqua::ui::HudStudio layout;
    aqua::ui::HudElement element;
    element.id = "hud.dynamic";
    element.label = "Dynamic widget";
    element.x = 1.0f;
    element.y = 0.1f;
    element.width = 0.1f;
    element.height = 0.1f;
    element.anchor = aqua::ui::HudAnchor::top_right;
    element.resizable = true;
    require(layout.register_element(std::move(element)),
            "dynamic HUD widget should register");
    require(layout.set_padding("hud.dynamic", 12.0f, 4.0f),
            "horizontal and vertical padding should be independently configurable");

    for (const auto [width, height] :
         {std::array<float, 2>{1280.0f, 720.0f},
          std::array<float, 2>{1920.0f, 1080.0f},
          std::array<float, 2>{2560.0f, 1440.0f}}) {
        require(layout.set_content_size("hud.dynamic", 420.0f, 54.0f, width, height),
                "measured widget dimensions should be accepted for each viewport");
        const auto bounds = aqua::ui::HudStudio::element_bounds(
            layout.elements().front(), {0.0f, 0.0f, width, height});
        require(std::abs(bounds.width - 420.0f) < 0.1f &&
                std::abs(bounds.height - 54.0f) < 0.1f,
                "dynamic widget bounds should reflect measured DIP dimensions at every viewport");
        require(bounds.x >= 0.0f && bounds.y >= 0.0f &&
                bounds.x + bounds.width <= width + 0.1f &&
                bounds.y + bounds.height <= height + 0.1f,
                "measurement-driven resizing must keep anchored widgets inside the screen");
    }

    require(layout.set_content_size("hud.dynamic", 700.0f, 96.0f, 1280.0f, 720.0f),
            "longer text dimensions should update the widget bounds");
    const auto& resized = layout.elements().front();
    const auto long_bounds = aqua::ui::HudStudio::element_bounds(
        resized, {0.0f, 0.0f, 1280.0f, 720.0f});
    require(std::abs(long_bounds.width - 700.0f) < 0.1f &&
            std::abs(long_bounds.height - 96.0f) < 0.1f &&
            std::abs(long_bounds.x + long_bounds.width - 1280.0f) < 0.1f,
            "long text should grow its own bounds without crossing the right edge");
}

void test_module_settings_scroll() {
    using namespace aqua;
    modules::ModuleRegistry registry;
    modules::ModuleDescriptor module{
        "many", "Many settings", "A test module with enough settings to require scrolling.",
        "Test", false, {}
    };
    for (int index = 0; index < 12; ++index) {
        const auto id = "option-" + std::to_string(index);
        const auto label = "Option " + std::to_string(index);
        module.settings.push_back({id, label, "Scrollable setting.", modules::SettingKind::toggle,
                                   false, false, {}, false});
    }
    require(registry.register_module(std::move(module)) == modules::RegistryError::none,
            "scroll test module should register");

    ui::ClickGui gui;
    gui.set_ui_scale(1.0f); // geometry assertions below use the unit-scale layout
    gui.open();
    const ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    RecordingCanvas canvas;
    gui.render(canvas, registry, viewport, 0.016f);
    require(!canvas.clips.empty(), "module list should expose a clipped card area");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 700.0f, 372.0f), registry, viewport);
    require(gui.screen() == ui::Screen::modules && gui.selected_module_id() == "many",
            "test module should be selected in the settings pane");
    canvas.labels.clear();
    for (int frame = 0; frame < 6; ++frame) gui.render(canvas, registry, viewport, 0.1f);
    bool last_setting_visible = false;
    for (const auto& label : canvas.labels)
        last_setting_visible = last_setting_visible || label == "Option 11";
    require(!last_setting_visible, "settings beyond the visible area should be clipped before scrolling");

    input::Event scroll;
    scroll.type = input::EventType::scroll;
    scroll.x = 1200.0f;
    scroll.y = 650.0f;
    scroll.scroll_delta = -16.0f;
    gui.handle_event(scroll, registry, viewport);
    canvas.labels.clear();
    gui.render(canvas, registry, viewport, 0.016f);
    for (const auto& label : canvas.labels)
        last_setting_visible = last_setting_visible || label == "Option 11";
    require(last_setting_visible, "module settings should scroll to later controls");
}


void test_hud_module_telemetry() {
    using namespace aqua::modules;
    ModuleRegistry modules;
    ModuleDescriptor timer{
        "hud.session_timer", "Session Timer", "Elapsed Minecraft process time.", "HUD", true,
        {
            {"show-seconds", "Show seconds", "Include seconds.", SettingKind::toggle,
             true, true, {}, false},
            {"prefix", "Prefix", "Timer label.", SettingKind::text,
             std::string("SESSION"), std::string("SESSION"), {}, false}
        }
    };
    require(modules.register_module(std::move(timer)) == RegistryError::none,
            "session timer module should register");

    HudModuleRegistry hud;
    require(hud.register_module({"hud.session_timer", "Session Timer",
                                 HudDataSource::session_timer, false}),
            "session timer HUD renderer should register");
    HarnessTelemetry telemetry;
    telemetry.minecraft_running = true;
    telemetry.session_available = true;
    telemetry.session_seconds = 3661;
    hud.update(modules, telemetry);
    require(hud.display_text("hud.session_timer") == "SESSION 1:01:01",
            "session timer must display the actual elapsed Minecraft process time");

    require(modules.set_value("hud.session_timer", "show-seconds", false) == RegistryError::none,
            "session timer format setting should update");
    hud.update(modules, telemetry);
    require(hud.display_text("hud.session_timer") == "SESSION 1:01",
            "session timer should respect its show-seconds setting");

    ModuleDescriptor cps{
        "hud.cps", "CPS", "Clicks per second.", "HUD", true,
        {{"show-right", "Right button", "Show right CPS.", SettingKind::toggle,
          true, true, {}, false}}
    };
    require(modules.register_module(std::move(cps)) == RegistryError::none,
            "CPS module should register");
    require(hud.register_module({"hud.cps", "CPS", HudDataSource::cps, false}),
            "CPS HUD renderer should register");
    telemetry.left_cps = 7;
    telemetry.right_cps = 3;
    telemetry.mouse_input_hook_available = false;
    hud.update(modules, telemetry);
    require(hud.display_text("hud.cps") == "CPS —",
            "CPS must not show a fake zero when click capture is unavailable");
    telemetry.mouse_input_hook_available = true;
    hud.update(modules, telemetry);
    require(hud.display_text("hud.cps") == "CPS 7 | 3", "CPS should show left and right clicks");
    require(modules.set_value("hud.cps", "show-right", false) == RegistryError::none,
            "CPS right-button setting should update");
    hud.update(modules, telemetry);
    require(hud.display_text("hud.cps") == "CPS 7", "CPS should honor show-right");


}


void test_standalone_harness_catalog() {
    aqua::modules::ModuleRegistry modules;
    aqua::modules::HudModuleRegistry hud_modules;
    aqua::ui::ClickGui gui;
    gui.set_ui_scale(1.0f); // hard-coded editor coordinates below use the unit-scale layout
    auto& layout = gui.hud_studio();
    std::string error;
    require(aqua::harness::register_harness_modules(modules, hud_modules, layout, error),
            "standalone harness module catalog should register cleanly");
    require(modules.modules().size() == 13 && hud_modules.modules().size() == 13 &&
            layout.elements().size() == 13,
            "catalogue should contain all registered harness modules with runtime implementations");
    require(std::all_of(modules.modules().begin(), modules.modules().end(),
                [](const auto& module) {
                    return !module.description.empty() && module.description.size() <= 60 &&
                           module.description.find("Requires") == std::string::npos &&
                           !module.settings.empty();
                }),
            "catalogue cards should have concise descriptions and functional settings");

    const auto* fps = modules.find_module("hud.fps");
    require(fps != nullptr && fps->category == "Performance",
            "measured FPS should be organized under Performance");

    hud_modules.update(modules, aqua::modules::HarnessTelemetry{});
    require(hud_modules.display_text("hud.fps").find("FPS —") == 0,
            "FPS must show unavailable rather than an overlay-derived value");

    aqua::modules::HarnessTelemetry telemetry;
    telemetry.fps = 120.0;
    telemetry.frame_time_ms = 8.333;
    telemetry.minecraft_running = true;
    telemetry.session_available = true;
    telemetry.companion_overlay = true;
    telemetry.keyboard_input_hook_available = true;
    telemetry.mouse_input_hook_available = true;
    telemetry.minecraft_foreground = true;
    telemetry.session_seconds = 61;
    telemetry.local_hour = 13;
    telemetry.local_minute = 4;
    telemetry.local_second = 5;
    telemetry.keys_down[0x57] = true;
    telemetry.left_cps = 3;
    hud_modules.update(modules, telemetry);
    require(hud_modules.display_text("hud.fps").starts_with("FPS 120"),
            "FPS HUD should use measured harness telemetry");
    require(hud_modules.display_text("hud.clock") == "CLOCK 13:04:05" &&
            !hud_modules.simulated("hud.clock"),
            "clock HUD should use local wall time, not simulated game data");
    require(modules.find_module("hud.coordinates") == nullptr &&
            modules.find_module("hud.ping") == nullptr &&
            modules.find_module("movement.auto_sneak") == nullptr &&
            modules.find_module("movement.null_movement") == nullptr &&
            modules.find_module("advanced.replay") == nullptr &&
            modules.find_module("visual.hitboxes") == nullptr &&
            modules.find_module("advanced.hive_utils") == nullptr &&
            modules.find_module("advanced.crystal_optimizer") == nullptr &&
            modules.find_module("advanced.dc_prevent") == nullptr,
            "unimplemented and gameplay/server-specific entries should be absent from the catalogue");
    require(std::all_of(hud_modules.modules().begin(), hud_modules.modules().end(),
                        [](const auto& descriptor) { return !descriptor.simulated; }),
            "registered harness HUD data sources must not use simulated values");

    gui.open();
    const aqua::ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    const auto fps_element_before = std::find_if(layout.elements().begin(), layout.elements().end(),
        [](const aqua::ui::HudElement& element) { return element.id == "hud.fps"; });
    require(fps_element_before != layout.elements().end() && !fps_element_before->enabled &&
            !modules.find_module("hud.fps")->enabled,
            "fresh HUD modules and layout elements should start disabled");
    gui.handle_event(pointer_event(aqua::input::EventType::pointer_down, 700.0f, 235.0f),
                     modules, viewport);
    gui.handle_event(pointer_event(aqua::input::EventType::pointer_down, 1450.0f, 638.0f),
                     modules, viewport);
    const auto fps_element = std::find_if(layout.elements().begin(), layout.elements().end(),
        [](const aqua::ui::HudElement& element) { return element.id == "hud.fps"; });
    require(fps_element != layout.elements().end() && fps_element->enabled &&
            modules.find_module("hud.fps")->enabled,
            "HUD element list ON/OFF control should enable both module and layout state");
    gui.handle_event(pointer_event(aqua::input::EventType::pointer_down, 1450.0f, 638.0f),
                     modules, viewport);
    require(!layout.elements().front().enabled && !modules.find_module("hud.fps")->enabled,
            "HUD element list should allow disabling a fresh element");

}

void test_empty_and_scaled_layouts() {
    aqua::modules::ModuleRegistry registry;
    aqua::ui::ClickGui gui;
    gui.open();
    RecordingCanvas canvas;
    for (const auto [width, height, scale] :
         {std::array<float, 3>{1280.0f, 720.0f, 0.75f},
          std::array<float, 3>{1920.0f, 1080.0f, 1.0f},
          std::array<float, 3>{2560.0f, 1440.0f, 1.25f}}) {
        canvas.fills.clear();
        canvas.labels.clear();
        gui.render(canvas, registry, {width, height, scale}, 0.016f);
        require(!canvas.fills.empty(), "each target resolution should produce layout commands");
        const auto panel = canvas.fills.front();
        require(panel.x >= 0.0f && panel.y >= 0.0f &&
                panel.x + panel.width <= width && panel.y + panel.height <= height + 1.0f,
                "scaled panel should stay within the viewport");
    }
    bool empty_state = false;
    for (const auto& label : canvas.labels) {
        empty_state = empty_state || label == "No native modules are registered.";
    }
    require(empty_state, "empty registry should be presented honestly");
}

void test_emote_wheel_selection_and_unavailable_trigger() {
    const auto path = std::filesystem::temp_directory_path() / "aqua-emote-wheel-test.tsv";
    std::filesystem::remove(path);
    aqua::emotes::EmoteWheel missing_wheel;
    std::string missing_error;
    require(!missing_wheel.load_catalog(path, missing_error) &&
            missing_error.find("catalog is missing") != std::string::npos,
            "a missing emote catalog should report setup failure instead of empty ownership");
    missing_wheel.open();
    RecordingCanvas empty_canvas;
    missing_wheel.render(empty_canvas, {1920.0f, 1080.0f, 1.0f}, 0.016f, true);
    require(std::find(empty_canvas.labels.begin(), empty_canvas.labels.end(),
                      "No converted emotes") != empty_canvas.labels.end(),
            "a genuinely missing catalog should show an explicit empty state");
    missing_wheel.cancel();
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        output << "AQUA_EMOTE_WHEEL\t1\n"
               << "E\t67\tFree emote\tAqua\t0\t1.000\ttextures/emotes/67.png\n"
               << "K\t67\t0\tbody\t0\t0\t0\t0\t0\t0\n"
               << "K\t67\t20\tbody\t0\t0\t0\t0\t0\t45\n";
        require(static_cast<bool>(output), "wheel catalog fixture should be written");
    }

    aqua::emotes::EmoteWheel wheel;
    std::string error;
    require(wheel.load_catalog(path, error), "valid owned catalog should load");
    require(wheel.emote_count() == 1, "wheel should load only the catalog's owned emotes");
    wheel.open();
    wheel.update_pointer(960.0f, 240.0f, {1920.0f, 1080.0f, 1.0f});
    require(wheel.selected_index() == 0, "single-emote wheel should select outside its dead zone");

    RecordingCanvas canvas;
    wheel.render(canvas, {1920.0f, 1080.0f, 1.0f}, 0.016f, true);
    require(std::find(canvas.labels.begin(), canvas.labels.end(), "Free emote") != canvas.labels.end(),
            "wheel should show the selected emote and its preview");
    const auto fallback_path = path.parent_path() / "aqua-emote-wheel-fallback.tsv";
    {
        std::ofstream output(fallback_path, std::ios::binary | std::ios::trunc);
        output << "AQUA_EMOTE_WHEEL\t1\n"
               << "E\tfallback\tFallback emote\tAqua\t0\t1.000\ttextures/emotes/fallback.png\n";
        require(static_cast<bool>(output), "fallback wheel catalog fixture should be written");
    }
    aqua::emotes::EmoteWheel fallback_wheel;
    require(fallback_wheel.load_catalog(fallback_path, error),
            "valid icon-only catalog should load");
    fallback_wheel.open();
    fallback_wheel.update_pointer(960.0f, 240.0f, {1920.0f, 1080.0f, 1.0f});
    RecordingCanvas fallback_canvas;
    fallback_wheel.render(fallback_canvas, {1920.0f, 1080.0f, 1.0f}, 0.016f, true);
    require(std::find(fallback_canvas.file_images.begin(), fallback_canvas.file_images.end(),
                      fallback_path.parent_path() / "textures/emotes/fallback.png") !=
                fallback_canvas.file_images.end(),
            "unavailable rig previews should fall back to their embedded emote icon");
    std::filesystem::remove(fallback_path);
    aqua::emotes::LocalLoopbackEmoteBroadcast broadcast;
    std::string broadcast_emote;
    broadcast.subscribe([&broadcast_emote](std::string_view emote_id) {
        broadcast_emote = emote_id;
    });
    broadcast.publish("loopback-test");
    require(broadcast_emote == "loopback-test",
            "the local emote broadcast should deliver published IDs to subscribers");
    aqua::emotes::UnsupportedEmoteTrigger trigger;
    wheel.select_current(trigger, &broadcast);
    require(!wheel.is_open() &&
            wheel.status_message().find("Game-side animation trigger unavailable") != std::string::npos,
            "selection must report the missing game-side trigger instead of faking playback");
    require(broadcast_emote == "loopback-test",
            "an unsupported game trigger must not publish a fake emote playback event");

    const auto paging_path = path.parent_path() / "aqua-emote-wheel-paging.tsv";
    {
        std::ofstream output(paging_path, std::ios::binary | std::ios::trunc);
        output << "AQUA_EMOTE_WHEEL\t1\n";
        for (int index = 0; index < 9; ++index) {
            output << "E\tid-" << index << "\tEmote " << index
                   << "\tAqua\t0\t1.000\ticons/" << index << ".png\n";
        }
        require(static_cast<bool>(output), "paging wheel catalog fixture should be written");
    }
    aqua::emotes::EmoteWheel paging_wheel;
    require(paging_wheel.load_catalog(paging_path, error),
            "multi-page emote catalog should load");
    paging_wheel.open();
    paging_wheel.change_page(1);
    paging_wheel.update_pointer(960.0f, 240.0f, {1920.0f, 1080.0f, 1.0f});
    require(paging_wheel.selected_index() == 8,
            "paging should expose the ninth emote to angular selection");
    RecordingCanvas paging_canvas;
    paging_wheel.render(paging_canvas, {1920.0f, 1080.0f, 1.0f}, 0.016f, true);
    require(std::find(paging_canvas.labels.begin(), paging_canvas.labels.end(), "2 / 2") !=
                paging_canvas.labels.end(),
            "multi-page wheel should display its current page");
    std::filesystem::remove(paging_path);
    std::filesystem::remove(path);
}

}

double relative_luminance(aqua::ui::Color color) {
    const auto channel = [](std::uint8_t value) {
        const double normalized = value / 255.0;
        return normalized <= 0.04045 ? normalized / 12.92
                                     : std::pow((normalized + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(color.red) + 0.7152 * channel(color.green) +
           0.0722 * channel(color.blue);
}

double contrast_ratio(aqua::ui::Color foreground, aqua::ui::Color background) {
    const auto [darker, lighter] = std::minmax({relative_luminance(foreground),
                                                relative_luminance(background)});
    return (lighter + 0.05) / (darker + 0.05);
}

void test_theme_contrast_and_swatches() {
    const aqua::ui::Theme theme;
    require(contrast_ratio(theme.text, theme.background) >= 4.5 &&
                contrast_ratio(theme.muted, theme.background) >= 4.5 &&
                contrast_ratio(theme.accent, theme.background) >= 4.5,
            "menu text, secondary text, and accent text must reach 4.5:1 on black");
    const unsigned accent_y = (theme.accent.red * 299U + theme.accent.green * 587U +
                               theme.accent.blue * 114U) / 1000U;
    require(accent_y >= 140U && contrast_ratio({0, 0, 0, 255}, theme.accent) >= 4.5,
            "the muted accent must use dark ink with at least 4.5:1 contrast");
    for (const auto& swatch : aqua::ui::ui_color_swatches) {
        const aqua::ui::Color color{swatch.red, swatch.green, swatch.blue, swatch.alpha};
        require(contrast_ratio(color, theme.background) >= 4.5,
                "every color swatch must stay readable on the pure black theme");
    }
}

void test_hud_widget_style() {
    using namespace aqua;
    ui::HudStudio studio;
    ui::HudElement element;
    element.id = "hud.test";
    element.label = "Test HUD";
    element.x = element.default_x = 0.1f;
    element.y = element.default_y = 0.1f;
    require(studio.register_element(element), "HUD style test element should register");
    require(studio.set_preview_text("hud.test", "60 FPS", false),
            "HUD style test element should have preview text");

    ui::HudWidgetState state;
    state.settings.set_boolean("hud.test", "background-enabled", true);
    state.settings.set_color("hud.test", "color", {255, 255, 255, 255});
    state.settings.set_color("hud.test", "background-color", ui::hud_widget_surface);

    RecordingCanvas canvas;
    ui::draw_hud_widget(canvas, studio, studio.elements().front(),
                        ui::Viewport{800.0f, 600.0f, 1.0f}, state);
    require(canvas.stroke_rects.empty(), "HUD widget panels should not draw outlines");
    require(canvas.fills.size() == 1 && !canvas.fill_radii.empty() &&
                std::abs(canvas.fill_radii.front() - ui::hud_widget_radius) < 0.01f,
            "HUD widget background should use the shared corner radius");
    require(canvas.labels.size() == 2 && canvas.labels[0] == "60 FPS" &&
                canvas.labels[1] == "60 FPS",
            "HUD text should be drawn once as a scrim and once as foreground");
    require(canvas.text_colors.size() == 2 && canvas.text_colors[0].red == 0 &&
                canvas.text_colors[0].alpha >= 128 && canvas.text_colors[1].red == 255,
            "HUD text should use a dark readability scrim and high-contrast foreground");
    require(canvas.fills.front().x <= canvas.label_origins[1].x - ui::hud_widget_padding_x + 0.01f &&
                canvas.fills.front().y <= canvas.label_origins[1].y - ui::hud_widget_padding_y + 0.01f,
            "HUD text should start after the shared padding");
    require(std::all_of(canvas.font_sizes.begin(), canvas.font_sizes.end(),
                        [](float size) { return size >= ui::ui_min_font_size - 0.01f; }),
            "HUD text should use the readable minimum font size");
    require(contrast_ratio({255, 255, 255, 255}, ui::hud_widget_surface) >= 4.5 &&
                contrast_ratio(ui::hud_text_shadow, {255, 255, 255, 255}) >= 4.5,
            "HUD scrim and text shadow should keep white text readable on any scene");
}

void test_readable_text_defaults() {
    require(aqua::ui::ui_min_font_size >= 12.0f &&
                aqua::ui::ui_body_font_size > aqua::ui::ui_min_font_size,
            "readable font sizes should be the default");
    aqua::ui::ClickGui gui;
    require(std::abs(gui.ui_scale() - aqua::ui::ui_default_scale) < 0.001f &&
                aqua::ui::ui_default_scale > 1.0f && aqua::ui::ui_default_scale <= 1.35f,
            "default UI scale should be larger than unity and within the valid range");

    aqua::modules::ModuleRegistry registry;
    for (const auto viewport : {aqua::ui::Viewport{1280.0f, 720.0f, 1.0f},
                                aqua::ui::Viewport{1920.0f, 1080.0f, 1.0f}}) {
        RecordingCanvas canvas;
        gui.open();
        gui.render(canvas, registry, viewport, 0.016f);
        require(!canvas.font_sizes.empty(), "the menu should draw text");
        require(*std::min_element(canvas.font_sizes.begin(), canvas.font_sizes.end()) >=
                    aqua::ui::ui_min_font_size - 0.01f,
                "no menu text should render below the readable minimum");
    }
    gui.close();
}

int main() {
    try {
        test_registry_validation_and_reset();
        test_theme_contrast_and_swatches();
        test_hud_widget_style();
        test_readable_text_defaults();

        test_input_state_transitions();
        test_resource_catalog_and_fallbacks();
        test_new_module_icons_render();
        test_not_implemented_modules_hidden();
        test_profiles_tab();
        test_toasts();
        test_clickgui_interactions();
        test_clickgui_animations();
        test_context_menu_and_appearance_settings();
        test_hud_studio_geometry_and_reset();
        test_dynamic_hud_measurement_bounds();
        test_module_settings_scroll();
        test_hud_module_telemetry();
        test_standalone_harness_catalog();
        test_empty_and_scaled_layouts();
        test_emote_wheel_selection_and_unavailable_trigger();
        std::cout << "All Aqua native UI tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Aqua native UI test failure: " << error.what() << '\n';
        return 1;
    }
}
