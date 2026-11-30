#include "config_store.hpp"
#include "harness_state.hpp"

#include "aqua/hud_module_registry.hpp"
#include "aqua/telemetry_stats.hpp"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <variant>
#include <utility>
#include <vector>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool register_state(aqua::modules::ModuleRegistry& modules, aqua::ui::ClickGui& gui,
                    aqua::modules::HudModuleRegistry& hud_modules) {
    std::string error;
    return aqua::harness::register_harness_modules(modules, hud_modules, gui.hud_studio(), error);
}

void add_text_test_module(aqua::modules::ModuleRegistry& modules) {
    using namespace aqua::modules;
    ModuleDescriptor module{
        "test.serialization", "Serialization test", "Exercises configuration text encoding.",
        "Test", false, {
            {"empty", "Empty", "Empty text value.", SettingKind::text,
             std::string{}, std::string{}, {}, false},
            {"multiline", "Multiline", "Text containing spaces and newlines.", SettingKind::text,
             std::string{}, std::string{}, {}, false}
        }
    };
    require(modules.register_module(std::move(module)) == RegistryError::none,
            "configuration test module should register");
}

void test_hud_module_data_labels() {
    aqua::modules::ModuleRegistry modules;
    aqua::modules::HudModuleRegistry hud;
    aqua::ui::ClickGui gui;
    require(register_state(modules, gui, hud), "default harness modules should register");
    require(modules.modules().size() == 16 && hud.modules().size() == 16,
            "catalogue should contain all 16 modules with runtime implementations");

    hud.update(modules, aqua::modules::HarnessTelemetry{});
    require(hud.display_text("hud.fps").find("FPS —") == 0,
            "FPS must report unavailable until Minecraft present telemetry exists");
    require(hud.display_text("hud.session_timer") == "SESSION —",
            "session timer must show a clean unavailable state without Minecraft");
    require(hud.display_text("hud.battery").empty(),
            "unavailable HUD telemetry must render cleanly");
    auto companion_idle = aqua::modules::HarnessTelemetry{};
    companion_idle.companion_overlay = true;
    companion_idle.minecraft_running = true;
    companion_idle.keyboard_input_hook_available = true;
    companion_idle.mouse_input_hook_available = true;
    hud.update(modules, companion_idle);
    require(hud.display_text("hud.keystrokes").empty() &&
            hud.display_text("hud.cps").empty() &&
            hud.display_text("hud.mouse_buttons").empty(),
            "game input modules must not display values while Minecraft is unfocused");

    require(modules.set_value("hud.fps", "show-frame-time", true) ==
                aqua::modules::RegistryError::none,
            "FPS frame-time visibility should remain configurable");
    hud.update(modules, aqua::modules::HarnessTelemetry{});
    require(hud.display_text("hud.fps").find("— ms") != std::string::npos,
            "frame time must show a clean unavailable state");

    aqua::modules::HarnessTelemetry telemetry;
    telemetry.fps = 60.4;
    telemetry.frame_time_ms = 16.5;
    telemetry.minecraft_running = true;
    telemetry.companion_overlay = true;
    telemetry.keyboard_input_hook_available = true;
    telemetry.mouse_input_hook_available = true;
    telemetry.minecraft_foreground = true;
    telemetry.session_available = true;
    telemetry.session_seconds = 3661;
    telemetry.local_hour = 13;
    telemetry.local_minute = 4;
    telemetry.local_second = 5;
    telemetry.keys_down[0x57] = true;
    telemetry.left_cps = 3;
    telemetry.right_cps = 1;
    telemetry.left_mouse_down = true;
    telemetry.middle_mouse_down = true;
    telemetry.battery_status_available = true;
    telemetry.battery_present = true;
    telemetry.battery_percent = 75;
    telemetry.battery_seconds_remaining = 3661;
    telemetry.stopwatch_running = true;
    telemetry.stopwatch_elapsed_ms = 65430;
    telemetry.countdown_running = true;
    telemetry.countdown_remaining_ms = 90000;
    telemetry.now_playing_available = true;
    telemetry.now_playing_title = "Track One";
    telemetry.now_playing_artist = "Artist";
    telemetry.key_history = {{'W', 100}, {0x20, 200}, {'D', 300}};
    require(modules.set_value("hud.notes", "text", std::string("Mine diamonds")) ==
                aqua::modules::RegistryError::none,
            "notes text should be configurable");
    require(modules.set_value("hud.custom_label", "text", std::string("Aqua Tag")) ==
                aqua::modules::RegistryError::none,
            "custom label text should be configurable");
    hud.update(modules, telemetry);

    require(hud.display_text("hud.fps").find("FPS 60") == 0,
            "FPS should be derived from harness telemetry");
    require(hud.display_text("hud.session_timer") == "SESSION 1:01:01",
            "session timer should format elapsed Minecraft process time");
    require(hud.display_text("hud.battery") ==
                "POWER 75% battery  1:01:01 remaining",
            "battery HUD should display Windows-reported power values");
    require(hud.display_text("hud.keystrokes").find("[W]") != std::string_view::npos,
            "keystrokes should reflect actual harness input");
    require(hud.display_text("hud.cps") == "CPS L 3  R 1" &&
            hud.display_text("hud.mouse_buttons") ==
                "MOUSE LMB:1  RMB:0  MMB:1",
            "CPS and mouse button widgets should reflect input");
    require(hud.display_text("hud.stopwatch") == "STOPWATCH 01:05.43",
            "stopwatch should format elapsed time");
    require(hud.display_text("hud.countdown") == "TIMER 01:30",
            "countdown should format remaining time");
    require(hud.display_text("hud.now_playing") == "Track One  —  Artist",
            "now playing should format media title and artist");
    require(hud.display_text("hud.notes") == "Mine diamonds",
            "notes should display configured text");
    require(hud.display_text("hud.custom_label") == "Aqua Tag",
            "custom label should display configured text");
    require(hud.display_text("hud.key_history") == "KEYS W SPC D",
            "key history should format recent key presses");
    require(hud.display_text("hud.crosshair").empty(),
            "crosshair is rendered graphically without text");
    require(hud.display_text("hud.fps").find("[SIM] ") != 0,
            "measured harness data must not be labeled simulated");
    require(hud.display_text("hud.watermark") == "AQUA  BEDROCK" &&
            hud.display_text("hud.watermark").find("[SIM] ") != 0,
            "the configurable Aqua watermark should be real harness UI, not simulated data");
    require(hud.display_text("hud.clock") == "CLOCK 13:04:05",
            "clock display should use the supplied local wall-clock values");
    require(modules.set_value("hud.clock", "format", std::string("12-hour")) ==
                aqua::modules::RegistryError::none &&
            modules.set_value("hud.session_timer", "prefix", std::string("PLAY")) ==
                aqua::modules::RegistryError::none,
            "dropdown and text settings should accept valid values");
    require(modules.set_value("hud.battery", "show-remaining", false) ==
                aqua::modules::RegistryError::none,
            "power settings should accept valid values");
    hud.update(modules, telemetry);
    require(hud.display_text("hud.clock") == "CLOCK 01:04:05 PM" &&
            hud.display_text("hud.session_timer") == "PLAY 1:01:01" &&
            hud.display_text("hud.battery") == "POWER 75% battery",
            "module settings should change their corresponding HUD output");
    require(modules.set_value("hud.clock", "show-seconds", false) ==
                aqua::modules::RegistryError::none,
            "clock seconds visibility should be configurable");
    telemetry.local_hour = 0;
    hud.update(modules, telemetry);
    require(hud.display_text("hud.clock") == "CLOCK 12:04 AM",
            "12-hour clock should format midnight correctly and honor seconds visibility");
    require(modules.find_module("hud.coordinates") == nullptr &&
            modules.find_module("hud.ping") == nullptr &&
            modules.find_module("movement.reach_display") == nullptr &&
            modules.find_module("advanced.replay") == nullptr &&
            modules.find_module("visual.hitboxes") == nullptr,
            "unimplemented, game-side and excluded entries must be absent");
}

void test_telemetry_statistics() {
    const auto fps = aqua::telemetry::fps_from_present_events(600, 10.0);
    require(fps && std::abs(*fps - 60.0) < 0.001,
            "Minecraft FPS should be computed from filtered present events and elapsed time");
    const auto frametime = aqua::telemetry::frametime_milliseconds(1000, 11667, 1000000);
    require(frametime && std::abs(*frametime - 10.667) < 0.001,
            "frametime should be derived from Minecraft process QPC present timestamps");
    std::vector<double> low_frames{60.0, 55.0, 50.0, 45.0, 40.0};
    const auto one_percent = aqua::telemetry::percentile_low(low_frames, 0.01);
    require(one_percent && *one_percent == 40.0,
            "rolling low-FPS calculation should use the lowest percentile value");
}

void test_config_round_trip_and_transactionality() {
    aqua::modules::ModuleRegistry source_modules;
    aqua::modules::HudModuleRegistry source_hud;
    aqua::ui::ClickGui source_gui;
    require(register_state(source_modules, source_gui, source_hud),
            "source harness modules should register");
    add_text_test_module(source_modules);
    require(source_modules.set_enabled("hud.fps", false) == aqua::modules::RegistryError::none,
            "FPS module should be configurable");
    require(source_modules.set_visible("hud.fps", false) == aqua::modules::RegistryError::none,
            "module visibility should be configurable");
    require(source_modules.set_favorite("hud.fps", true) == aqua::modules::RegistryError::none,
            "module favorite state should be configurable");
    require(source_modules.set_keybind("hud.fps", {0x46, true, false, false}) ==
                aqua::modules::RegistryError::none,
            "module keybind should be configurable");
    require(source_modules.set_hold_keybind("hud.fps", true) == aqua::modules::RegistryError::none,
            "module hold-key state should be configurable");
    require(source_modules.set_value("hud.fps", "hold-mode", true) == aqua::modules::RegistryError::none,
            "hold-key setting should be configurable");
    require(source_modules.set_value("hud.clock", "format", std::string("12-hour")) ==
                aqua::modules::RegistryError::none,
            "typed module settings should be configurable");
    require(source_modules.set_value("hud.clock", "padding-x", 14.0) ==
                aqua::modules::RegistryError::none &&
            source_modules.set_value("hud.clock", "padding-y", 3.5) ==
                aqua::modules::RegistryError::none,
            "independent HUD padding should be configurable");
    require(source_modules.set_value("hud.clock", "background-color",
                aqua::modules::ColorValue{24, 31, 44, 190}) == aqua::modules::RegistryError::none,
            "HUD background color should be configurable");
    const std::string multiline = "first line\nsecond line with spaces";
    require(source_modules.set_value("test.serialization", "multiline", multiline) ==
                aqua::modules::RegistryError::none,
            "text settings should accept UTF-8 content");
    source_gui.set_ui_scale(1.2f);
    source_gui.set_grain_opacity(0.047f);
    source_gui.set_grain_texture(aqua::ui::GrainTexture::standard);
    source_gui.set_animations_enabled(false);
    source_gui.set_gui_toggle_key(0x70);
    source_gui.set_emote_wheel_key('J');
    source_gui.set_emote_wheel_hold_to_open(false);
    source_gui.set_rickroll_enabled(true);
    source_gui.set_vsync_enabled(false);
    require(source_gui.set_frame_limit(144),
            "frame limiter should accept a supported cap");
    require(!source_gui.set_frame_limit(14) && source_gui.frame_limit() == 144,
            "invalid frame caps should be rejected without changing the saved value");
    auto appearance = source_gui.theme();
    appearance.background_opacity = 0.73f;
    appearance.corner_radius = 18.0f;
    appearance.border_thickness = 1.75f;
    appearance.border_enabled = false;
    appearance.background = {20, 23, 31, 238};
    appearance.accent = {60, 190, 218, 255};
    appearance.text = {225, 233, 244, 255};
    source_gui.set_theme(appearance);
    source_gui.hud_studio().set_grid_spacing_pixels(24.0f);
    require(source_gui.hud_studio().set_anchor("hud.clock", aqua::ui::HudAnchor::bottom_right),
            "HUD anchors should be configurable");
    require(source_gui.hud_studio().set_scale("hud.clock", 1.25f),
            "HUD scale should be configurable");
    require(source_gui.hud_studio().set_position("hud.clock", 0.81f, 0.88f),
            "HUD position should be configurable");
    require(source_gui.hud_studio().set_opacity("hud.clock", 0.55f),
            "HUD opacity should be configurable");
    require(source_gui.hud_studio().set_locked("hud.clock", true),
            "HUD locking should be configurable");

    const auto temp = std::filesystem::temp_directory_path() /
        ("aqua-harness-tests-" + std::to_string(GetCurrentProcessId()) + "-" +
         std::to_string(GetTickCount64()));
    const aqua::harness::ConfigStore store(temp / "profiles" / "test.aqua-profile");
    const auto saved = store.save(source_modules, source_gui);
    require(saved.ok, "configuration should save atomically");

    aqua::modules::ModuleRegistry restored_modules;
    aqua::modules::HudModuleRegistry restored_hud;
    aqua::ui::ClickGui restored_gui;
    require(register_state(restored_modules, restored_gui, restored_hud),
            "restored harness modules should register");
    add_text_test_module(restored_modules);
    const auto loaded = store.load(restored_modules, restored_gui);
    require(loaded.ok && loaded.file_found, ("saved configuration should load: " + loaded.message).c_str());
    const auto* fps = restored_modules.find_module("hud.fps");
    require(fps != nullptr && !fps->enabled && !fps->visible && fps->favorite &&
            fps->keybind.key_code == 0x46 && fps->keybind.control && fps->hold_keybind,
            "module state and keybind should survive a restart");
    const auto* clock_format = restored_modules.find_setting("hud.clock", "format");
    require(clock_format != nullptr && std::get<std::string>(clock_format->value) == "12-hour",
            "profile module settings should survive a restart");
    const auto* padding_x = restored_modules.find_setting("hud.clock", "padding-x");
    const auto* padding_y = restored_modules.find_setting("hud.clock", "padding-y");
    require(padding_x != nullptr && std::get<double>(padding_x->value) == 14.0 &&
            padding_y != nullptr && std::get<double>(padding_y->value) == 3.5,
            "independent widget padding should survive a restart");
    const auto* background_color = restored_modules.find_setting("hud.clock", "background-color");
    require(background_color != nullptr &&
            std::get<aqua::modules::ColorValue>(background_color->value) ==
                aqua::modules::ColorValue{24, 31, 44, 190},
            "individual widget background color should survive a restart");
    const auto* empty = restored_modules.find_setting("test.serialization", "empty");
    const auto* text = restored_modules.find_setting("test.serialization", "multiline");
    require(empty != nullptr && std::get<std::string>(empty->value).empty(),
            "empty text values should survive serialization");
    require(text != nullptr && std::get<std::string>(text->value) == multiline,
            "multiline text should survive serialization");
    require(std::abs(restored_gui.ui_scale() - 1.2f) < 0.001f &&
            std::abs(restored_gui.grain_opacity() - 0.047f) < 0.001f &&
            restored_gui.grain_texture() == aqua::ui::GrainTexture::standard &&
            !restored_gui.animations_enabled() && restored_gui.gui_toggle_key() == 0x70 &&
            restored_gui.emote_wheel_key() == 'J' &&
            !restored_gui.emote_wheel_hold_to_open() &&
            restored_gui.rickroll_enabled() &&
            !restored_gui.vsync_enabled() && restored_gui.frame_limit() == 144,
            "global UI settings should survive a restart");
    require(std::abs(restored_gui.theme().background_opacity - 0.73f) < 0.001f &&
            std::abs(restored_gui.theme().corner_radius - 18.0f) < 0.001f &&
            std::abs(restored_gui.theme().border_thickness - 1.75f) < 0.001f &&
            !restored_gui.theme().border_enabled &&
            restored_gui.theme().background.red == 20 &&
            restored_gui.theme().background.green == 23 &&
            restored_gui.theme().background.blue == 31 &&
            restored_gui.theme().background.alpha == 238 &&
            restored_gui.theme().accent.red == 60 &&
            restored_gui.theme().accent.green == 190 &&
            restored_gui.theme().accent.blue == 218 &&
            restored_gui.theme().accent.alpha == 255 &&
            restored_gui.theme().text.red == 225 &&
            restored_gui.theme().text.green == 233 &&
            restored_gui.theme().text.blue == 244 &&
            restored_gui.theme().text.alpha == 255,
            "appearance colors and surface settings should survive a restart");
    require(std::abs(restored_gui.hud_studio().grid_spacing_pixels() - 24.0f) < 0.001f,
            "HUD grid spacing should survive a restart");

    const auto element = std::find_if(restored_gui.hud_studio().elements().begin(),
        restored_gui.hud_studio().elements().end(),
        [](const aqua::ui::HudElement& value) { return value.id == "hud.clock"; });
    require(element != restored_gui.hud_studio().elements().end() &&
            element->anchor == aqua::ui::HudAnchor::bottom_right &&
            std::abs(element->scale - 1.25f) < 0.001f &&
            std::abs(element->opacity - 0.55f) < 0.001f && element->locked,
            "HUD anchor, scale, opacity and lock state should survive a restart");

    const auto legacy_path = temp / "legacy.cfg";
    {
        std::ofstream legacy(legacy_path, std::ios::binary | std::ios::trunc);
        legacy << "AQUA_HARNESS_CONFIG 1\n"
               << "GLOBAL 1 0.025 1 1 161 0 16\n"
               << "END\n";
    }
    aqua::modules::ModuleRegistry legacy_modules;
    aqua::modules::HudModuleRegistry legacy_hud;
    aqua::ui::ClickGui legacy_gui;
    require(register_state(legacy_modules, legacy_gui, legacy_hud),
            "legacy configuration modules should register");
    const aqua::harness::ConfigStore legacy_store(legacy_path);
    const auto legacy_loaded = legacy_store.load(legacy_modules, legacy_gui);
    require(legacy_loaded.ok && legacy_gui.vsync_enabled() && legacy_gui.frame_limit() == 0,
            "version-one profiles should migrate to safe default frame pacing");
    const auto legacy_v2_path = temp / "legacy-v2.cfg";
    {
        std::ofstream legacy(legacy_v2_path, std::ios::binary | std::ios::trunc);
        legacy << "AQUA_HARNESS_CONFIG 2\n"
               << "GLOBAL 1 0.025 1 1 161 0 16 0 1\n"
               << "END\n";
    }
    aqua::modules::ModuleRegistry legacy_v2_modules;
    aqua::modules::HudModuleRegistry legacy_v2_hud;
    aqua::ui::ClickGui legacy_v2_gui;
    require(register_state(legacy_v2_modules, legacy_v2_gui, legacy_v2_hud),
            "version-two configuration modules should register");
    const aqua::harness::ConfigStore legacy_v2_store(legacy_v2_path);
    const auto legacy_v2_loaded = legacy_v2_store.load(legacy_v2_modules, legacy_v2_gui);
    require(legacy_v2_loaded.ok && legacy_v2_gui.vsync_enabled() &&
            std::abs(legacy_v2_gui.theme().background_opacity -
                     aqua::ui::Theme{}.background_opacity) < 0.001f,
            "version-two profiles should retain their settings and migrate to default appearance values");

    const auto prior_enabled = fps->enabled;
    const auto legacy_v3_path = temp / "legacy-v3.cfg";
    {
        std::ofstream legacy(legacy_v3_path, std::ios::binary | std::ios::trunc);
        legacy << "AQUA_HARNESS_CONFIG 3\n"
               << "GLOBAL 1 0.025 1 1 161 0 16 0 1 0.94 12 1 1 "
               << "18 19 24 238 43 118 251 255 243 243 246 255\n"
               << "END\n";
    }
    aqua::modules::ModuleRegistry legacy_v3_modules;
    aqua::modules::HudModuleRegistry legacy_v3_hud;
    aqua::ui::ClickGui legacy_v3_gui;
    require(register_state(legacy_v3_modules, legacy_v3_gui, legacy_v3_hud),
            "version-three configuration modules should register");
    const aqua::harness::ConfigStore legacy_v3_store(legacy_v3_path);
    const auto legacy_v3_loaded = legacy_v3_store.load(legacy_v3_modules, legacy_v3_gui);
    require(legacy_v3_loaded.ok &&
            legacy_v3_gui.theme().background.red == 0 &&
            legacy_v3_gui.theme().background.alpha == 255 &&
            std::abs(legacy_v3_gui.theme().background_opacity - 1.0f) < 0.001f &&
            std::abs(legacy_v3_gui.theme().corner_radius - 8.0f) < 0.001f &&
            legacy_v3_gui.theme().accent.red == 104 &&
            legacy_v3_gui.theme().accent.green == 162 &&
            legacy_v3_gui.theme().accent.blue == 176 &&
            std::abs(legacy_v3_gui.grain_opacity()) < 0.001f,
            "version-three default appearance should migrate to the opaque minimal theme");

    const auto unavailable_path = temp / "unavailable.cfg";
    {
        std::ofstream invalid_module(unavailable_path, std::ios::binary | std::ios::trunc);
        invalid_module << "AQUA_HARNESS_CONFIG 2\n"
                       << "GLOBAL 1 0.025 1 1 161 0 16 0 1\n"
                       << "MODULE \"hud.coordinates\" 1 1 0 0 0 0 0 0 0\n"
                       << "END\n";
    }
    const aqua::harness::ConfigStore unavailable_store(unavailable_path);
    const auto unavailable_loaded = unavailable_store.load(restored_modules, restored_gui);
    require(unavailable_loaded.ok &&
            restored_modules.find_module("hud.fps")->enabled == prior_enabled,
            "legacy records for modules omitted from release UI should be safely ignored");

    {
        std::ofstream corrupt(store.path(), std::ios::binary | std::ios::trunc);
        corrupt << "AQUA_HARNESS_CONFIG 1\nGLOBAL 9 0.2 0 1 1 1 16\nEND\n";
    }
    const auto rejected = store.load(restored_modules, restored_gui);
    require(!rejected.ok && rejected.file_found,
            "invalid configuration should return a surfaced validation error");
    require(restored_modules.find_module("hud.fps")->enabled == prior_enabled,
            "invalid configuration must not partially mutate live state");
    std::error_code cleanup_error;
    std::filesystem::remove_all(temp, cleanup_error);
    require(!cleanup_error, "temporary test configuration should be removed");
}

void test_rickroll_interface_toggle_requests_browser_open() {
    aqua::modules::ModuleRegistry modules;
    aqua::ui::ClickGui gui;
    gui.set_ui_scale(1.0f); // hard-coded click coordinates below use the unit-scale layout
    gui.open();
    const aqua::ui::Viewport viewport{1920.0f, 1080.0f, 1.0f};
    const auto click = [&gui, &modules, viewport](float x, float y) {
        aqua::input::Event event{};
        event.type = aqua::input::EventType::pointer_down;
        event.button = aqua::input::MouseButton::left;
        event.x = x;
        event.y = y;
        gui.handle_event(event, modules, viewport);
    };

    require(!gui.rickroll_enabled(), "Rick Roll should be disabled by default");
    click(950.0f, 235.0f);
    click(640.0f, 305.0f);
    click(1390.0f, 621.0f);
    require(gui.rickroll_enabled(), "the Interface Rick Roll toggle should turn on");
    require(gui.take_rickroll_open_request(),
            "enabling Rick Roll should request a browser open");
    require(!gui.take_rickroll_open_request(),
            "the Rick Roll request should be consumable only once");
    click(1390.0f, 621.0f);
    require(!gui.rickroll_enabled() && !gui.take_rickroll_open_request(),
            "disabling Rick Roll should not request a browser open");
}

}

int main() {
    try {
        test_hud_module_data_labels();
        test_telemetry_statistics();
        test_config_round_trip_and_transactionality();
        test_rickroll_interface_toggle_requests_browser_open();
        std::cout << "All standalone harness tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Harness test failure: " << error.what() << '\n';
        return 1;
    }
}
