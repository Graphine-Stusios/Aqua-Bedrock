#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace aqua::ui {

enum class ResourceId : std::uint8_t {
    aqua_logo,
    grain,
    grain_soft,
    nav_modules,
    nav_hud_editor,
    nav_settings,
    control_search,
    control_close,
    control_chevron_down,
    control_reset,
    control_keybind,
    control_palette,
    control_eye,
    count
};

enum class ResourceKind {
    raster_texture,
    svg_icon
};

enum class ResourceStatus {
    unknown,
    not_loaded,
    loaded,
    failed
};

enum class ImageFit {
    contain,
    tile
};

struct ResourceDescriptor {
    ResourceId id{};
    std::string_view relative_path;
    ResourceKind kind{};
    bool optional{true};
};

struct ResourceLoadResult {
    bool loaded{};
    std::string error;
};

struct ResourceLoadReport {
    std::size_t loaded{};
    std::size_t optional_failures{};
    std::size_t required_failures{};
};

class ResourceBackend {
public:
    virtual ~ResourceBackend() = default;
    virtual ResourceLoadResult load(std::string_view resource_root,
                                    const ResourceDescriptor& descriptor) = 0;
    virtual void unload(ResourceId id) noexcept = 0;
};

std::span<const ResourceDescriptor> aqua_ui_resources() noexcept;

class ResourceCatalog {
public:
    ResourceCatalog() noexcept;
    ResourceLoadReport load_all(ResourceBackend& backend, std::string_view resource_root);
    void unload_all(ResourceBackend& backend) noexcept;
    ResourceStatus status(ResourceId id) const noexcept;
    std::string_view error(ResourceId id) const noexcept;

private:
    static constexpr std::size_t resource_count = static_cast<std::size_t>(ResourceId::count);
    std::array<ResourceStatus, resource_count> statuses_{};
    std::array<std::string, resource_count> errors_{};
};

} // namespace aqua::ui
