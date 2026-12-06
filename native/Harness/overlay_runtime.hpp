#pragma once

#include <Windows.h>

#include <string>
#include <string_view>

namespace aqua::harness::overlay {

bool process_image_matches(DWORD process_id, std::wstring_view expected_path,
                           std::string& error);
bool process_gdk_package_matches(DWORD process_id, std::wstring_view expected_executable_path,
                                 std::wstring_view expected_package_family,
                                 std::wstring_view expected_package_name,
                                 std::wstring_view expected_package_version,
                                 std::string& error);
HWND find_visible_window(DWORD process_id) noexcept;
bool is_visible_top_level_window_for_process(HWND window, DWORD process_id) noexcept;
bool overlay_foreground_is_allowed(HWND foreground, HWND game_window,
                                   HWND overlay_window) noexcept;
// The overlay may draw only while Minecraft is visible AND either Minecraft/the overlay
// or one of Aqua's own windows (e.g. a file dialog) owns the foreground.
// Any other foreground application must hide it.
constexpr bool overlay_visibility_allowed(bool target_visible, bool target_focused,
                                          bool own_process_focused) noexcept {
    return target_visible && (target_focused || own_process_focused);
}
bool client_bounds(HWND window, RECT& bounds) noexcept;
bool same_path(std::wstring_view left, std::wstring_view right);

} // namespace aqua::harness::overlay
