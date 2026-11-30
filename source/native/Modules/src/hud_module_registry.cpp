#include "aqua/hud_module_registry.hpp"

#include <algorithm>
#include <array>
#include <charconv>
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

double number_setting(const ModuleRegistry& modules, std::string_view module_id,
                      std::string_view setting_id, double fallback) noexcept {
    const auto* descriptor = setting(modules, module_id, setting_id);
    if (descriptor == nullptr) return fallback;
    const auto* value = std::get_if<double>(&descriptor->value);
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
        append_number(result, telemetry.fps);
        if (bool_setting(modules, descriptor.id, "show-frame-time", false)) {
            result.append("  ");
            append_number(result, telemetry.frame_time_ms, 1);
            result.append(" ms");
        }
        return;
    }
    case HudDataSource::coordinates: {
        const auto precision = static_cast<int>(number_setting(modules, descriptor.id, "precision", 1.0));
        bool first = true;
        const auto axis = [&](std::string_view id, char label, double value) {
            if (!bool_setting(modules, descriptor.id, id, true)) return;
            if (!first) result.push_back(' ');
            result.push_back(label);
            result.push_back(' ');
            append_number(result, value, std::clamp(precision, 0, 3));
            first = false;
        };
        axis("show-x", 'X', 124.5);
        axis("show-y", 'Y', 72.0);
        axis("show-z", 'Z', -38.2);
        return;
    }
    case HudDataSource::direction: {
        const auto* format_setting = setting(modules, descriptor.id, "format");
        const auto* format = format_setting == nullptr
            ? nullptr : std::get_if<std::string>(&format_setting->value);
        result.append(format != nullptr && *format == "Cardinal" ? "North-West" : "NW 315 deg");
        return;
    }
    case HudDataSource::session_timer: {
        std::string result;
        const auto* prefix_setting = setting(modules, descriptor.id, "prefix");
        const auto* prefix = prefix_setting == nullptr
            ? nullptr : std::get_if<std::string>(&prefix_setting->value);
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
    case HudDataSource::ping:
        result.append("Ping 42 ms");
        return;
    case HudDataSource::armor_status:
        result.append(bool_setting(modules, descriptor.id, "show-health", true)
            ? "Armor 20/20  Health 20/20" : "Armor 20/20");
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
