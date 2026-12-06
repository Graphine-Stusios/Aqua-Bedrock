#include "overlay_runtime.hpp"

#include "aqua/win32_renderer.hpp"

#include <Windows.h>
#include <objbase.h>

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

LRESULT CALLBACK test_window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    return DefWindowProcW(window, message, wparam, lparam);
}

void test_process_and_window_validation() {
    const HWND game_window = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(1));
    const HWND overlay_window = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(2));
    const HWND other_app_window = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(3));
    require(aqua::harness::overlay::overlay_foreground_is_allowed(
                game_window, game_window, overlay_window) &&
            aqua::harness::overlay::overlay_foreground_is_allowed(
                overlay_window, game_window, overlay_window),
            "overlay rendering should be permitted only while Minecraft or its GUI owns focus");
    require(!aqua::harness::overlay::overlay_foreground_is_allowed(
                other_app_window, game_window, overlay_window),
            "a different foreground application must never pass overlay visibility gating");

    require(!aqua::harness::overlay::overlay_visibility_allowed(true, false, false),
            "overlay must hide while another application owns the foreground");
    require(aqua::harness::overlay::overlay_visibility_allowed(true, true, false) &&
            aqua::harness::overlay::overlay_visibility_allowed(true, false, true),
            "overlay must stay visible for Minecraft focus or Aqua's own dialogs");
    require(!aqua::harness::overlay::overlay_visibility_allowed(false, true, true),
            "overlay must never show while Minecraft itself is not visible");

    std::wstring executable(32768, L'\0');
    const DWORD executable_length = GetModuleFileNameW(
        nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    require(executable_length > 0 && executable_length < executable.size(),
            "test executable path should be available");
    executable.resize(executable_length);

    std::string error;
    require(aqua::harness::overlay::process_image_matches(
                GetCurrentProcessId(), executable, error),
            "the current process image should match its exact path");
    require(!aqua::harness::overlay::process_image_matches(
                GetCurrentProcessId(), L"C:\\not-the-test-process.exe", error),
            "a different executable path must be rejected");
    require(!aqua::harness::overlay::process_gdk_package_matches(
                GetCurrentProcessId(), executable,
                L"Microsoft.MinecraftUWP_8wekyb3d8bbwe",
                L"Microsoft.MinecraftUWP", L"1.26.6501.0", error),
            "an unvalidated test process must not satisfy the GDK package identity check");
    require(aqua::harness::overlay::same_path(executable, executable),
            "normalized executable paths should compare equal");

    constexpr wchar_t class_name[] = L"AquaOverlayRuntimeTestWindow";
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = test_window_proc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = class_name;
    require(RegisterClassExW(&window_class) != 0,
            "test window class should register");
    HWND window = CreateWindowExW(
        0, class_name, L"Overlay runtime test", WS_OVERLAPPEDWINDOW,
        80, 90, 480, 320, nullptr, nullptr, window_class.hInstance, nullptr);
    require(window != nullptr, "test top-level window should be created");
    ShowWindow(window, SW_SHOWNOACTIVATE);
    UpdateWindow(window);
    require(aqua::harness::overlay::is_visible_top_level_window_for_process(
                window, GetCurrentProcessId()),
            "a visible top-level window owned by the validated process should be accepted");
    require(!aqua::harness::overlay::is_visible_top_level_window_for_process(
                window, GetCurrentProcessId() + 1),
            "a window owned by another process must be rejected");

    const HWND found = aqua::harness::overlay::find_visible_window(GetCurrentProcessId());
    require(found == window, "visible game-window discovery should stay within the target PID");
    HWND owned_window = CreateWindowExW(
        0, class_name, L"Owned overlay runtime test", WS_OVERLAPPEDWINDOW,
        80, 90, 900, 600, window, nullptr, window_class.hInstance, nullptr);
    require(owned_window != nullptr, "owned top-level test window should be created");
    ShowWindow(owned_window, SW_SHOWNOACTIVATE);
    UpdateWindow(owned_window);
    require(aqua::harness::overlay::is_visible_top_level_window_for_process(
                owned_window, GetCurrentProcessId()),
            "a visible owned top-level window should be accepted for its process");
    require(aqua::harness::overlay::find_visible_window(GetCurrentProcessId()) == owned_window,
            "visible owned top-level windows should remain eligible for PID-scoped discovery");
    DestroyWindow(owned_window);

    RECT bounds{};
    require(aqua::harness::overlay::client_bounds(window, bounds) &&
                bounds.right > bounds.left && bounds.bottom > bounds.top,
            "client bounds should be returned in screen coordinates");

    require(SetWindowPos(window, nullptr, 180, 190, 640, 400,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE,
            "test window should move and resize");
    RECT moved_bounds{};
    require(aqua::harness::overlay::client_bounds(window, moved_bounds) &&
                moved_bounds.left != bounds.left && moved_bounds.top != bounds.top &&
                moved_bounds.right - moved_bounds.left > bounds.right - bounds.left,
            "window discovery bounds should reflect movement and resizing");
    DestroyWindow(window);
    UnregisterClassW(class_name, window_class.hInstance);
}

void test_composition_renderer_lifecycle() {
    constexpr wchar_t class_name[] = L"AquaOverlayCompositionTestWindow";
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = test_window_proc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.lpszClassName = class_name;
    require(RegisterClassExW(&window_class) != 0,
            "composition test window class should register");
    HWND window = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_NOREDIRECTIONBITMAP, class_name, L"Aqua composition test",
        WS_POPUP, 0, 0, 640, 360, nullptr, nullptr, window_class.hInstance, nullptr);
    require(window != nullptr, "composition test window should be created");
    require(SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA) != FALSE,
            "layered composition window should retain full opacity");

    aqua::ui::Win32Renderer renderer;
    std::string error;
    require(renderer.initialize_composition(window, 96.0f, error),
            error.empty() ? "DirectComposition renderer should initialize" : error.c_str());
    const aqua::ui::TextStyle short_style{
        12.0f, {255, 255, 255, 255}, aqua::ui::TextWeight::regular,
        aqua::ui::ui_font_family
    };
    const auto short_metrics = renderer.measure_text("FPS 60", short_style);
    auto wrapped_style = short_style;
    wrapped_style.max_width = 80.0f;
    wrapped_style.max_height = 300.0f;
    wrapped_style.wrap = true;
    const auto wrapped_metrics = renderer.measure_text(
        "A deliberately long widget label that needs multiple lines", wrapped_style);
    require(short_metrics.width > 0.0f && short_metrics.height > 0.0f &&
                short_metrics.baseline > 0.0f,
            "DirectWrite measurement should return text bounds and a baseline");
    require(wrapped_metrics.height > short_metrics.height &&
                wrapped_metrics.width <= wrapped_style.max_width + 1.0f,
            "wrapped text measurement should reflect the constrained widget width");
    require(renderer.begin_frame({0, 0, 0, 0}),
            "composition renderer should begin a transparent frame");
    require(SUCCEEDED(renderer.end_frame()),
            "composition renderer should present a transparent frame");
    renderer.shutdown();
    require(!renderer.ready(), "composition renderer should release resources on shutdown");

    DestroyWindow(window);
    UnregisterClassW(class_name, window_class.hInstance);
}

}

int main() {
    try {
        const HRESULT com_status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        require(SUCCEEDED(com_status), "COM should initialize for DirectComposition tests");
        test_process_and_window_validation();
        test_composition_renderer_lifecycle();
        CoUninitialize();
        std::cout << "All overlay runtime tests passed.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Overlay runtime test failure: " << error.what() << '\n';
        return 1;
    }
}
