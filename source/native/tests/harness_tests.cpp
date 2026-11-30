#include "config_store.hpp"
#include "harness_state.hpp"

#include "aqua/hud_module_registry.hpp"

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
    require(modules.modules().size() == 8 && hud.modules().size() == 8,
            "all harness HUD modules should be registered");

    aqua::modules::HarnessTelemetry telemetry;
    telemetry.fps = 60.4;
    telemetry.frame_time_ms = 16.5;
    telemetry.session_seconds = 3661;
    telemetry.keys_down[0x57] = true;
    telemetry.left_cps = 3;
    telemetry.right_cps = 1;
    hud.update(modules, telemetry);

    require(hud.display_text("hud.fps").find("FPS 60") == 0,
            "FPS should be derived from harness telemetry");
    require(hud.display_text("hud.session_timer") == "SESSION 01:01:01",
            "session timer should format elapsed harness time");
    require(hud.display_text("hud.keystrokes").find("[W]") != std::string_view::npos,
            "keystrokes should reflect actual harness input");
    require(hud.display_text("hud.coordinates").find("[SIM] ") == 0 &&
            hud.display_text("hud.ping").find("[SIM] ") == 0,
            "simulated game values must be clearly labeled");
    require(hud.display_text("hud.fps").find("[SIM] ") != 0,
            "measured harness data must not be labeled simulated");
    require(modules.set_value("hud.direction", "format", std::string("Cardinal")) ==
                aqua::modules::RegistryError::none &&
            modules.set_value("hud.session_timer", "prefix", std::string("PLAY")) ==
                aqua::modules::RegistryError::none,
            "dropdown and text settings should accept valid values");
    hud.update(modules, telemetry);
    require(hud.display_text("hud.direction") == "[SIM] North-West" &&
            hud.display_text("hud.session_timer") == "PLAY 01:01:01",
            "dropdown and text settings should affect HUD output");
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
    require(source_modules.set_value("hud.coordinates", "precision", 2.0) ==
                aqua::modules::RegistryError::none,
            "typed module settings should be configurable");
    const std::string multiline = "first line\nsecond line with spaces";
    require(source_modules.set_value("test.serialization", "multiline", multiline) ==
                aqua::modules::RegistryError::none,
            "text settings should accept UTF-8 content");
    source_gui.set_ui_scale(1.2f);
    source_gui.set_grain_opacity(0.047f);
    source_gui.set_grain_texture(aqua::ui::GrainTexture::standard);
    source_gui.set_animations_enabled(false);
    source_gui.set_gui_toggle_key(0x70);
    source_gui.hud_studio().set_grid_spacing_pixels(24.0f);
    require(source_gui.hud_studio().set_anchor("hud.coordinates", aqua::ui::HudAnchor::bottom_right),
            "HUD anchors should be configurable");
    require(source_gui.hud_studio().set_scale("hud.coordinates", 1.25f),
            "HUD scale should be configurable");
    require(source_gui.hud_studio().set_position("hud.coordinates", 0.81f, 0.88f),
            "HUD position should be configurable");
    require(source_gui.hud_studio().set_opacity("hud.coordinates", 0.55f),
            "HUD opacity should be configurable");
    require(source_gui.hud_studio().set_locked("hud.coordinates", true),
            "HUD locking should be configurable");

    const auto temp = std::filesystem::temp_directory_path() /
        ("aqua-harness-tests-" + std::to_string(GetCurrentProcessId()) + "-" +
         std::to_string(GetTickCount64()));
    const aqua::harness::ConfigStore store(temp / "harness.cfg");
    const auto saved = store.save(source_modules, source_gui);
    require(saved.ok, "configuration should save atomically");

    aqua::modules::ModuleRegistry restored_modules;
    aqua::modules::HudModuleRegistry restored_hud;
    aqua::ui::ClickGui restored_gui;
    require(register_state(restored_modules, restored_gui, restored_hud),
            "restored harness modules should register");
    add_text_test_module(restored_modules);
    const auto loaded = store.load(restored_modules, restored_gui);
    require(loaded.ok && loaded.file_found, "saved configuration should load");
    const auto* fps = restored_modules.find_module("hud.fps");
    require(fps != nullptr && !fps->enabled && !fps->visible && fps->favorite &&
            fps->keybind.key_code == 0x46 && fps->keybind.control && fps->hold_keybind,
            "module state and keybind should survive a restart");
    const auto* precision = restored_modules.find_setting("hud.coordinates", "precision");
    require(precision != nullptr && std::get<double>(precision->value) == 2.0,
            "typed setting values should survive a restart");
    const auto* empty = restored_modules.find_setting("test.serialization", "empty");
    const auto* text = restored_modules.find_setting("test.serialization", "multiline");
    require(empty != nullptr && std::get<std::string>(empty->value).empty(),
            "empty text values should survive serialization");
    require(text != nullptr && std::get<std::string>(text->value) == multiline,
            "multiline text should survive serialization");
    require(std::abs(restored_gui.ui_scale() - 1.2f) < 0.001f &&
            std::abs(restored_gui.grain_opacity() - 0.047f) < 0.001f &&
            restored_gui.grain_texture() == aqua::ui::GrainTexture::standard &&
            !restored_gui.animations_enabled() && restored_gui.gui_toggle_key() == 0x70,
            "global UI settings should survive a restart");
    require(std::abs(restored_gui.hud_studio().grid_spacing_pixels() - 24.0f) < 0.001f,
            "HUD grid spacing should survive a restart");

    const auto element = std::find_if(restored_gui.hud_studio().elements().begin(),
        restored_gui.hud_studio().elements().end(),
        [](const aqua::ui::HudElement& value) { return value.id == "hud.coordinates"; });
    require(element != restored_gui.hud_studio().elements().end() &&
            element->anchor == aqua::ui::HudAnchor::bottom_right &&
            std::abs(element->scale - 1.25f) < 0.001f &&
            std::abs(element->opacity - 0.55f) < 0.001f && element->locked,
            "HUD anchor, scale, opacity and lock state should survive a restart");

    const auto prior_enabled = fps->enabled;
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

}

int main() {
    try {
        test_hud_module_data_labels();
        test_config_round_trip_and_transactionality();
        std::cout << "All standalone harness tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Harness test failure: " << error.what() << '\n';
        return 1;
    }
}
