#include "overlay_runtime.hpp"

#include <appmodel.h>
#include <filesystem>
#include <array>
#include <limits>
#include <string>

namespace aqua::harness::overlay {
namespace {

struct WindowSearch {
    DWORD process_id{};
    HWND best{};
    long long best_area{};
};

BOOL CALLBACK enumerate_window(HWND window, LPARAM parameter) noexcept {
    auto* search = reinterpret_cast<WindowSearch*>(parameter);
    if (search == nullptr ||
        !is_visible_top_level_window_for_process(window, search->process_id)) {
        return TRUE;
    }

    RECT bounds{};
    if (!client_bounds(window, bounds)) return TRUE;
    const long long area = static_cast<long long>(bounds.right - bounds.left) *
                           static_cast<long long>(bounds.bottom - bounds.top);
    if (area > search->best_area) {
        search->best = window;
        search->best_area = area;
    }
    return TRUE;
}

template <typename Query>
bool query_package_string(HANDLE process, Query query, std::wstring& value,
                          std::string_view label, std::string& error) {
    UINT32 length = 0;
    LONG status = query(process, &length, nullptr);
    if (status != ERROR_INSUFFICIENT_BUFFER || length == 0) {
        error = "Windows could not query the Minecraft " + std::string(label) +
                " (error " + std::to_string(status) + ").";
        return false;
    }
    value.assign(length, L'\0');
    status = query(process, &length, value.data());
    if (status != ERROR_SUCCESS) {
        error = "Windows could not read the Minecraft " + std::string(label) +
                " (error " + std::to_string(status) + ").";
        return false;
    }
    if (!value.empty() && value.back() == L'\0') value.pop_back();
    return true;
}

bool same_text(std::wstring_view left, std::wstring_view right) noexcept {
    return !left.empty() && left.size() <= static_cast<std::size_t>(std::numeric_limits<int>::max()) &&
           left.size() == right.size() &&
           CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                               right.data(), static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

} // namespace

bool same_path(std::wstring_view left, std::wstring_view right) {
    if (left.empty() || right.empty()) return false;
    std::array<wchar_t, 32768> normalized_left{};
    std::array<wchar_t, 32768> normalized_right{};
    const std::wstring left_input(left);
    const std::wstring right_input(right);
    const DWORD left_length = GetFullPathNameW(
        left_input.c_str(), static_cast<DWORD>(normalized_left.size()), normalized_left.data(), nullptr);
    const DWORD right_length = GetFullPathNameW(
        right_input.c_str(), static_cast<DWORD>(normalized_right.size()), normalized_right.data(), nullptr);
    return left_length > 0 && left_length < normalized_left.size() &&
           right_length > 0 && right_length < normalized_right.size() &&
           CompareStringOrdinal(normalized_left.data(), static_cast<int>(left_length),
                               normalized_right.data(), static_cast<int>(right_length), TRUE) == CSTR_EQUAL;
}

bool process_image_matches(DWORD process_id, std::wstring_view expected_path,
                           std::string& error) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (process == nullptr) {
        error = "Unable to open the Minecraft process for identity verification (Windows error " +
                std::to_string(GetLastError()) + ").";
        return false;
    }

    std::array<wchar_t, 32768> image_path{};
    DWORD path_length = static_cast<DWORD>(image_path.size());
    const BOOL queried = QueryFullProcessImageNameW(process, 0, image_path.data(), &path_length);
    const DWORD query_error = queried ? ERROR_SUCCESS : GetLastError();
    CloseHandle(process);
    if (!queried) {
        error = "Unable to verify the Minecraft executable path (Windows error " +
                std::to_string(query_error) + ").";
        return false;
    }

    if (!same_path(std::wstring_view(image_path.data(), path_length), expected_path)) {
        error = "The running process executable does not match the validated GDK installation.";
        return false;
    }
    return true;
}

bool process_gdk_package_matches(DWORD process_id, std::wstring_view expected_executable_path,
                                 std::wstring_view expected_package_family,
                                 std::wstring_view expected_package_name,
                                 std::wstring_view expected_package_version,
                                 std::string& error) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
    if (process == nullptr) {
        error = "Unable to open the Minecraft process for GDK identity verification (Windows error " +
                std::to_string(GetLastError()) + ").";
        return false;
    }

    std::array<wchar_t, 32768> image_path{};
    DWORD image_length = static_cast<DWORD>(image_path.size());
    if (!QueryFullProcessImageNameW(process, 0, image_path.data(), &image_length)) {
        const auto query_error = GetLastError();
        CloseHandle(process);
        error = "Unable to inspect the running Minecraft executable (Windows error " +
                std::to_string(query_error) + ").";
        return false;
    }
    const auto actual_name = std::filesystem::path(
        std::wstring_view(image_path.data(), image_length)).filename().wstring();
    const auto expected_name = std::filesystem::path(expected_executable_path).filename().wstring();
    if (!same_text(actual_name, expected_name)) {
        CloseHandle(process);
        error = "The running process executable name does not match the validated GDK game executable.";
        return false;
    }

    std::wstring actual_family;
    const bool family_read = query_package_string(
        process, GetPackageFamilyName, actual_family, "package family", error);
    std::wstring actual_full_name;
    const bool full_name_read = family_read && query_package_string(
        process, GetPackageFullName, actual_full_name, "package version", error);
    CloseHandle(process);
    if (!family_read || !full_name_read) return false;

    if (!same_text(actual_family, expected_package_family)) {
        error = "The Minecraft process is not running from the selected validated package family.";
        return false;
    }
    const std::wstring expected_full_name_prefix =
        std::wstring(expected_package_name) + L"_" +
        std::wstring(expected_package_version) + L"_";
    if (actual_full_name.size() < expected_full_name_prefix.size() ||
        !same_text(std::wstring_view(actual_full_name).substr(0, expected_full_name_prefix.size()),
                   expected_full_name_prefix)) {
        error = "The running Minecraft package version does not match the selected validated GDK installation.";
        return false;
    }
    return true;
}

bool client_bounds(HWND window, RECT& bounds) noexcept {
    RECT client{};
    if (!IsWindow(window) || !GetClientRect(window, &client) ||
        client.right <= client.left || client.bottom <= client.top) {
        return false;
    }
    POINT top_left{client.left, client.top};
    POINT bottom_right{client.right, client.bottom};
    if (!ClientToScreen(window, &top_left) || !ClientToScreen(window, &bottom_right)) return false;
    bounds = {top_left.x, top_left.y, bottom_right.x, bottom_right.y};
    return bounds.right > bounds.left && bounds.bottom > bounds.top;
}

bool is_visible_top_level_window_for_process(HWND window, DWORD process_id) noexcept {
    if (window == nullptr || process_id == 0 || !IsWindow(window) ||
        !IsWindowVisible(window) || IsIconic(window) ||
        (GetWindowLongPtrW(window, GWL_STYLE) & WS_CHILD) != 0 ||
        GetAncestor(window, GA_ROOT) != window) {
        return false;
    }

    DWORD owner_process_id{};
    if (GetWindowThreadProcessId(window, &owner_process_id) == 0 ||
        owner_process_id != process_id) {
        return false;
    }

    RECT bounds{};
    return client_bounds(window, bounds);
}

bool overlay_foreground_is_allowed(HWND foreground, HWND game_window,
                                   HWND overlay_window) noexcept {
    return foreground == game_window || foreground == overlay_window;
}

HWND find_visible_window(DWORD process_id) noexcept {
    WindowSearch search{process_id};
    if (!EnumWindows(enumerate_window, reinterpret_cast<LPARAM>(&search))) return nullptr;
    return search.best;
}

} // namespace aqua::harness::overlay
