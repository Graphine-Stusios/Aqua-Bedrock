#include "harness_state.hpp"

#include <utility>
#include <vector>

namespace aqua::harness {
namespace {

modules::SettingDescriptor toggle(std::string id, std::string label, std::string description, bool value) {
    return {std::move(id), std::move(label), std::move(description), modules::SettingKind::toggle,
            value, value, {}, false};
}

modules::SettingDescriptor dropdown(std::string id, std::string label, std::string description,
                                    std::string value, std::vector<std::string> options) {
    return {std::move(id), std::move(label), std::move(description), modules::SettingKind::dropdown,
            value, value, modules::DropdownOptions{std::move(options)}, false};
}

modules::SettingDescriptor text(std::string id, std::string label, std::string description,
                                std::string value) {
    return {std::move(id), std::move(label), std::move(description), modules::SettingKind::text,
            value, value, {}, false};
}

modules::SettingDescriptor slider(std::string id, std::string label, std::string description,
                                  double value, double minimum, double maximum) {
    return {std::move(id), std::move(label), std::move(description), modules::SettingKind::slider,
            value, value, modules::SliderRange{minimum, maximum}, false};
}

modules::SettingDescriptor color(std::string id, modules::ColorValue value) {
    return {std::move(id), "Text color", "Color used by this HUD display.",
            modules::SettingKind::color, value, value, {}, false};
}

std::vector<modules::SettingDescriptor> shared_settings(modules::ColorValue value) {
    return {slider("opacity", "Opacity", "HUD element opacity.", 1.0, 0.0, 1.0),
            color("color", value),
            toggle("hold-mode", "Hold keybind", "Keep enabled only while its key is held.", false)};
}

bool add_one(modules::ModuleRegistry& modules, modules::HudModuleRegistry& hud_modules,
             ui::HudStudio& hud_layout, modules::ModuleDescriptor module,
             modules::HudDataSource source, bool simulated, float y, float width,
             std::string& error) {
    const auto id = module.id;
    const auto name = module.name;
    const bool default_enabled = module.enabled;
    const auto result = modules.register_module(std::move(module));
    if (result != modules::RegistryError::none) {
        error = std::string(modules::error_message(result));
        return false;
    }
    if (!hud_modules.register_module({id, name, source, simulated})) {
        error = "Duplicate or invalid HUD module registration: " + id;
        return false;
    }

    ui::HudElement element;
    element.id = id;
    element.label = name;
    element.x = 0.035f;
    element.y = y;
    element.width = width;
    element.height = 0.065f;
    element.default_x = element.x;
    element.default_y = element.y;
    element.resizable = true;
    element.enabled = default_enabled;
    element.default_enabled = default_enabled;
    element.simulated = simulated;
    if (!hud_layout.register_element(std::move(element))) {
        error = "HUD layout registration failed for: " + id;
        return false;
    }
    return true;
}

}

bool register_harness_modules(modules::ModuleRegistry& modules,
                              modules::HudModuleRegistry& hud_modules,
                              ui::HudStudio& hud_layout,
                              std::string& error) {
    using namespace modules;
    const ColorValue aqua{43, 118, 251, 255};
    const ColorValue white{243, 243, 246, 255};

    auto fps_settings = shared_settings(aqua);
    fps_settings.insert(fps_settings.begin(),
        toggle("show-frame-time", "Frame time", "Include measured harness frame time.", false));
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.fps", "FPS", "Shows measured standalone harness frame rate.", "HUD",
         true, std::move(fps_settings)}, HudDataSource::fps, false, 0.035f, 0.22f, error)) return false;

    auto coordinate_settings = shared_settings(white);
    coordinate_settings.insert(coordinate_settings.begin(), {
        toggle("show-x", "X axis", "Show simulated X coordinate.", true),
        toggle("show-y", "Y axis", "Show simulated Y coordinate.", true),
        toggle("show-z", "Z axis", "Show simulated Z coordinate.", true),
        slider("precision", "Precision", "Decimal places in simulated coordinates.", 1.0, 0.0, 3.0)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.coordinates", "Coordinates", "Simulated coordinates; no Minecraft player data is connected.",
         "HUD", false, std::move(coordinate_settings)},
        HudDataSource::coordinates, true, 0.12f, 0.30f, error)) return false;

    auto direction_settings = shared_settings(white);
    direction_settings.insert(direction_settings.begin(),
        dropdown("format", "Heading format", "Choose how the simulated heading is displayed.",
                 "Degrees", {"Cardinal", "Degrees"}));
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.direction", "Direction", "Simulated compass heading; not read from a game.", "HUD",
         false, std::move(direction_settings)},
        HudDataSource::direction, true, 0.205f, 0.22f, error)) return false;

    auto timer_settings = shared_settings(aqua);
    timer_settings.insert(timer_settings.begin(),
        {toggle("show-seconds", "Show seconds", "Include seconds in the harness session timer.", true),
         text("prefix", "Label prefix", "Text shown before the elapsed harness time.", "SESSION")});
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.session_timer", "Session Timer", "Time elapsed since this harness started.", "HUD",
         true, std::move(timer_settings)},
        HudDataSource::session_timer, false, 0.29f, 0.25f, error)) return false;

    auto keystroke_settings = shared_settings(white);
    keystroke_settings.insert(keystroke_settings.begin(), {
        toggle("show-space", "Space", "Show Space key state.", true),
        toggle("show-shift", "Shift", "Show Shift key state.", true),
        toggle("show-control", "Control", "Show Control key state.", true)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.keystrokes", "Keystrokes", "Shows keyboard and mouse input received by the harness.", "HUD",
         true, std::move(keystroke_settings)},
        HudDataSource::keystrokes, false, 0.375f, 0.43f, error)) return false;

    auto cps_settings = shared_settings(aqua);
    cps_settings.insert(cps_settings.begin(), {
        toggle("show-left", "Left CPS", "Show clicks per second for the left mouse button.", true),
        toggle("show-right", "Right CPS", "Show clicks per second for the right mouse button.", true),
        slider("window-ms", "Window", "CPS measurement window in milliseconds.", 1000.0, 250.0, 2000.0)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.cps", "CPS", "Counts actual mouse clicks in the standalone harness.", "HUD",
         false, std::move(cps_settings)},
        HudDataSource::cps, false, 0.46f, 0.26f, error)) return false;

    auto ping_settings = shared_settings(white);
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.ping", "Ping", "Simulated latency; no game server connection exists.", "HUD",
         false, std::move(ping_settings)},
        HudDataSource::ping, true, 0.545f, 0.20f, error)) return false;

    auto armor_settings = shared_settings(white);
    armor_settings.insert(armor_settings.begin(),
        toggle("show-health", "Health", "Include simulated health next to armor status.", true));
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.armor_status", "Armor / Status", "Simulated values; no inventory or player state is connected.",
         "HUD", false, std::move(armor_settings)},
        HudDataSource::armor_status, true, 0.63f, 0.35f, error)) return false;

    return true;
}

} // namespace aqua::harness
