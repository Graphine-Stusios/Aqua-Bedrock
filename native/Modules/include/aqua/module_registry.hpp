#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace aqua::modules {

struct ColorValue {
    std::uint8_t red{};
    std::uint8_t green{};
    std::uint8_t blue{};
    std::uint8_t alpha{255};

    friend bool operator==(const ColorValue&, const ColorValue&) = default;
};

struct KeybindValue {
    std::uint32_t key_code{};
    bool control{};
    bool alt{};
    bool shift{};

    friend bool operator==(const KeybindValue&, const KeybindValue&) = default;
};

using SettingValue = std::variant<bool, double, std::string, ColorValue, KeybindValue>;

enum class SettingKind {
    toggle,
    slider,
    dropdown,
    keybind,
    color,
    text
};

enum class ModuleAvailability {
    available,
    preview_only,
    not_implemented
};

struct SliderRange {
    double minimum{};
    double maximum{};
};

struct DropdownOptions {
    std::vector<std::string> values;
};

using SettingConstraints = std::variant<std::monostate, SliderRange, DropdownOptions>;

struct SettingDescriptor {
    std::string id;
    std::string label;
    std::string description;
    SettingKind kind{};
    SettingValue value{false};
    SettingValue default_value{false};
    SettingConstraints constraints;
    bool planned{};
};

struct ModuleDescriptor {
    std::string id;
    std::string name;
    std::string description;
    std::string category;
    bool enabled{};
    std::vector<SettingDescriptor> settings;
    bool visible{true};
    bool favorite{};
    std::uint32_t order{};
    KeybindValue keybind{};
    bool hold_keybind{};
    ModuleAvailability availability{ModuleAvailability::available};
};

enum class RegistryError {
    none,
    empty_id,
    duplicate_id,
    invalid_module,
    invalid_setting,
    wrong_value_type,
    invalid_constraints,
    value_out_of_range,
    option_not_found,
    not_found,
    planned_setting,
    module_unavailable
};

constexpr std::string_view error_message(RegistryError error) noexcept {
    switch (error) {
    case RegistryError::none: return "No error.";
    case RegistryError::empty_id: return "An identifier is required.";
    case RegistryError::duplicate_id: return "The identifier is already registered.";
    case RegistryError::invalid_module: return "The module descriptor is invalid.";
    case RegistryError::invalid_setting: return "The setting descriptor is invalid.";
    case RegistryError::wrong_value_type: return "The value type does not match the setting.";
    case RegistryError::invalid_constraints: return "The setting constraints are invalid.";
    case RegistryError::value_out_of_range: return "The value is outside the permitted range.";
    case RegistryError::option_not_found: return "The selected value is not an available option.";
    case RegistryError::not_found: return "The module or setting was not found.";
    case RegistryError::planned_setting: return "Planned settings cannot be changed.";
    case RegistryError::module_unavailable: return "This module has no active runtime implementation.";
    }
    return "Unknown registry error.";
}

class ModuleRegistry {
public:
    RegistryError register_module(ModuleDescriptor module) {
        if (module.id.empty()) return RegistryError::empty_id;
        if (find_module(module.id) != nullptr) return RegistryError::duplicate_id;
        if (module.name.empty() || module.category.empty()) return RegistryError::invalid_module;

        for (std::size_t i = 0; i < module.settings.size(); ++i) {
            const auto& setting = module.settings[i];
            if (setting.id.empty()) return RegistryError::empty_id;
            if (setting.label.empty() || !valid_setting(setting)) return RegistryError::invalid_setting;
            for (std::size_t j = 0; j < i; ++j) {
                if (module.settings[j].id == setting.id) return RegistryError::duplicate_id;
            }
        }

        if (!modules_.empty() && module.order == 0) {
            module.order = static_cast<std::uint32_t>(modules_.size());
        }
        modules_.push_back(std::move(module));
        sort_modules();
        return RegistryError::none;
    }

    RegistryError set_enabled(std::string_view module_id, bool enabled) noexcept {
        auto* module = find_module_mutable(module_id);
        if (module == nullptr) return RegistryError::not_found;
        if (enabled && module->availability != ModuleAvailability::available)
            return RegistryError::module_unavailable;
        module->enabled = enabled;
        return RegistryError::none;
    }

    RegistryError set_visible(std::string_view module_id, bool visible) noexcept {
        auto* module = find_module_mutable(module_id);
        if (module == nullptr) return RegistryError::not_found;
        module->visible = visible;
        return RegistryError::none;
    }

    RegistryError set_favorite(std::string_view module_id, bool favorite) {
        auto* module = find_module_mutable(module_id);
        if (module == nullptr) return RegistryError::not_found;
        module->favorite = favorite;
        sort_modules();
        return RegistryError::none;
    }

    RegistryError set_keybind(std::string_view module_id, KeybindValue keybind) noexcept {
        auto* module = find_module_mutable(module_id);
        if (module == nullptr) return RegistryError::not_found;
        if (keybind.key_code > 0xFFFFU) return RegistryError::invalid_constraints;
        module->keybind = keybind;
        return RegistryError::none;
    }

    RegistryError set_hold_keybind(std::string_view module_id, bool hold) noexcept {
        auto* module = find_module_mutable(module_id);
        if (module == nullptr) return RegistryError::not_found;
        module->hold_keybind = hold;
        return RegistryError::none;
    }

    RegistryError set_order(std::string_view module_id, std::uint32_t order) {
        auto* module = find_module_mutable(module_id);
        if (module == nullptr) return RegistryError::not_found;
        module->order = order;
        sort_modules();
        return RegistryError::none;
    }

    RegistryError move_module(std::string_view module_id, int direction) {
        if (direction == 0) return RegistryError::none;
        const auto found = std::find_if(modules_.begin(), modules_.end(),
            [module_id](const ModuleDescriptor& module) { return module.id == module_id; });
        if (found == modules_.end()) return RegistryError::not_found;
        const auto index = static_cast<std::ptrdiff_t>(found - modules_.begin());
        const auto step = direction < 0 ? -1 : 1;
        auto neighbor = index + step;
        while (neighbor >= 0 && neighbor < static_cast<std::ptrdiff_t>(modules_.size()) &&
               favorites_first_ && modules_[static_cast<std::size_t>(neighbor)].favorite != found->favorite) {
            neighbor += step;
        }
        if (neighbor < 0 || neighbor >= static_cast<std::ptrdiff_t>(modules_.size()))
            return RegistryError::none;
        std::swap(modules_[static_cast<std::size_t>(index)].order,
                  modules_[static_cast<std::size_t>(neighbor)].order);
        sort_modules();
        return RegistryError::none;
    }

    void set_favorites_first(bool enabled) {
        favorites_first_ = enabled;
        sort_modules();
    }

    bool favorites_first() const noexcept { return favorites_first_; }

    RegistryError set_value(std::string_view module_id, std::string_view setting_id, SettingValue value) {
        auto* setting = find_setting_mutable(module_id, setting_id);
        if (setting == nullptr) return RegistryError::not_found;
        if (setting->planned) return RegistryError::planned_setting;
        const auto error = validate_value(*setting, value);
        if (error != RegistryError::none) return error;
        setting->value = std::move(value);
        return RegistryError::none;
    }

    RegistryError reset_setting(std::string_view module_id, std::string_view setting_id) {
        auto* setting = find_setting_mutable(module_id, setting_id);
        if (setting == nullptr) return RegistryError::not_found;
        if (setting->planned) return RegistryError::planned_setting;
        setting->value = setting->default_value;
        return RegistryError::none;
    }

    std::span<const ModuleDescriptor> modules() const noexcept { return modules_; }

    const ModuleDescriptor* find_module(std::string_view id) const noexcept {
        for (const auto& module : modules_) {
            if (module.id == id) return &module;
        }
        return nullptr;
    }

    void sort_modules() {
        std::stable_sort(modules_.begin(), modules_.end(), [this](const auto& left, const auto& right) {
            if (favorites_first_ && left.favorite != right.favorite) return left.favorite;
            return left.order < right.order;
        });
    }

    const SettingDescriptor* find_setting(std::string_view module_id, std::string_view setting_id) const noexcept {
        const auto* module = find_module(module_id);
        if (module == nullptr) return nullptr;
        for (const auto& setting : module->settings) {
            if (setting.id == setting_id) return &setting;
        }
        return nullptr;
    }

private:
    ModuleDescriptor* find_module_mutable(std::string_view id) noexcept {
        for (auto& module : modules_) {
            if (module.id == id) return &module;
        }
        return nullptr;
    }

    SettingDescriptor* find_setting_mutable(std::string_view module_id, std::string_view setting_id) noexcept {
        auto* module = find_module_mutable(module_id);
        if (module == nullptr) return nullptr;
        for (auto& setting : module->settings) {
            if (setting.id == setting_id) return &setting;
        }
        return nullptr;
    }

    static bool value_matches_kind(SettingKind kind, const SettingValue& value) noexcept {
        switch (kind) {
        case SettingKind::toggle: return std::holds_alternative<bool>(value);
        case SettingKind::slider: return std::holds_alternative<double>(value);
        case SettingKind::dropdown: return std::holds_alternative<std::string>(value);
        case SettingKind::keybind: return std::holds_alternative<KeybindValue>(value);
        case SettingKind::color: return std::holds_alternative<ColorValue>(value);
        case SettingKind::text: return std::holds_alternative<std::string>(value);
        }
        return false;
    }

    static RegistryError validate_value(const SettingDescriptor& setting, const SettingValue& value) noexcept {
        if (!value_matches_kind(setting.kind, value)) return RegistryError::wrong_value_type;
        if (setting.kind == SettingKind::slider) {
            const auto* range = std::get_if<SliderRange>(&setting.constraints);
            if (range == nullptr || !std::isfinite(std::get<double>(value))) return RegistryError::invalid_constraints;
            const double number = std::get<double>(value);
            if (number < range->minimum || number > range->maximum) return RegistryError::value_out_of_range;
        } else if (setting.kind == SettingKind::dropdown) {
            const auto* options = std::get_if<DropdownOptions>(&setting.constraints);
            if (options == nullptr) return RegistryError::invalid_constraints;
            const auto& choice = std::get<std::string>(value);
            if (std::find(options->values.begin(), options->values.end(), choice) == options->values.end())
                return RegistryError::option_not_found;
        }
        return RegistryError::none;
    }

    static bool valid_setting(const SettingDescriptor& setting) noexcept {
        if (!value_matches_kind(setting.kind, setting.value) ||
            !value_matches_kind(setting.kind, setting.default_value)) return false;
        if (setting.kind == SettingKind::slider) {
            const auto* range = std::get_if<SliderRange>(&setting.constraints);
            if (range == nullptr || !std::isfinite(range->minimum) || !std::isfinite(range->maximum) ||
                range->minimum > range->maximum) return false;
            return validate_value(setting, setting.value) == RegistryError::none &&
                   validate_value(setting, setting.default_value) == RegistryError::none;
        }
        if (setting.kind == SettingKind::dropdown) {
            const auto* options = std::get_if<DropdownOptions>(&setting.constraints);
            if (options == nullptr || options->values.empty()) return false;
            for (std::size_t i = 0; i < options->values.size(); ++i) {
                if (options->values[i].empty()) return false;
                for (std::size_t j = 0; j < i; ++j) {
                    if (options->values[i] == options->values[j]) return false;
                }
            }
            return validate_value(setting, setting.value) == RegistryError::none &&
                   validate_value(setting, setting.default_value) == RegistryError::none;
        }
        return std::holds_alternative<std::monostate>(setting.constraints);
    }

    std::vector<ModuleDescriptor> modules_;
    bool favorites_first_{true};
};

} // namespace aqua::modules
