#include "config_store.hpp"

#include <Windows.h>

#include <algorithm>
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
constexpr unsigned config_version = 1;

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
           << hud.grid_spacing_pixels() << '\n';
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
    if (!(header >> magic >> version) || magic != config_header || version != config_version)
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
            int grain_texture{}, animations{}, favorites_first{};
            unsigned gui_key{};
            if (!(record >> scale >> grain_opacity >> grain_texture >> animations >> gui_key >>
                  favorites_first >> grid_spacing) ||
                !std::isfinite(scale) || scale < 0.65f || scale > 1.35f ||
                !std::isfinite(grain_opacity) || grain_opacity < 0.0f || grain_opacity > 0.1f ||
                (grain_texture != 0 && grain_texture != 1) || !valid_bool(animations) ||
                gui_key > 0xFFFFU || !valid_bool(favorites_first) ||
                !std::isfinite(grid_spacing) || grid_spacing < 0.0f || grid_spacing > 128.0f) {
                return {false, true, "A global configuration record is invalid."};
            }
            staged_gui.set_ui_scale(scale);
            staged_gui.set_grain_opacity(grain_opacity);
            staged_gui.set_grain_texture(grain_texture == 1 ? ui::GrainTexture::soft
                                                            : ui::GrainTexture::standard);
            staged_gui.set_animations_enabled(animations != 0);
            staged_gui.set_gui_toggle_key(gui_key);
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
            if (staged_modules.find_module(id) == nullptr) continue;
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
        }
    }
    if (!saw_end || input.bad()) return {false, true, "The configuration file is truncated or unreadable."};

    modules = std::move(staged_modules);
    gui = std::move(staged_gui);
    return {true, true, "Configuration loaded."};
}

} // namespace aqua::harness
