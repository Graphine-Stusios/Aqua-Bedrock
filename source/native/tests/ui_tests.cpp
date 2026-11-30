#include "aqua/clickgui.hpp"
#include "aqua/hud_studio.hpp"
#include "aqua/module_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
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

    void fill_rounded_rect(aqua::ui::Rect rect, aqua::ui::Color, float) override {
        fills.push_back(rect);
    }

    void stroke_rounded_rect(aqua::ui::Rect, aqua::ui::Color, float, float) override {}
    void line(aqua::ui::Point, aqua::ui::Point, aqua::ui::Color, float) override {}

    void draw_text(aqua::ui::Point, std::string_view value, const aqua::ui::TextStyle& style) override {
        labels.emplace_back(value);
        font_families.emplace_back(style.family);
    }

    bool draw_image(aqua::ui::ResourceId id, aqua::ui::Rect destination,
                    aqua::ui::ImageFit fit, float opacity) override {
        images.push_back({id, destination, fit, opacity});
        return false;
    }

    bool draw_icon(aqua::ui::ResourceId id, aqua::ui::Rect, aqua::ui::Color) override {
        icons.push_back(id);
        return false;
    }

    void push_clip(aqua::ui::Rect) override {}
    void pop_clip() override {}

    std::vector<aqua::ui::Rect> fills;
    std::vector<std::string> labels;
    std::vector<std::string> font_families;
    std::vector<ImageRequest> images;
    std::vector<aqua::ui::ResourceId> icons;
};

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
    require(registry.set_value("alpha", "enabled_option", true) == RegistryError::none,
            "valid setting changes should succeed");
    require(registry.reset_setting("alpha", "enabled_option") == RegistryError::none,
            "settings should reset");
    const auto* setting = registry.find_setting("alpha", "enabled_option");
    require(setting != nullptr && std::get<bool>(setting->value) == false,
            "reset should restore the schema default");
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
    catalog.unload_all(backend);
    require(backend.unloaded == report.loaded &&
            catalog.status(ResourceId::nav_modules) == ResourceStatus::not_loaded,
            "loaded resources should be released and reset for renderer shutdown");

    aqua::modules::ModuleRegistry registry;
    ClickGui gui;
    require(std::abs(gui.grain_opacity() - 0.025f) < 0.0001f,
            "grain should default to a very subtle opacity");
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
    require(found_soft_grain && found_standard_fallback,
            "soft grain should be preferred with the other optional texture as fallback");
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
                        [](const auto& family) { return family == "Segoe UI"; }),
            "UI text should request the installed Segoe UI family without bundled font resources");

    canvas.images.clear();
    gui.set_grain_texture(GrainTexture::standard);
    gui.render(canvas, registry, {1920.0f, 1080.0f, 1.0f}, 0.1f);
    require(!canvas.images.empty() && canvas.images.front().id == ResourceId::grain,
            "grain texture choice should be configurable");
    gui.set_grain_opacity(0.0f);
    canvas.images.clear();
    gui.render(canvas, registry, {1920.0f, 1080.0f, 1.0f}, 0.1f);
    const bool grain_still_requested = std::any_of(
        canvas.images.begin(), canvas.images.end(), [](const auto& image) {
            return image.id == ResourceId::grain || image.id == ResourceId::grain_soft;
        });
    require(!grain_still_requested,
            "zero grain opacity should disable texture draw requests entirely");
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
    gui.open();
    const ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    RecordingCanvas canvas;
    gui.render(canvas, registry, viewport, 0.1f);
    require(!canvas.fills.empty(), "visible GUI should emit structural draw commands");
    require(std::abs(canvas.fills.front().x - 480.0f) < 0.01f,
            "panel should be centered at the reference resolution");

    require(gui.handle_event(pointer_event(input::EventType::pointer_down, 750.0f, 330.0f), registry, viewport),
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

    gui.handle_event(pointer_event(input::EventType::pointer_down, 750.0f, 330.0f,
                                   input::MouseButton::right), registry, viewport);
    gui.handle_event(pointer_event(input::EventType::pointer_down, 530.0f, 430.0f), registry, viewport);
    require(gui.search_query().empty() && gui.category_filter() == "Visual",
            "category filtering should use registered module categories");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1360.0f, 390.0f), registry, viewport);
    const auto* alpha = registry.find_module("alpha");
    require(alpha != nullptr && alpha->enabled, "module row toggle should update registry state");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1270.0f, 390.0f), registry, viewport);
    require(gui.screen() == ui::Screen::module_settings && gui.selected_module_id() == "alpha",
            "settings action should open the selected module detail view");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1200.0f, 490.0f), registry, viewport);
    const auto* toggle = registry.find_setting("alpha", "enabled_option");
    require(toggle != nullptr && std::get<bool>(toggle->value),
            "module setting toggle should update its typed value");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1260.0f, 576.0f), registry, viewport);
    input::Event slider_release = pointer_event(input::EventType::pointer_up, 1320.0f, 576.0f);
    gui.handle_event(slider_release, registry, viewport);
    const auto* slider = registry.find_setting("alpha", "strength");
    require(slider != nullptr && std::get<double>(slider->value) > 9.0,
            "slider dragging should update the setting within its declared range");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1355.0f, 546.0f), registry, viewport);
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

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1200.0f, 622.0f), registry, viewport);
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1200.0f, 684.0f), registry, viewport);
    const auto* dropdown = registry.find_setting("alpha", "mode");
    require(dropdown != nullptr && std::get<std::string>(dropdown->value) == "Second",
            "dropdown option selection should update the setting");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1200.0f, 688.0f), registry, viewport);
    input::Event key;
    key.type = input::EventType::key_down;
    key.key_code = 65;
    key.control = true;
    gui.handle_event(key, registry, viewport);
    const auto* keybind = registry.find_setting("alpha", "activation_key");
    require(keybind != nullptr && std::get<modules::KeybindValue>(keybind->value).key_code == 65,
            "keybind capture should store the selected key");

    gui.handle_event(pointer_event(input::EventType::pointer_down, 1200.0f, 755.0f), registry, viewport);
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1260.0f, 797.0f), registry, viewport);
    const auto* color = registry.find_setting("alpha", "tint");
    require(color != nullptr && std::get<modules::ColorValue>(color->value).blue == 251,
            "color palette selection should update the setting");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 700.0f, 744.0f,
                                   input::MouseButton::right), registry, viewport);
    color = registry.find_setting("alpha", "tint");
    require(color != nullptr && std::get<modules::ColorValue>(color->value).red == 255 &&
            std::get<modules::ColorValue>(color->value).green == 255,
            "right-click reset should restore the color default");

    input::Event escape;
    escape.type = input::EventType::key_down;
    escape.key = input::Key::escape;
    gui.handle_event(escape, registry, viewport);
    require(gui.screen() == ui::Screen::modules, "Escape should return from module settings");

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
    gui.handle_event(pointer_event(input::EventType::pointer_down, 870.0f, 260.0f), registry, viewport);
    require(gui.screen() == ui::Screen::hud_editor, "HUD Studio should be a separate top-level screen");
    canvas.labels.clear();
    gui.render(canvas, registry, {1280.0f, 720.0f, 0.75f}, 0.016f);
    bool no_live_preview = false;
    for (const auto& label : canvas.labels) {
        no_live_preview = no_live_preview || label.find("not a live game preview") != std::string::npos;
    }
    require(no_live_preview, "HUD screen must not imply that a game preview is integrated");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1180.0f, 650.0f), registry, viewport);
    require(gui.hud_studio().selected_id() == "hidden-test-element",
            "HUD element list should allow selecting hidden elements");
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1190.0f, 580.0f), registry, viewport);
    require(gui.hud_studio().elements().front().visible,
            "selected hidden HUD elements should be showable from the editor");

    gui.close();
    require(!gui.target_visible(), "close should disable the GUI input target");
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
    gui.open();
    const ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    gui.handle_event(pointer_event(input::EventType::pointer_down, 1270.0f, 390.0f), registry, viewport);
    require(gui.screen() == ui::Screen::module_settings,
            "test module settings screen should open");
    RecordingCanvas canvas;
    gui.render(canvas, registry, viewport, 0.016f);
    bool last_setting_visible = false;
    for (const auto& label : canvas.labels)
        last_setting_visible = last_setting_visible || label == "Option 11";
    require(!last_setting_visible, "settings beyond the visible area should be clipped before scrolling");

    input::Event scroll;
    scroll.type = input::EventType::scroll;
    scroll.x = 800.0f;
    scroll.y = 650.0f;
    scroll.scroll_delta = -16.0f;
    gui.handle_event(scroll, registry, viewport);
    canvas.labels.clear();
    gui.render(canvas, registry, viewport, 0.016f);
    for (const auto& label : canvas.labels)
        last_setting_visible = last_setting_visible || label == "Option 11";
    require(last_setting_visible, "module settings should scroll to later controls");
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

}

int main() {
    try {
        test_registry_validation_and_reset();
        test_resource_catalog_and_fallbacks();
        test_clickgui_interactions();
        test_hud_studio_geometry_and_reset();
        test_module_settings_scroll();
        test_empty_and_scaled_layouts();
        std::cout << "All Aqua native UI tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Aqua native UI test failure: " << error.what() << '\n';
        return 1;
    }
}
