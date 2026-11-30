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
    return {std::move(id), "Text color", "Color used by this HUD widget's text.",
            modules::SettingKind::color, value, value, {}, false};
}

modules::SettingDescriptor background_color() {
    return {"background-color", "Background color", "Fill color behind this HUD widget's content.",
            modules::SettingKind::color, modules::ColorValue{0, 0, 0, 140},
            modules::ColorValue{0, 0, 0, 140}, {}, false};
}

std::vector<modules::SettingDescriptor> shared_settings(modules::ColorValue value) {
    return {slider("scale", "Scale", "HUD element scale.", 1.0, 0.5, 2.5),
            slider("opacity", "Opacity", "HUD element opacity.", 1.0, 0.0, 1.0),
            color("color", value),
            toggle("background-enabled", "Background", "Show semi-transparent background behind widget.", true),
            background_color(),
            slider("padding-x", "Horizontal padding", "Space inside the widget's left and right edges.",
                   8.0, 0.0, 32.0),
            slider("padding-y", "Vertical padding", "Space inside the widget's top and bottom edges.",
                   7.0, 0.0, 32.0),
            toggle("hold-mode", "Hold keybind", "Keep enabled only while its key is held.", false)};
}

bool add_one(modules::ModuleRegistry& modules, modules::HudModuleRegistry& hud_modules,
             ui::HudStudio& hud_layout, modules::ModuleDescriptor module,
             modules::HudDataSource source, float x, float y, float width,
             std::string& error) {
    const auto id = module.id;
    const auto name = module.name;
    const bool default_enabled = module.enabled;
    const auto result = modules.register_module(std::move(module));
    if (result != modules::RegistryError::none) {
        error = std::string(modules::error_message(result));
        return false;
    }
    if (!hud_modules.register_module({id, name, source, false})) {
        error = "Duplicate or invalid HUD module registration: " + id;
        return false;
    }

    ui::HudElement element;
    element.id = id;
    element.label = name;
    element.x = x;
    element.y = y;
    element.width = width;
    element.height = 0.065f;
    element.default_x = element.x;
    element.default_y = element.y;
    element.resizable = true;
    element.enabled = default_enabled;
    element.default_enabled = default_enabled;
    element.simulated = false;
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
    const ColorValue aqua{255, 255, 255, 255};
    const ColorValue white{255, 255, 255, 255};

    auto fps_settings = shared_settings(aqua);
    fps_settings.insert(fps_settings.begin(),
        toggle("show-frame-time", "Frame time",
               "Include Minecraft frametime when telemetry is available.", false));
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.fps", "FPS", "Minecraft frame timing from Windows DXGI events.", "Performance",
         true, std::move(fps_settings)}, HudDataSource::fps, 0.035f, 0.035f, 0.22f, error)) return false;


    auto timer_settings = shared_settings(aqua);
    timer_settings.insert(timer_settings.begin(),
        {toggle("show-seconds", "Show seconds", "Include seconds in the Minecraft session timer.", true),
         text("prefix", "Label prefix", "Text shown before the elapsed Minecraft session time.", "SESSION")});
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.session_timer", "Session Timer", "Time since the Minecraft process started.", "Utility",
         true, std::move(timer_settings)},
        HudDataSource::session_timer, 0.035f, 0.29f, 0.25f, error)) return false;

    auto keystroke_settings = shared_settings(white);
    keystroke_settings.insert(keystroke_settings.begin(), {
        toggle("show-space", "Space bar", "Show Space bar key state.", true),
        toggle("show-mouse", "Mouse buttons", "Show LMB and RMB key states.", true),
        toggle("show-cps", "Show CPS", "Show clicks per second on mouse buttons.", true)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.keystrokes", "Keystrokes", "Shows configured key states while Minecraft is focused.", "Input",
         true, std::move(keystroke_settings)},
        HudDataSource::keystrokes, 0.035f, 0.375f, 0.43f, error)) return false;

    auto cps_settings = shared_settings(aqua);
    cps_settings.insert(cps_settings.begin(), {
        toggle("show-left", "Left CPS", "Show clicks per second for the left mouse button.", true),
        toggle("show-right", "Right CPS", "Show clicks per second for the right mouse button.", true),
        slider("window-ms", "Window", "CPS measurement window in milliseconds.", 1000.0, 250.0, 2000.0)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.cps", "CPS", "Counts left and right clicks while Minecraft is focused.", "Input",
         false, std::move(cps_settings)},
        HudDataSource::cps, 0.035f, 0.46f, 0.26f, error)) return false;

    auto mouse_settings = shared_settings(white);
    mouse_settings.insert(mouse_settings.begin(), {
        toggle("show-left", "Left button", "Show left mouse button state.", true),
        toggle("show-right", "Right button", "Show right mouse button state.", true),
        toggle("show-middle", "Middle button", "Show middle mouse button state.", true)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.mouse_buttons", "Mouse Buttons", "Shows mouse buttons pressed while Minecraft is focused.",
         "Input", false, std::move(mouse_settings)},
        HudDataSource::mouse_buttons, 0.035f, 0.545f, 0.27f, error)) return false;

    auto clock_settings = shared_settings(white);
    clock_settings.insert(clock_settings.begin(), {
        dropdown("format", "Time format", "Choose the local clock format.",
                 "24-hour", {"24-hour", "12-hour"}),
        toggle("show-seconds", "Show seconds", "Include seconds in the local clock.", true)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.clock", "Clock", "This computer's local time.", "Utility",
         true, std::move(clock_settings)},
        HudDataSource::clock, 0.035f, 0.63f, 0.22f, error)) return false;

    auto battery_settings = shared_settings(white);
    battery_settings.insert(battery_settings.begin(),
        toggle("show-remaining", "Time remaining", "Show Windows' remaining battery estimate when available.", true));
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.battery", "Battery & Power", "Battery percent, charging, and remaining time from Windows.",
         "Utility", false, std::move(battery_settings)},
        HudDataSource::battery_status, 0.035f, 0.715f, 0.35f, error)) return false;

    auto watermark_settings = shared_settings(aqua);
    watermark_settings.insert(watermark_settings.begin(), {
        text("label", "Brand label", "Text displayed before the edition name.", "AQUA"),
        toggle("show-edition", "Show edition", "Append BEDROCK to the watermark.", true)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.watermark", "Aqua Watermark", "Editable Aqua Bedrock overlay branding.",
         "Interface", true, std::move(watermark_settings)},
        HudDataSource::watermark, 0.78f, 0.035f, 0.19f, error)) return false;

    // --- Stopwatch ---
    auto stopwatch_settings = shared_settings(white);
    stopwatch_settings.insert(stopwatch_settings.begin(), {
        toggle("show-ms", "Show milliseconds", "Display tenths of a second.", true)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.stopwatch", "Stopwatch", "Manual stopwatch with start/stop toggle via keybind.",
         "Utility", false, std::move(stopwatch_settings)},
        HudDataSource::stopwatch, 0.035f, 0.80f, 0.30f, error)) return false;

    // --- Countdown Timer ---
    auto countdown_settings = shared_settings(white);
    countdown_settings.insert(countdown_settings.begin(), {
        slider("duration-minutes", "Duration (min)", "Countdown minutes.", 5.0, 0.0, 120.0),
        slider("duration-seconds", "Duration (sec)", "Countdown seconds.", 0.0, 0.0, 59.0)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.countdown", "Countdown Timer", "Countdown timer, starts on keybind press.",
         "Utility", false, std::move(countdown_settings)},
        HudDataSource::countdown, 0.035f, 0.87f, 0.30f, error)) return false;

    // --- Now Playing ---
    auto np_settings = shared_settings(white);
    np_settings.insert(np_settings.begin(), {
        toggle("show-artist", "Show artist", "Show the artist name.", true)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.now_playing", "Now Playing", "Currently playing media from Windows media session.",
         "Info", false, std::move(np_settings)},
        HudDataSource::now_playing, 0.35f, 0.035f, 0.35f, error)) return false;

    // --- Notes / Todo ---
    auto notes_settings = shared_settings(white);
    notes_settings.insert(notes_settings.begin(), {
        text("text", "Notes", "Text to display on the overlay.", "")
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.notes", "Notes", "Displays custom note text on the overlay.",
         "Info", false, std::move(notes_settings)},
        HudDataSource::notes, 0.35f, 0.12f, 0.30f, error)) return false;

    // --- Custom Text / Image Label ---
    auto custom_label_settings = shared_settings(white);
    custom_label_settings.insert(custom_label_settings.begin(), {
        text("text", "Label text", "Custom text shown on the overlay.", ""),
        text("image-path", "Image path", "Optional PNG/JPG image file path.", "")
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.custom_label", "Custom Label", "Displays custom text or image on the overlay.",
         "Info", false, std::move(custom_label_settings)},
        HudDataSource::custom_label, 0.35f, 0.20f, 0.25f, error)) return false;

    // --- Key Press History ---
    auto key_history_settings = shared_settings(white);
    key_history_settings.insert(key_history_settings.begin(), {
        slider("history-count", "History length", "Number of recent keys to show.", 10.0, 3.0, 25.0)
    });
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.key_history", "Key History", "Shows recently pressed keys.",
         "Input", false, std::move(key_history_settings)},
        HudDataSource::key_history, 0.035f, 0.545f, 0.40f, error)) return false;

    // --- Custom Crosshair ---
    auto crosshair_settings = shared_settings(white);
    crosshair_settings.insert(crosshair_settings.begin(), {
        dropdown("shape", "Shape", "Crosshair shape.", "cross", {"cross", "dot", "circle"}),
        slider("crosshair-size", "Size", "Overall crosshair size in pixels.", 12.0, 2.0, 40.0),
        slider("gap", "Center gap", "Gap around the center in pixels.", 3.0, 0.0, 20.0),
        slider("thickness", "Line thickness", "Thickness of crosshair lines.", 2.0, 1.0, 8.0),
        toggle("outline-enabled", "Outline", "Draw an outline around the crosshair.", true),
        color("outline-color", ColorValue{0, 0, 0, 200}),
        slider("outline-thickness", "Outline thickness", "Outline thickness in pixels.", 1.0, 0.5, 4.0)
    });
    // Crosshair registered as a non-background element centered on screen
    {
        const auto id = std::string("hud.crosshair");
        const auto name = std::string("Custom Crosshair");
        const auto result = modules.register_module(
            {id, name, "Customizable crosshair overlay centered on screen.",
             "Interface", false, std::move(crosshair_settings)});
        if (result != modules::RegistryError::none) {
            error = std::string(modules::error_message(result));
            return false;
        }
        if (!hud_modules.register_module({id, name, HudDataSource::crosshair, false})) {
            error = "Duplicate or invalid HUD module registration: " + id;
            return false;
        }
        ui::HudElement element;
        element.id = id;
        element.label = name;
        element.x = 0.5f;
        element.y = 0.5f;
        element.width = 0.05f;
        element.height = 0.065f;
        element.default_x = element.x;
        element.default_y = element.y;
        element.resizable = true;
        element.enabled = false;
        element.default_enabled = false;
        element.simulated = false;
        if (!hud_layout.register_element(std::move(element))) {
            error = "HUD layout registration failed for: " + id;
            return false;
        }
    }

    // --- Screenshot (virtual module for hotkey) ---
    auto screenshot_settings = shared_settings(white);
    // No extra settings needed; triggered by keybind
    if (!add_one(modules, hud_modules, hud_layout,
        {"hud.screenshot", "Screenshot", "Screenshot hotkey for capturing the game window.",
         "Interface", false, std::move(screenshot_settings)},
        HudDataSource::screenshot, 0.78f, 0.12f, 0.19f, error)) return false;

    return true;
}

} // namespace aqua::harness
