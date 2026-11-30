#pragma once

#include "aqua/module_registry.hpp"

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aqua::modules {

enum class HudDataSource {
    fps,
    session_timer,
    keystrokes,
    cps,
    mouse_buttons,
    clock,
    battery_status,
    watermark,
    stopwatch,
    countdown,
    now_playing,
    notes,
    custom_label,
    key_history,
    crosshair,
    screenshot
};

struct HudModuleDescriptor {
    std::string id;
    std::string name;
    HudDataSource source{};
    bool simulated{};
};

struct HarnessTelemetry {
    double fps{std::numeric_limits<double>::quiet_NaN()};
    double frame_time_ms{std::numeric_limits<double>::quiet_NaN()};
    std::uint64_t session_seconds{};
    std::uint8_t local_hour{};
    std::uint8_t local_minute{};
    std::uint8_t local_second{};
    std::uint8_t battery_percent{255};
    std::uint32_t battery_seconds_remaining{std::numeric_limits<std::uint32_t>::max()};
    std::array<bool, 256> keys_down{};
    bool left_mouse_down{};
    bool right_mouse_down{};
    bool middle_mouse_down{};
    std::uint32_t left_cps{};
    std::uint32_t right_cps{};
    bool minecraft_running{};
    bool session_available{};
    bool battery_status_available{};
    bool battery_present{};
    bool battery_charging{};
    bool ac_power{};
    bool companion_overlay{};
    bool keyboard_input_hook_available{};
    bool mouse_input_hook_available{};
    bool minecraft_foreground{};

    // Stopwatch
    bool stopwatch_running{};
    std::uint64_t stopwatch_elapsed_ms{};

    // Countdown
    bool countdown_running{};
    std::int64_t countdown_remaining_ms{};

    // Now Playing
    std::string now_playing_title;
    std::string now_playing_artist;
    bool now_playing_available{};

    // Key press history
    struct KeyEvent { std::uint8_t key_code{}; std::uint64_t timestamp_ms{}; };
    std::vector<KeyEvent> key_history;
};

class HudModuleRegistry {
public:
    bool register_module(HudModuleDescriptor descriptor);
    void update(const ModuleRegistry& modules, const HarnessTelemetry& telemetry);
    std::span<const HudModuleDescriptor> modules() const noexcept { return descriptors_; }
    std::string_view display_text(std::string_view id) const noexcept;
    bool simulated(std::string_view id) const noexcept;

private:
    std::size_t index_of(std::string_view id) const noexcept;

    std::vector<HudModuleDescriptor> descriptors_;
    std::vector<std::string> display_text_;
};

} // namespace aqua::modules
