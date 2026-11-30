#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>
#include <vector>

namespace aqua::telemetry {

inline std::optional<double> fps_from_present_events(const std::uint64_t present_count,
                                                      double elapsed_seconds) noexcept {
    if (elapsed_seconds <= 0.0 || !std::isfinite(elapsed_seconds)) return std::nullopt;
    const double fps = static_cast<double>(present_count) / elapsed_seconds;
    return std::isfinite(fps) ? std::optional<double>(fps) : std::nullopt;
}

inline std::optional<double> frametime_milliseconds(std::uint64_t previous_qpc,
                                                     std::uint64_t current_qpc,
                                                     std::uint64_t qpc_frequency) noexcept {
    if (qpc_frequency == 0 || current_qpc <= previous_qpc) return std::nullopt;
    const double milliseconds = static_cast<double>(current_qpc - previous_qpc) * 1000.0 /
                                static_cast<double>(qpc_frequency);
    return std::isfinite(milliseconds) ? std::optional<double>(milliseconds) : std::nullopt;
}

inline bool is_present_start_event(std::string_view event_name,
                                   std::string_view task_name,
                                   std::uint16_t event_id,
                                   std::uint8_t opcode) noexcept {
    const auto equal_ascii_case_insensitive = [](std::string_view left,
                                                  std::string_view right) {
        if (left.size() != right.size()) return false;
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto fold = [](char value) {
                return value >= 'A' && value <= 'Z'
                    ? static_cast<char>(value + ('a' - 'A')) : value;
            };
            if (fold(left[i]) != fold(right[i])) return false;
        }
        return true;
    };
    const auto contains_ascii_case_insensitive = [&](std::string_view value,
                                                       std::string_view needle) {
        if (needle.empty() || value.size() < needle.size()) return false;
        for (std::size_t offset = 0; offset <= value.size() - needle.size(); ++offset) {
            if (equal_ascii_case_insensitive(value.substr(offset, needle.size()), needle))
                return true;
        }
        return false;
    };
    const bool swap_chain_present_task =
        contains_ascii_case_insensitive(task_name, "idxgiswapchain_present") ||
        equal_ascii_case_insensitive(task_name, "present");
    return ((event_id == 80 || event_id == 107) && opcode == 1) ||
           contains_ascii_case_insensitive(event_name, "present_start") ||
           (swap_chain_present_task && opcode == 1);
}

template <class Values>
inline std::optional<double> percentile_low(const Values& values, double fraction) noexcept {
    if (values.empty() || fraction <= 0.0 || fraction > 1.0) return std::nullopt;
    std::vector<double> sorted;
    sorted.reserve(values.size());
    for (const double value : values) {
        if (std::isfinite(value) && value > 0.0) sorted.push_back(value);
    }
    if (sorted.empty()) return std::nullopt;
    std::sort(sorted.begin(), sorted.end());
    const std::size_t index = static_cast<std::size_t>(fraction * static_cast<double>(sorted.size()));
    return sorted[std::clamp(index, std::size_t{0}, sorted.size() - 1)];
}


} // namespace aqua::telemetry
