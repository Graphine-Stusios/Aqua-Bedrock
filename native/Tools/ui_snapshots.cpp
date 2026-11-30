#include "harness_state.hpp"

#include "aqua/clickgui.hpp"
#include "aqua/hud_module_registry.hpp"
#include "aqua/hud_widgets.hpp"
#include "aqua/input_event.hpp"
#include "aqua/resource_catalog.hpp"
#include "aqua/win32_renderer.hpp"

#include <Windows.h>
#include <objbase.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using aqua::ui::Color;
using aqua::ui::Viewport;

bool report_error(std::string_view message) {
    std::cerr << "Snapshot error: " << message << '\n';
    return false;
}

std::filesystem::path executable_directory() {
    std::vector<wchar_t> buffer(MAX_PATH);
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                                static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size()) {
            return std::filesystem::path(std::wstring(buffer.data(), length)).parent_path();
        }
        buffer.resize(buffer.size() * 2U);
    }
}

std::string snapshot_name(std::string_view id) {
    if (id.starts_with("hud.")) id.remove_prefix(4U);
    std::string result;
    result.reserve(id.size());
    for (const char value : id) {
        result.push_back(value == '.' ? '-' : value);
    }
    return result;
}

aqua::input::Event pointer_down(float x, float y) {
    aqua::input::Event event{};
    event.type = aqua::input::EventType::pointer_down;
    event.button = aqua::input::MouseButton::left;
    event.x = x;
    event.y = y;
    return event;
}

Color scene_base(bool bright) noexcept {
    return bright ? Color{238, 240, 244, 255} : Color{18, 19, 24, 255};
}

void draw_scene(aqua::ui::Canvas& canvas, Viewport viewport, bool bright) {
    const Color base = scene_base(bright);
    const Color band = bright ? Color{225, 229, 236, 255} : Color{27, 29, 37, 255};
    const Color line = bright ? Color{210, 216, 226, 255} : Color{37, 40, 50, 255};
    canvas.fill_rounded_rect({0.0f, 0.0f, viewport.width, viewport.height}, base, 0.0f);
    canvas.fill_rounded_rect({0.0f, viewport.height * 0.62f,
                              viewport.width, viewport.height * 0.38f}, band, 0.0f);
    for (int index = 1; index < 8; ++index) {
        const float y = viewport.height * static_cast<float>(index) / 8.0f;
        canvas.line({0.0f, y}, {viewport.width, y}, line, 1.0f);
    }
    for (int index = 1; index < 12; ++index) {
        const float x = viewport.width * static_cast<float>(index) / 12.0f;
        canvas.line({x, 0.0f}, {x, viewport.height}, line, 1.0f);
    }
}

bool begin_scene(aqua::ui::Win32Renderer& renderer, Viewport viewport, bool bright) {
    if (!renderer.begin_frame(scene_base(bright))) {
        return report_error("unable to begin an offscreen frame");
    }
    draw_scene(renderer, viewport, bright);
    return true;
}

bool finish_scene(aqua::ui::Win32Renderer& renderer,
                  const std::filesystem::path& output_root,
                  std::string_view file_name) {
    std::string error;
    if (FAILED(renderer.end_frame(false))) {
        return report_error("offscreen frame ended with a Direct2D error");
    }
    const auto path = output_root / std::string(file_name);
    if (!renderer.save_to_png(path, error)) {
        return report_error(error.empty() ? "unable to save " + path.string() : error);
    }
    std::cout << "Wrote " << path.string() << '\n';
    return true;
}

aqua::modules::HarnessTelemetry sample_telemetry() {
    using namespace aqua::modules;
    HarnessTelemetry telemetry;
    telemetry.fps = 144.0;
    telemetry.frame_time_ms = 6.94;
    telemetry.session_seconds = 3723;
    telemetry.local_hour = 20;
    telemetry.local_minute = 14;
    telemetry.local_second = 7;
    telemetry.battery_percent = 78;
    telemetry.battery_seconds_remaining = 12'480;
    telemetry.battery_status_available = true;
    telemetry.battery_present = true;
    telemetry.battery_charging = false;
    telemetry.ac_power = false;
    telemetry.minecraft_running = true;
    telemetry.minecraft_foreground = true;
    telemetry.session_available = true;
    telemetry.companion_overlay = true;
    telemetry.keyboard_input_hook_available = true;
    telemetry.mouse_input_hook_available = true;
    telemetry.keys_down[0x41] = true;
    telemetry.keys_down[0x57] = true;
    telemetry.keys_down[0x20] = true;
    telemetry.left_mouse_down = true;
    telemetry.left_cps = 7;
    telemetry.right_cps = 3;
    telemetry.stopwatch_running = true;
    telemetry.stopwatch_elapsed_ms = 93'450;
    telemetry.countdown_running = true;
    telemetry.countdown_remaining_ms = 125'000;
    telemetry.now_playing_available = true;
    telemetry.now_playing_title = "Studio Session";
    telemetry.now_playing_artist = "Aqua Bedrock";
    telemetry.key_history.push_back({0x57, 100});
    telemetry.key_history.push_back({0x41, 250});
    telemetry.key_history.push_back({0x20, 410});
    return telemetry;
}

bool prepare_harness(aqua::modules::ModuleRegistry& modules,
                     aqua::modules::HudModuleRegistry& hud_modules,
                     aqua::ui::HudStudio& studio,
                     const aqua::modules::HarnessTelemetry& telemetry) {
    std::string error;
    if (!aqua::harness::register_harness_modules(modules, hud_modules, studio, error)) {
        return report_error(error.empty() ? "harness registration failed" : error);
    }

    for (const auto& element : studio.elements()) {
        if (modules.set_enabled(element.id, true) != aqua::modules::RegistryError::none ||
            modules.set_value(element.id, "scale", 1.0) != aqua::modules::RegistryError::none ||
            modules.set_value(element.id, "opacity", 1.0) != aqua::modules::RegistryError::none ||
            modules.set_value(element.id, "padding-x", 8.0) != aqua::modules::RegistryError::none ||
            modules.set_value(element.id, "padding-y", 7.0) != aqua::modules::RegistryError::none ||
            modules.set_value(element.id, "background-enabled", true) != aqua::modules::RegistryError::none ||
            modules.set_value(element.id, "background-color",
                              aqua::modules::ColorValue{0, 0, 0, 140}) != aqua::modules::RegistryError::none ||
            modules.set_value(element.id, "color",
                              aqua::modules::ColorValue{255, 255, 255, 255}) != aqua::modules::RegistryError::none) {
            return report_error("unable to normalize settings for " + element.id);
        }
        studio.set_enabled(element.id, true);
        studio.set_visible(element.id, true);
    }
    if (modules.set_value("hud.notes", "text", "Reviewed on bright and dark scenes") !=
            aqua::modules::RegistryError::none ||
        modules.set_value("hud.custom_label", "text", "CUSTOM LABEL") !=
            aqua::modules::RegistryError::none) {
        return report_error("unable to set sample HUD text");
    }

    hud_modules.update(modules, telemetry);
    for (const auto& descriptor : hud_modules.modules()) {
        studio.set_preview_text(descriptor.id, hud_modules.display_text(descriptor.id),
                                descriptor.simulated);
    }
    return true;
}

bool render_menu_snapshot(aqua::ui::Win32Renderer& renderer,
                          aqua::ui::ClickGui& gui,
                          const aqua::modules::ModuleRegistry& modules,
                          const std::filesystem::path& output_root,
                          float width, float height, std::string_view file_name) {
    const Viewport viewport{width, height, 1.0f};
    if (!renderer.resize(static_cast<UINT>(width), static_cast<UINT>(height), 96.0f)) {
        return report_error("unable to resize the offscreen target for the menu");
    }
    if (!begin_scene(renderer, viewport, false)) return false;
    gui.render(renderer, modules, viewport, 0.0f);
    return finish_scene(renderer, output_root, file_name);
}

bool render_settings_snapshot(aqua::ui::Win32Renderer& renderer,
                              aqua::ui::ClickGui& gui,
                              aqua::modules::ModuleRegistry& modules,
                              const std::filesystem::path& output_root) {
    const Viewport viewport{1920.0f, 1080.0f, 1.0f};
    if (!renderer.resize(1920U, 1080U, 96.0f)) {
        return report_error("unable to resize the offscreen target for settings");
    }
    gui.set_ui_scale(1.0f); // The navigation coordinates below use the unit-scale layout.
    gui.handle_event(pointer_down(950.0f, 235.0f), modules, viewport);
    gui.handle_event(pointer_down(640.0f, 305.0f), modules, viewport);
    if (gui.screen() != aqua::ui::Screen::settings) {
        return report_error("settings navigation did not open the settings screen");
    }
    if (!begin_scene(renderer, viewport, false)) return false;
    gui.render(renderer, modules, viewport, 0.0f);
    if (!finish_scene(renderer, output_root, "clickgui-settings-1080p.png")) return false;

    gui.handle_event(pointer_down(592.0f, 236.0f), modules, viewport);
    gui.set_ui_scale(aqua::ui::ui_default_scale);
    return gui.screen() == aqua::ui::Screen::modules ||
           report_error("unable to return to the module menu after the settings render");
}

bool render_hud_snapshots(aqua::ui::Win32Renderer& renderer,
                          aqua::ui::ClickGui& gui,
                          const aqua::modules::ModuleRegistry& modules,
                          const std::filesystem::path& output_root) {
    constexpr float width = 1280.0f;
    constexpr float height = 720.0f;
    const Viewport viewport{width, height, 1.0f};
    if (!renderer.resize(static_cast<UINT>(width), static_cast<UINT>(height), 96.0f)) {
        return report_error("unable to resize the offscreen target for HUD widgets");
    }

    aqua::ui::HudWidgetTelemetry widget_telemetry;
    const auto telemetry = sample_telemetry();
    widget_telemetry.keys_down = telemetry.keys_down;
    widget_telemetry.left_cps = telemetry.left_cps;
    widget_telemetry.right_cps = telemetry.right_cps;
    widget_telemetry.left_mouse_down = telemetry.left_mouse_down;
    widget_telemetry.right_mouse_down = telemetry.right_mouse_down;
    const auto state = aqua::ui::make_hud_widget_state(modules, widget_telemetry, 1.0f);

    auto& studio = gui.hud_studio();
    const std::size_t element_count = studio.elements().size();
    for (const bool bright : {true, false}) {
        for (std::size_t index = 0; index < element_count; ++index) {
            const std::string id = studio.elements()[index].id;
            if (!studio.set_position(id, 0.08f, 0.08f)) {
                return report_error("unable to position " + id + " for review");
            }
            if (!begin_scene(renderer, viewport, bright)) return false;
            aqua::ui::draw_hud_widget(renderer, studio, studio.elements()[index], viewport, state);
            const std::string file_name = "hud-" + snapshot_name(id) +
                                          (bright ? "-bright.png" : "-dark.png");
            if (!finish_scene(renderer, output_root, file_name)) return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    const auto executable = executable_directory();
    if (executable.empty()) {
        report_error("unable to locate the executable directory");
        return 1;
    }
    const std::filesystem::path output_root = argc > 1
        ? std::filesystem::path(argv[1])
        : executable.parent_path().parent_path().parent_path() / "docs" / "renders";
    const std::string resource_root = (executable / "resources").string();

    const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_initialized = SUCCEEDED(com_result);

    bool passed = false;
    {
        aqua::ui::Win32Renderer renderer;
        std::string error;
        if (!renderer.initialize_offscreen(1920U, 1080U, 96.0f, error)) {
            std::cerr << "Snapshot error: " << error << '\n';
        } else {
            aqua::ui::ResourceCatalog catalog;
            const auto resources = catalog.load_all(renderer, resource_root);
            if (resources.required_failures != 0) {
                report_error("required UI resources failed to load");
            } else {
                aqua::modules::ModuleRegistry modules;
                aqua::modules::HudModuleRegistry hud_modules;
                aqua::ui::ClickGui gui;
                gui.set_animations_enabled(false);
                gui.set_player_name("Review Player");
                gui.open();

                const auto telemetry = sample_telemetry();
                if (!prepare_harness(modules, hud_modules, gui.hud_studio(), telemetry)) {
                    // Error already reported.
                } else if (!render_menu_snapshot(renderer, gui, modules, output_root,
                                                 1920.0f, 1080.0f,
                                                 "clickgui-modules-1080p.png")) {
                    // Error already reported.
                } else if (!render_settings_snapshot(renderer, gui, modules, output_root)) {
                    // Error already reported.
                } else if (!render_menu_snapshot(renderer, gui, modules, output_root,
                                                 1280.0f, 720.0f,
                                                 "clickgui-modules-720p.png")) {
                    // Error already reported.
                } else {
                    passed = render_hud_snapshots(renderer, gui, modules, output_root);
                }
                catalog.unload_all(renderer);
            }
            renderer.shutdown();
        }
    }

    if (com_initialized) CoUninitialize();
    if (!passed) return 1;
    std::cout << "All UI snapshots were written to " << output_root.string() << '\n';
    return 0;
}
