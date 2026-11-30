#pragma once

#include "aqua/module_registry.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace aqua::modules {

enum class HudDataSource {
    fps,
    coordinates,
    direction,
    session_timer,
    keystrokes,
    cps,
    ping,
    armor_status
};

struct HudModuleDescriptor {
    std::string id;
    std::string name;
    HudDataSource source{};
    bool simulated{};
};

struct HarnessTelemetry {
    double fps{};
    double frame_time_ms{};
    std::uint64_t session_seconds{};
    std::array<bool, 256> keys_down{};
    bool left_mouse_down{};
    bool right_mouse_down{};
    std::uint32_t left_cps{};
    std::uint32_t right_cps{};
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
