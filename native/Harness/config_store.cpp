#include "config_store.hpp"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>

namespace aqua::harness {
namespace {

constexpr std::string_view config_header = "AQUA_HARNESS_CONFIG";
constexpr unsigned config_version = 6;

bool valid_bool(int value) noexcept {
    return value == 0 || value == 1;
}

std::string encode_hex(std::string_view value) {
    constexpr char digits[] = "0123456789abcdef";
    if (value.empty()) return "-";
    std::string encoded;
    encoded.reserve(value.size() * 2);
    for (const unsigned char byte : value) {
        encoded.push_back(digits[byte >> 4]);
        encoded.push_back(digits[byte & 0x0F]);
    }
    return encoded;
}

std::optional<std::string> decode_hex(std::string_view value) {
    if (value == "-") return std::string{};
    if (value.size() % 2 != 0) return std::nullopt;
    const auto decode = [](char digit) -> int {
        if (digit >= '0' && digit <= '9') return digit - '0';
        if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
        if (digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
        return -1;
    };
    std::string decoded;
    decoded.reserve(value.size() / 2);
    for (std::size_t i = 0; i < value.size(); i += 2) {
        const int high = decode(value[i]);
        const int low = decode(value[i + 1]);
        if (high < 0 || low < 0) return std::nullopt;
        decoded.push_back(static_cast<char>((high << 4) | low));
    }
    return decoded;
}

bool parse_setting(std::istringstream& record, modules::SettingValue& value) {
    char kind{};
    if (!(record >> kind)) return false;
    switch (kind) {
    case 'B': {
        int enabled{};
        if (!(record >> enabled) || !valid_bool(enabled)) return false;
        value = enabled != 0;
        return true;
    }
    case 'N': {
        double number{};
        if (!(record >> number) || !std::isfinite(number)) return false;
        value = number;
        return true;
    }
    case 'S': {
        std::string encoded;
        if (!(record >> encoded)) return false;
        auto decoded = decode_hex(encoded);
        if (!decoded) return false;
        value = std::move(*decoded);
        return true;
    }
    case 'C': {
        unsigned red{}, green{}, blue{}, alpha{};
        if (!(record >> red >> green >> blue >> alpha) ||
            red > 255 || green > 255 || blue > 255 || alpha > 255) return false;
        value = modules::ColorValue{static_cast<std::uint8_t>(red), static_cast<std::uint8_t>(green),
                                    static_cast<std::uint8_t>(blue), static_cast<std::uint8_t>(alpha)};
        return true;
    }
    case 'K': {
        unsigned code{};
        int control{}, alt{}, shift{};
        if (!(record >> code >> control >> alt >> shift) || code > 0xFFFFU ||
            !valid_bool(control) || !valid_bool(alt) || !valid_bool(shift)) return false;
        value = modules::KeybindValue{code, control != 0, alt != 0, shift != 0};
        return true;
    }
    default:
        return false;
    }
}

void write_setting(std::ostream& output, std::string_view module_id,
                   const modules::SettingDescriptor& setting) {
    output << "SETTING " << std::quoted(std::string(module_id)) << ' '
           << std::quoted(setting.id) << ' ';
    std::visit([&output](const auto& value) {
        using Value = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Value, bool>) {
            output << "B " << (value ? 1 : 0);
        } else if constexpr (std::is_same_v<Value, double>) {
            output << "N " << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
        } else if constexpr (std::is_same_v<Value, std::string>) {
            output << "S " << encode_hex(value);
        } else if constexpr (std::is_same_v<Value, modules::ColorValue>) {
            output << "C " << static_cast<unsigned>(value.red) << ' '
                   << static_cast<unsigned>(value.green) << ' '
                   << static_cast<unsigned>(value.blue) << ' '
                   << static_cast<unsigned>(value.alpha);
        } else if constexpr (std::is_same_v<Value, modules::KeybindValue>) {
            output << "K " << value.key_code << ' ' << (value.control ? 1 : 0) << ' '
                   << (value.alt ? 1 : 0) << ' ' << (value.shift ? 1 : 0);
        }
    }, setting.value);
    output << '\n';
}

std::string system_error_message(std::string_view action, DWORD error) {
    return std::string(action) + " failed (Windows error " + std::to_string(error) + ").";
}

} // namespace

ConfigStore::ConfigStore(std::filesystem::path path) : path_(std::move(path)) {}

ConfigResult ConfigStore::save(const modules::ModuleRegistry& modules, const ui::ClickGui& gui) const {
    const auto& hud = gui.hud_studio();
    std::error_code file_error;
    std::filesystem::create_directories(path_.parent_path(), file_error);
    if (file_error) return {false, true, "Unable to create the configuration directory: " + file_error.message()};

    auto temporary = path_;
    temporary += L".writing";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output) return {false, true, "Unable to create the temporary configuration file."};

    output << config_header << ' ' << config_version << '\n';
    output << "GLOBAL " << std::setprecision(std::numeric_limits<float>::max_digits10)
           << gui.ui_scale() << ' ' << gui.grain_opacity() << ' '
           << (gui.grain_texture() == ui::GrainTexture::soft ? 1 : 0) << ' '
           << (gui.animations_enabled() ? 1 : 0) << ' ' << gui.gui_toggle_key() << ' '
           << (modules.favorites_first() ? 1 : 0) << ' '
           << hud.grid_spacing_pixels() << ' ' << gui.frame_limit() << ' '
           << (gui.vsync_enabled() ? 1 : 0);
    const auto& theme = gui.theme();
    const auto write_color = [&output](ui::Color color) {
        output << ' ' << static_cast<unsigned>(color.red)
               << ' ' << static_cast<unsigned>(color.green)
               << ' ' << static_cast<unsigned>(color.blue)
               << ' ' << static_cast<unsigned>(color.alpha);
    };
    output << ' ' << theme.background_opacity << ' ' << theme.corner_radius
           << ' ' << theme.border_thickness << ' ' << (theme.border_enabled ? 1 : 0);
    write_color(theme.background);
    write_color(theme.accent);
    write_color(theme.text);
    output << ' ' << gui.emote_wheel_key() << ' '
           << (gui.emote_wheel_hold_to_open() ? 1 : 0);
    output << '\n';
    for (const auto& module : modules.modules()) {
        output << "MODULE " << std::quoted(module.id) << ' '
               << (module.enabled ? 1 : 0) << ' ' << (module.visible ? 1 : 0) << ' '
               << (module.favorite ? 1 : 0) << ' ' << module.order << ' '
               << module.keybind.key_code << ' ' << (module.keybind.control ? 1 : 0) << ' '
               << (module.keybind.alt ? 1 : 0) << ' ' << (module.keybind.shift ? 1 : 0) << ' '
               << (module.hold_keybind ? 1 : 0) << '\n';
        for (const auto& setting : module.settings) write_setting(output, module.id, setting);
    }
    for (const auto& element : hud.elements()) {
        output << "HUD " << std::quoted(element.id) << ' '
               << element.x << ' ' << element.y << ' ' << element.scale << ' ' << element.opacity << ' '
               << (element.visible ? 1 : 0) << ' ' << (element.enabled ? 1 : 0) << ' '
               << (element.locked ? 1 : 0) << ' ' << static_cast<unsigned>(element.anchor) << '\n';
    }
    // Kept for profile compatibility; the removed joke setting is always off.
    output << "RICKROLL 0\n";
    output << "END\n";
    output.flush();
    if (!output) {
        output.close();
        std::filesystem::remove(temporary, file_error);
        return {false, true, "Writing the configuration file failed."};
    }
    output.close();
    if (!MoveFileExW(temporary.c_str(), path_.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const auto error = GetLastError();
        std::filesystem::remove(temporary, file_error);
        return {false, true, system_error_message("Atomic configuration replacement", error)};
    }
    return {true, true, "Configuration saved."};
}

ConfigResult ConfigStore::load(modules::ModuleRegistry& modules, ui::ClickGui& gui) const {
    std::ifstream input(path_, std::ios::binary);
    if (!input) {
        return {false, false, "No saved configuration was found; defaults remain active."};
    }

    auto staged_modules = modules;
    auto staged_gui = gui;
    auto& staged_hud = staged_gui.hud_studio();
    std::string line;
    if (!std::getline(input, line)) return {false, true, "The configuration file is empty."};
    std::istringstream header(line);
    std::string magic;
    unsigned version{};
    if (!(header >> magic >> version) || magic != config_header || version == 0 || version > config_version)
        return {false, true, "The configuration header or version is unsupported."};

    bool saw_end = false;
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        std::istringstream record(line);
        std::string kind;
        if (!(record >> kind)) continue;
        if (kind == "END") {
            saw_end = true;
            break;
        }
        if (kind == "GLOBAL") {
            float scale{}, grain_opacity{}, grid_spacing{};
            int grain_texture{}, animations{}, favorites_first{}, vsync{1};
            float background_opacity{ui::Theme{}.background_opacity};
            float corner_radius{ui::Theme{}.corner_radius};
            float border_thickness{ui::Theme{}.border_thickness};
            int border_enabled{ui::Theme{}.border_enabled ? 1 : 0};
            int emote_hold_to_open{1};
            std::array<unsigned, 12> theme_colors{
                ui::Theme{}.background.red, ui::Theme{}.background.green,
                ui::Theme{}.background.blue, ui::Theme{}.background.alpha,
                ui::Theme{}.accent.red, ui::Theme{}.accent.green,
                ui::Theme{}.accent.blue, ui::Theme{}.accent.alpha,
                ui::Theme{}.text.red, ui::Theme{}.text.green,
                ui::Theme{}.text.blue, ui::Theme{}.text.alpha
            };
            unsigned gui_key{};
            unsigned emote_key{'U'};
            std::uint32_t frame_limit{};
            if (!(record >> scale >> grain_opacity >> grain_texture >> animations >> gui_key >>
                  favorites_first >> grid_spacing) ||
                !std::isfinite(scale) || scale < 0.65f || scale > 1.35f ||
                !std::isfinite(grain_opacity) || grain_opacity < 0.0f || grain_opacity > 0.1f ||
                (grain_texture != 0 && grain_texture != 1) || !valid_bool(animations) ||
                gui_key > 0xFFFFU || !valid_bool(favorites_first) ||
                !std::isfinite(grid_spacing) || grid_spacing < 0.0f || grid_spacing > 128.0f) {
                return {false, true, "A global configuration record is invalid."};
            }
            if (version >= 2 &&
                (!(record >> frame_limit >> vsync) ||
                 (frame_limit != 0 && (frame_limit < 15 || frame_limit > 1000)) ||
                 !valid_bool(vsync))) {
                return {false, true, "Frame pacing configuration is invalid."};
            }
            if (version >= 3 &&
                (!(record >> background_opacity >> corner_radius >> border_thickness >> border_enabled >>
                  theme_colors[0] >> theme_colors[1] >> theme_colors[2] >> theme_colors[3] >>
                  theme_colors[4] >> theme_colors[5] >> theme_colors[6] >> theme_colors[7] >>
                  theme_colors[8] >> theme_colors[9] >> theme_colors[10] >> theme_colors[11]) ||
                 !std::isfinite(background_opacity) || background_opacity < 0.55f || background_opacity > 1.0f ||
                 !std::isfinite(corner_radius) || corner_radius < 4.0f || corner_radius > 24.0f ||
                 !std::isfinite(border_thickness) || border_thickness < 0.5f || border_thickness > 2.5f ||
                 !valid_bool(border_enabled) ||
                 std::any_of(theme_colors.begin(), theme_colors.end(),
                     [](unsigned channel) { return channel > 255U; }))) {
                return {false, true, "Appearance configuration is invalid."};
            }
            if (version >= 5 &&
                (!(record >> emote_key >> emote_hold_to_open) ||
                 emote_key == 0 || emote_key > 0xFFFFU ||
                 !valid_bool(emote_hold_to_open))) {
                return {false, true, "Emote wheel key configuration is invalid."};
            }
            if (version < 4) {
                if (std::abs(grain_opacity - 0.025f) < 0.0001f) grain_opacity = 0.0f;
                if (version >= 3) {
                    const bool old_default_background =
                        theme_colors[0] == 18 && theme_colors[1] == 19 &&
                        theme_colors[2] == 24 && theme_colors[3] == 238 &&
                        std::abs(background_opacity - 0.94f) < 0.001f;
                    if (old_default_background) {
                        theme_colors[0] = 0;
                        theme_colors[1] = 0;
                        theme_colors[2] = 0;
                        theme_colors[3] = 255;
                        background_opacity = 1.0f;
                    }
                    if (theme_colors[4] == 43 && theme_colors[5] == 118 &&
                        theme_colors[6] == 251 && theme_colors[7] == 255) {
                        theme_colors[4] = 104;
                        theme_colors[5] = 162;
                        theme_colors[6] = 176;
                    }
                    if (std::abs(corner_radius - 12.0f) < 0.001f) corner_radius = 8.0f;
                }
            }
            staged_gui.set_ui_scale(scale);
            staged_gui.set_grain_opacity(grain_opacity);
            staged_gui.set_grain_texture(grain_texture == 1 ? ui::GrainTexture::soft
                                                            : ui::GrainTexture::standard);
            staged_gui.set_animations_enabled(animations != 0);
            staged_gui.set_gui_toggle_key(gui_key);
            staged_gui.set_emote_wheel_key(emote_key);
            staged_gui.set_emote_wheel_hold_to_open(emote_hold_to_open != 0);
            staged_gui.set_frame_limit(frame_limit);
            staged_gui.set_vsync_enabled(vsync != 0);
            if (version >= 3) {
                auto theme = staged_gui.theme();
                theme.background_opacity = background_opacity;
                theme.corner_radius = corner_radius;
                theme.border_thickness = border_thickness;
                theme.border_enabled = border_enabled != 0;
                theme.background = {static_cast<std::uint8_t>(theme_colors[0]),
                                    static_cast<std::uint8_t>(theme_colors[1]),
                                    static_cast<std::uint8_t>(theme_colors[2]),
                                    static_cast<std::uint8_t>(theme_colors[3])};
                theme.accent = {static_cast<std::uint8_t>(theme_colors[4]),
                                static_cast<std::uint8_t>(theme_colors[5]),
                                static_cast<std::uint8_t>(theme_colors[6]),
                                static_cast<std::uint8_t>(theme_colors[7])};
                theme.text = {static_cast<std::uint8_t>(theme_colors[8]),
                              static_cast<std::uint8_t>(theme_colors[9]),
                              static_cast<std::uint8_t>(theme_colors[10]),
                              static_cast<std::uint8_t>(theme_colors[11])};
                staged_gui.set_theme(theme);
            }
            staged_modules.set_favorites_first(favorites_first != 0);
            staged_hud.set_grid_spacing_pixels(grid_spacing);
        } else if (kind == "MODULE") {
            std::string id;
            int enabled{}, visible{}, favorite{}, control{}, alt{}, shift{}, hold{};
            unsigned order{}, key_code{};
            if (!(record >> std::quoted(id) >> enabled >> visible >> favorite >> order >>
                  key_code >> control >> alt >> shift >> hold) ||
                !valid_bool(enabled) || !valid_bool(visible) || !valid_bool(favorite) ||
                !valid_bool(control) || !valid_bool(alt) || !valid_bool(shift) ||
                !valid_bool(hold) || key_code > 0xFFFFU) {
                return {false, true, "A module configuration record is invalid."};
            }
            const auto* module = staged_modules.find_module(id);
            if (module == nullptr) continue;
            if (enabled != 0 && module->availability != modules::ModuleAvailability::available) {
                return {false, true, "The configuration enables a module without an active runtime implementation: " +
                                     id};
            }
            staged_modules.set_enabled(id, enabled != 0);
            staged_modules.set_visible(id, visible != 0);
            staged_modules.set_favorite(id, favorite != 0);
            staged_modules.set_order(id, order);
            staged_modules.set_keybind(id, {key_code, control != 0, alt != 0, shift != 0});
            staged_modules.set_hold_keybind(id, hold != 0);
        } else if (kind == "SETTING") {
            std::string module_id;
            std::string setting_id;
            modules::SettingValue value;
            if (!(record >> std::quoted(module_id) >> std::quoted(setting_id)) ||
                !parse_setting(record, value)) {
                return {false, true, "A typed setting record is invalid."};
            }
            if (staged_modules.find_setting(module_id, setting_id) == nullptr) continue;
            const auto result = staged_modules.set_value(module_id, setting_id, std::move(value));
            if (result != modules::RegistryError::none) {
                return {false, true, "A saved setting failed validation: " +
                                     std::string(modules::error_message(result))};
            }
        } else if (kind == "HUD") {
            std::string id;
            float x{}, y{}, scale{}, opacity{};
            int visible{}, enabled{}, locked{};
            unsigned anchor{};
            if (!(record >> std::quoted(id) >> x >> y >> scale >> opacity >>
                  visible >> enabled >> locked >> anchor) ||
                !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(scale) ||
                !std::isfinite(opacity) || !valid_bool(visible) || !valid_bool(enabled) ||
                !valid_bool(locked) || anchor > static_cast<unsigned>(ui::HudAnchor::bottom_right)) {
                return {false, true, "A HUD layout record is invalid."};
            }
            const auto found = std::find_if(staged_hud.elements().begin(), staged_hud.elements().end(),
                [&id](const ui::HudElement& element) { return element.id == id; });
            if (found == staged_hud.elements().end()) continue;
            if (!staged_hud.set_scale(id, scale) ||
                !staged_hud.set_anchor(id, static_cast<ui::HudAnchor>(anchor)) ||
                !staged_hud.set_position(id, x, y) ||
                !staged_hud.set_opacity(id, opacity) ||
                !staged_hud.set_visible(id, visible != 0) ||
                !staged_hud.set_enabled(id, enabled != 0) ||
                !staged_hud.set_locked(id, locked != 0)) {
                return {false, true, "A HUD layout value failed validation."};
            }
        } else if (kind == "RICKROLL") {
            // The record remains part of the file format, but no longer restores state.
            int legacy_value{};
            if (!(record >> legacy_value) || !valid_bool(legacy_value)) {
                return {false, true, "A legacy RICKROLL record is invalid."};
            }
        }
    }
    if (!saw_end || input.bad()) return {false, true, "The configuration file is truncated or unreadable."};

    modules = std::move(staged_modules);
    gui = std::move(staged_gui);
    return {true, true, "Configuration loaded."};
}

} // namespace aqua::harness
