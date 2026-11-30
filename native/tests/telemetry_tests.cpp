#include "aqua/clickgui.hpp"
#include "aqua/hud_module_registry.hpp"
#include "aqua/module_registry.hpp"
#include "aqua/present_telemetry_ipc.hpp"
#include "aqua/telemetry_stats.hpp"
#include "harness_state.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void test_dxgkrnl_present_event_filter() {
    require(aqua::telemetry::is_present_start_event("Present_Start", "", 1, 0),
            "Present_Start events should be accepted");
    require(aqua::telemetry::is_present_start_event("", "Present", 107, 1),
            "DxgKrnl Present start events should be accepted");
    require(!aqua::telemetry::is_present_start_event("", "Present", 108, 2) &&
            !aqua::telemetry::is_present_start_event("Flip_Start", "", 12, 1),
            "non-start and unrelated events must not contribute frames");
}

void test_present_calculations() {
    const auto fps = aqua::telemetry::fps_from_present_events(60, 1.0);
    const auto frame_time = aqua::telemetry::frametime_milliseconds(
        1'000'000, 1'016'667, 1'000'000);
    require(fps && std::abs(*fps - 60.0) < 0.001,
            "FPS should use the count of filtered presents over elapsed time");
    require(frame_time && std::abs(*frame_time - 16.666667) < 0.001,
            "frame time should use QPC present-event timestamps");
}

void test_shared_memory_snapshot() {
    aqua::telemetry::PresentTelemetryIpc ipc{};
    aqua::telemetry::publish_present_telemetry(ipc, "FPS 60.0 FT 16.67");
    std::string message;
    LONG sequence = -1;
    require(aqua::telemetry::read_present_telemetry(ipc, message, &sequence) &&
            message == "FPS 60.0 FT 16.67" && sequence == 2,
            "helper IPC should publish a stable, versioned snapshot");
    aqua::telemetry::publish_present_telemetry(ipc, "STOP");
    require(aqua::telemetry::read_present_telemetry(ipc, message, &sequence) &&
            message == "STOP" && sequence == 4,
            "helper IPC should carry its shutdown control message");
}

void test_foreground_input_is_independent_of_process_status() {
    aqua::modules::ModuleRegistry modules;
    aqua::modules::HudModuleRegistry hud;
    aqua::ui::ClickGui gui;
    std::string error;
    require(aqua::harness::register_harness_modules(modules, hud, gui.hud_studio(), error),
            "HUD modules should register for foreground-input verification");
    require(modules.set_enabled("hud.cps", true) == aqua::modules::RegistryError::none,
            "CPS module should enable for the foreground-input check");

    aqua::modules::HarnessTelemetry telemetry;
    telemetry.companion_overlay = true;
    telemetry.minecraft_running = false;
    telemetry.minecraft_foreground = true;
    telemetry.keyboard_input_hook_available = true;
    telemetry.mouse_input_hook_available = true;
    telemetry.keys_down[0x57] = true;
    telemetry.left_cps = 2;
    hud.update(modules, telemetry);
    require(hud.display_text("hud.keystrokes").find("[W]") != std::string_view::npos &&
            hud.display_text("hud.cps") == "CPS L 2  R 0",
            "foreground input widgets must not depend on process-status telemetry");
}

} // namespace

int main() {
    try {
        test_dxgkrnl_present_event_filter();
        test_present_calculations();
        test_shared_memory_snapshot();
        test_foreground_input_is_independent_of_process_status();
    } catch (const std::exception& error) {
        std::cerr << "Aqua telemetry test failure: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
