#include "aqua/resource_catalog.hpp"

#include <array>
#include <utility>

namespace aqua::ui {
namespace {

constexpr std::array<ResourceDescriptor, static_cast<std::size_t>(ResourceId::count)> resources{{
    {ResourceId::aqua_logo, "branding/logo.png", ResourceKind::raster_texture, true},
    {ResourceId::grain, "textures/aqua-grain.png", ResourceKind::raster_texture, true},
    {ResourceId::grain_soft, "textures/aqua-grain-soft.png", ResourceKind::raster_texture, true},
    {ResourceId::nav_modules, "icons/nav-modules.svg", ResourceKind::svg_icon, true},
    {ResourceId::nav_hud_editor, "icons/nav-hud-editor.svg", ResourceKind::svg_icon, true},
    {ResourceId::nav_profiles, "icons/nav-profiles.svg", ResourceKind::svg_icon, true},
    {ResourceId::nav_settings, "icons/nav-settings.svg", ResourceKind::svg_icon, true},
    {ResourceId::control_search, "icons/control-search.svg", ResourceKind::svg_icon, true},
    {ResourceId::control_close, "icons/control-close.svg", ResourceKind::svg_icon, true},
    {ResourceId::control_chevron_down, "icons/control-chevron-down.svg", ResourceKind::svg_icon, true},
    {ResourceId::control_reset, "icons/control-reset.svg", ResourceKind::svg_icon, true},
    {ResourceId::control_keybind, "icons/control-keybind.svg", ResourceKind::svg_icon, true},
    {ResourceId::control_palette, "icons/control-palette.svg", ResourceKind::svg_icon, true},
    {ResourceId::control_eye, "icons/control-eye.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_category, "icons/module-category.svg", ResourceKind::svg_icon, true},
    {ResourceId::cat_utility, "icons/cat-utility.svg", ResourceKind::svg_icon, true},
    {ResourceId::cat_info, "icons/cat-info.svg", ResourceKind::svg_icon, true},
    {ResourceId::cat_input, "icons/cat-input.svg", ResourceKind::svg_icon, true},
    {ResourceId::cat_interface, "icons/cat-interface.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_fps, "icons/module-fps.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_timer, "icons/module-timer.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_keyboard, "icons/module-keyboard.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_mouse, "icons/module-mouse.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_clock, "icons/module-clock.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_aqua, "icons/module-aqua.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_cpu, "icons/module-cpu.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_memory, "icons/module-memory.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_power, "icons/module-power.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_mouse_buttons, "icons/module-mouse-buttons.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_stopwatch, "icons/module-stopwatch.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_hourglass, "icons/module-hourglass.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_music, "icons/module-music.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_notes, "icons/module-notes.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_tag, "icons/module-tag.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_history, "icons/module-history.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_crosshair, "icons/module-crosshair.svg", ResourceKind::svg_icon, true},
    {ResourceId::module_camera, "icons/module-camera.svg", ResourceKind::svg_icon, true}
}};

constexpr std::size_t index_of(ResourceId id) noexcept {
    return static_cast<std::size_t>(id);
}

}

ResourceCatalog::ResourceCatalog() noexcept {
    statuses_.fill(ResourceStatus::not_loaded);
}

std::span<const ResourceDescriptor> aqua_ui_resources() noexcept {
    return resources;
}

ResourceLoadReport ResourceCatalog::load_all(ResourceBackend& backend, std::string_view resource_root) {
    ResourceLoadReport report;
    for (const auto& descriptor : resources) {
        const auto result = backend.load(resource_root, descriptor);
        const auto index = index_of(descriptor.id);
        if (result.loaded) {
            statuses_[index] = ResourceStatus::loaded;
            errors_[index].clear();
            ++report.loaded;
        } else {
            statuses_[index] = ResourceStatus::failed;
            errors_[index] = result.error.empty() ? "Resource backend failed without an error message."
                                                  : result.error;
            if (descriptor.optional) ++report.optional_failures;
            else ++report.required_failures;
        }
    }
    return report;
}

void ResourceCatalog::unload_all(ResourceBackend& backend) noexcept {
    for (const auto& descriptor : resources) {
        const auto index = index_of(descriptor.id);
        if (statuses_[index] == ResourceStatus::loaded) backend.unload(descriptor.id);
        statuses_[index] = ResourceStatus::not_loaded;
        errors_[index].clear();
    }
}

ResourceStatus ResourceCatalog::status(ResourceId id) const noexcept {
    const auto index = index_of(id);
    if (index >= statuses_.size()) return ResourceStatus::unknown;
    return statuses_[index];
}

std::string_view ResourceCatalog::error(ResourceId id) const noexcept {
    const auto index = index_of(id);
    if (index >= errors_.size()) return "Unknown resource identifier.";
    return errors_[index];
}

} // namespace aqua::ui
