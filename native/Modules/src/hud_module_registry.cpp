#include "aqua/hud_module_registry.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <string>
#include <utility>

namespace aqua::modules {
namespace {

const SettingDescriptor* setting(const ModuleRegistry& modules, std::string_view module_id,
                                 std::string_view setting_id) noexcept {
    return modules.find_setting(module_id, setting_id);
}

bool bool_setting(const ModuleRegistry& modules, std::string_view module_id,
                  std::string_view setting_id, bool fallback) noexcept {
    const auto* descriptor = setting(modules, module_id, setting_id);
    if (descriptor == nullptr) return fallback;
    const auto* value = std::get_if<bool>(&descriptor->value);
    return value == nullptr ? fallback : *value;
}

void append_number(std::string& output, double value, int precision = 0) {
    std::array<char, 48> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value,
                                      std::chars_format::fixed, precision);
    if (result.ec != std::errc{}) {
        output.push_back('0');
        return;
    }
    output.append(buffer.data(), result.ptr);
}

void append_uint(std::string& output, std::uint64_t value) {
    std::array<char, 24> buffer{};
    const auto result = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    if (result.ec == std::errc{}) output.append(buffer.data(), result.ptr);
}

void append_mib(std::string& output, std::uint64_t bytes) {
    append_number(output, static_cast<double>(bytes) / (1024.0 * 1024.0), 1);
}

void append_two_digits(std::string& output, std::uint64_t value) {
    output.push_back(static_cast<char>('0' + (value / 10) % 10));
    output.push_back(static_cast<char>('0' + value % 10));
}

void append_timer(std::string& result, std::uint64_t seconds, bool include_seconds,
                  std::string_view prefix) {
    const auto hours = seconds / 3600;
    const auto minutes = (seconds / 60) % 60;
    const auto remaining = seconds % 60;
    if (!prefix.empty()) {
        result.append(prefix);
        result.push_back(' ');
    }
    if (hours > 0) {
        append_uint(result, hours);
        result.push_back(':');
    }
    append_two_digits(result, minutes);
    if (include_seconds) {
        result.push_back(':');
        append_two_digits(result, remaining);
    }
}

void append_keystrokes(std::string& result, const HarnessTelemetry& telemetry,
                       const ModuleRegistry& modules, std::string_view id) {
    if (telemetry.companion_overlay) {
        if (!telemetry.keyboard_input_hook_available) {
            result.clear();
            return;
        }
        if (!telemetry.minecraft_foreground) {
            result.clear();
            return;
        }
    }
    result.append("KEYS ");
    constexpr std::array<std::pair<std::uint8_t, char>, 4> movement{{
        {0x57, 'W'}, {0x41, 'A'}, {0x53, 'S'}, {0x44, 'D'}
    }};
    for (const auto& [key, label] : movement) {
        result.push_back('[');
        result.push_back(telemetry.keys_down[key] ? label : static_cast<char>(label + ('a' - 'A')));
        result.push_back(']');
        result.push_back(' ');
    }
    const auto append_optional = [&](std::string_view setting_id, std::uint8_t key, std::string_view label) {
        if (!bool_setting(modules, id, setting_id, true)) return;
        result.append(label);
        result.push_back(':');
        result.push_back(telemetry.keys_down[key] ? '1' : '0');
        result.push_back(' ');
    };
    append_optional("show-space", 0x20, "SPC");
    append_optional("show-shift", 0x10, "SHF");
    append_optional("show-control", 0x11, "CTL");
    result.append("LMB:");
    result.push_back(telemetry.left_mouse_down ? '1' : '0');
    result.append(" RMB:");
    result.push_back(telemetry.right_mouse_down ? '1' : '0');
}

void append_cps(std::string& result, const HarnessTelemetry& telemetry,
                const ModuleRegistry& modules, std::string_view id) {
    if (telemetry.companion_overlay) {
        if (!telemetry.mouse_input_hook_available) {
            result.clear();
            return;
        }
        if (!telemetry.minecraft_foreground) {
            result.clear();
            return;
        }
    }
    result.append("CPS ");
    const bool show_left = bool_setting(modules, id, "show-left", true);
    const bool show_right = bool_setting(modules, id, "show-right", true);
    if (show_left) {
        result.append("L ");
        append_uint(result, telemetry.left_cps);
    }
    if (show_left && show_right) result.append("  ");
    if (show_right) {
        result.append("R ");
        append_uint(result, telemetry.right_cps);
    }
}

void build_text(std::string& result, const HudModuleDescriptor& descriptor,
                const ModuleRegistry& modules, const HarnessTelemetry& telemetry) {
    switch (descriptor.source) {
    case HudDataSource::fps: {
        result.append("FPS ");
        if (std::isfinite(telemetry.fps) && telemetry.fps > 0.0) {
            append_number(result, telemetry.fps);
        } else {
            result.append("—");
        }
        if (bool_setting(modules, descriptor.id, "show-frame-time", false)) {
            result.append("  ");
            if (std::isfinite(telemetry.frame_time_ms) && telemetry.frame_time_ms > 0.0)
                append_number(result, telemetry.frame_time_ms, 1);
            else
                result.append("—");
            result.append(" ms");
        }
        return;
    }
    case HudDataSource::session_timer: {
        const auto* prefix_setting = setting(modules, descriptor.id, "prefix");
        const auto* prefix = prefix_setting == nullptr
            ? nullptr : std::get_if<std::string>(&prefix_setting->value);
        if (!telemetry.minecraft_running) {
            result.append(prefix == nullptr || prefix->empty()
                              ? std::string_view("SESSION")
                              : std::string_view(*prefix));
            result.append(" —");
            return;
        }
        if (!telemetry.session_available) {
            result.append(prefix == nullptr || prefix->empty()
                              ? std::string_view("SESSION")
                              : std::string_view(*prefix));
            result.append(" —");
            return;
        }
        append_timer(result, telemetry.session_seconds,
                     bool_setting(modules, descriptor.id, "show-seconds", true),
                     prefix == nullptr ? std::string_view("SESSION") : std::string_view(*prefix));
        return;
    }
    case HudDataSource::keystrokes:
        append_keystrokes(result, telemetry, modules, descriptor.id);
        return;
    case HudDataSource::cps:
        append_cps(result, telemetry, modules, descriptor.id);
        return;
    case HudDataSource::mouse_buttons: {
        if (telemetry.companion_overlay) {
            if (!telemetry.mouse_input_hook_available) {
                result.clear();
                return;
            }
            if (!telemetry.minecraft_foreground) {
                result.clear();
                return;
            }
        }
        result.append("MOUSE ");
        bool first = true;
        const auto append_button = [&](std::string_view label, bool down,
                                       std::string_view setting_id) {
            if (!bool_setting(modules, descriptor.id, setting_id, true)) return;
            if (!first) result.append("  ");
            first = false;
            result.append(label);
            result.push_back(':');
            result.push_back(down ? '1' : '0');
        };
        append_button("LMB", telemetry.left_mouse_down, "show-left");
        append_button("RMB", telemetry.right_mouse_down, "show-right");
        append_button("MMB", telemetry.middle_mouse_down, "show-middle");
        return;
    }
    case HudDataSource::clock: {
        const auto* format_setting = setting(modules, descriptor.id, "format");
        const auto* format = format_setting == nullptr
            ? nullptr : std::get_if<std::string>(&format_setting->value);
        const bool twelve_hour = format != nullptr && *format == "12-hour";
        auto hour = telemetry.local_hour;
        if (twelve_hour) {
            hour = static_cast<std::uint8_t>(hour % 12);
            if (hour == 0) hour = 12;
        }
        result.append("CLOCK ");
        append_two_digits(result, hour);
        result.push_back(':');
        append_two_digits(result, telemetry.local_minute);
        if (bool_setting(modules, descriptor.id, "show-seconds", true)) {
            result.push_back(':');
            append_two_digits(result, telemetry.local_second);
        }
        if (twelve_hour) {
            result.append(telemetry.local_hour < 12 ? " AM" : " PM");
        }
        return;
    }
    case HudDataSource::battery_status: {
        if (!telemetry.battery_status_available) {
            result.clear();
            return;
        }
        result.append("POWER ");
        if (telemetry.battery_present && telemetry.battery_percent <= 100) {
            append_uint(result, telemetry.battery_percent);
            result.push_back('%');
            result.append(telemetry.battery_charging ? " charging" : " battery");
        } else if (telemetry.ac_power) {
            result.append("AC - no battery");
        } else {
            result.append("n/a - battery status unavailable");
            return;
        }
        if (telemetry.battery_present &&
            bool_setting(modules, descriptor.id, "show-remaining", true)) {
            result.append("  ");
            if (telemetry.battery_seconds_remaining !=
                std::numeric_limits<std::uint32_t>::max()) {
                append_timer(result, telemetry.battery_seconds_remaining, true, {});
                result.append(" remaining");
            } else {
                result.append("remaining n/a");
            }
        }
        return;
    }
    case HudDataSource::watermark: {
        const auto* label_setting = setting(modules, descriptor.id, "label");
        const auto* label = label_setting == nullptr
            ? nullptr : std::get_if<std::string>(&label_setting->value);
        result.append(label == nullptr || label->empty() ? std::string_view("AQUA")
                                                         : std::string_view(*label));
        if (bool_setting(modules, descriptor.id, "show-edition", true)) {
            result.append("  BEDROCK");
        }
        return;
    }
    case HudDataSource::stopwatch: {
        const auto elapsed = telemetry.stopwatch_elapsed_ms;
        const auto seconds = elapsed / 1000ULL;
        const auto ms = elapsed % 1000ULL;
        const auto hours = seconds / 3600;
        const auto minutes = (seconds / 60) % 60;
        const auto remaining = seconds % 60;
        result.append("STOPWATCH ");
        if (hours > 0) {
            append_uint(result, hours);
            result.push_back(':');
        }
        append_two_digits(result, minutes);
        result.push_back(':');
        append_two_digits(result, remaining);
        if (bool_setting(modules, descriptor.id, "show-ms", true)) {
            result.push_back('.');
            result.push_back(static_cast<char>('0' + (ms / 100) % 10));
            result.push_back(static_cast<char>('0' + (ms / 10) % 10));
        }
        if (!telemetry.stopwatch_running) {
            result.append("  PAUSED");
        }
        return;
    }
    case HudDataSource::countdown: {
        const auto remaining_ms = telemetry.countdown_remaining_ms;
        if (remaining_ms <= 0 && !telemetry.countdown_running) {
            result.append("TIMER  00:00");
            return;
        }
        const auto abs_ms = static_cast<std::uint64_t>(remaining_ms > 0 ? remaining_ms : 0);
        const auto seconds = abs_ms / 1000ULL;
        const auto minutes = (seconds / 60) % 60;
        const auto remaining_sec = seconds % 60;
        const auto hours = seconds / 3600;
        result.append("TIMER ");
        if (hours > 0) {
            append_uint(result, hours);
            result.push_back(':');
        }
        append_two_digits(result, minutes);
        result.push_back(':');
        append_two_digits(result, remaining_sec);
        if (remaining_ms <= 0 && telemetry.countdown_running) {
            result.append("  DONE");
        }
        return;
    }
    case HudDataSource::now_playing: {
        if (!telemetry.now_playing_available || telemetry.now_playing_title.empty()) {
            result.append("NOW PLAYING  —");
            return;
        }
        result.append(telemetry.now_playing_title);
        if (bool_setting(modules, descriptor.id, "show-artist", true) &&
            !telemetry.now_playing_artist.empty()) {
            result.append("  —  ");
            result.append(telemetry.now_playing_artist);
        }
        return;
    }
    case HudDataSource::notes: {
        const auto* text_setting = setting(modules, descriptor.id, "text");
        const auto* text_value = text_setting == nullptr
            ? nullptr : std::get_if<std::string>(&text_setting->value);
        if (text_value == nullptr || text_value->empty()) {
            result.append("Notes: (empty)");
        } else {
            result.append(*text_value);
        }
        return;
    }
    case HudDataSource::custom_label: {
        const auto* text_setting = setting(modules, descriptor.id, "text");
        const auto* text_value = text_setting == nullptr
            ? nullptr : std::get_if<std::string>(&text_setting->value);
        result.append(text_value == nullptr || text_value->empty()
                          ? std::string_view("Custom Label")
                          : std::string_view(*text_value));
        return;
    }
    case HudDataSource::key_history: {
        if (telemetry.key_history.empty()) {
            result.append("KEYS  —");
            return;
        }
        const auto* count_setting = setting(modules, descriptor.id, "history-count");
        int count = 10;
        if (count_setting != nullptr && std::holds_alternative<double>(count_setting->value)) {
            count = static_cast<int>(std::get<double>(count_setting->value));
        }
        result.append("KEYS ");
        const auto start = telemetry.key_history.size() > static_cast<std::size_t>(count)
            ? telemetry.key_history.size() - static_cast<std::size_t>(count) : 0;
        for (auto i = start; i < telemetry.key_history.size(); ++i) {
            if (i > start) result.push_back(' ');
            const auto key = telemetry.key_history[i].key_code;
            if (key >= 'A' && key <= 'Z') {
                result.push_back(static_cast<char>(key));
            } else if (key >= '0' && key <= '9') {
                result.push_back(static_cast<char>(key));
            } else if (key == 0x20) {
                result.append("SPC");
            } else if (key == 0x0D) {
                result.append("ENT");
            } else if (key == 0x08) {
                result.append("BS");
            } else if (key == 0x09) {
                result.append("TAB");
            } else if (key == 0x10) {
                result.append("SHF");
            } else if (key == 0x11) {
                result.append("CTL");
            } else if (key == 0x1B) {
                result.append("ESC");
            } else {
                result.push_back('[');
                append_uint(result, key);
                result.push_back(']');
            }
        }
        return;
    }
    case HudDataSource::crosshair:
        // Crosshair is rendered directly, no text
        return;
    case HudDataSource::screenshot:
        result.append("SCREENSHOT");
        return;
    }
}

} // namespace

bool HudModuleRegistry::register_module(HudModuleDescriptor descriptor) {
    if (descriptor.id.empty() || descriptor.name.empty()) return false;
    if (index_of(descriptor.id) != descriptors_.size()) return false;
    descriptors_.push_back(std::move(descriptor));
    display_text_.emplace_back();
    return true;
}

void HudModuleRegistry::update(const ModuleRegistry& modules, const HarnessTelemetry& telemetry) {
    for (std::size_t i = 0; i < descriptors_.size(); ++i) {
        auto& value = display_text_[i];
        value.clear();
        if (descriptors_[i].simulated) value.append("[SIM] ");
        build_text(value, descriptors_[i], modules, telemetry);
    }
}

std::string_view HudModuleRegistry::display_text(std::string_view id) const noexcept {
    const auto index = index_of(id);
    return index < display_text_.size() ? std::string_view(display_text_[index]) : std::string_view{};
}

bool HudModuleRegistry::simulated(std::string_view id) const noexcept {
    const auto index = index_of(id);
    return index < descriptors_.size() && descriptors_[index].simulated;
}

std::size_t HudModuleRegistry::index_of(std::string_view id) const noexcept {
    for (std::size_t i = 0; i < descriptors_.size(); ++i) {
        if (descriptors_[i].id == id) return i;
    }
    return descriptors_.size();
}

} // namespace aqua::modules
