#include "config_store.hpp"
#include "harness_state.hpp"
#include "now_playing.hpp"
#include "overlay_runtime.hpp"

#include "aqua/win32_renderer.hpp"
#include "aqua/input_state.hpp"
#include "aqua/emote_wheel.hpp"
#include "aqua/present_telemetry_ipc.hpp"
#include "aqua/telemetry_stats.hpp"

#include <Windows.h>
#include <KnownFolders.h>
#include <Psapi.h>
#include <ShlObj.h>
#include <commdlg.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <limits>
#include <cwchar>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

struct AccentPolicy {
    int state{};
    int flags{};
    std::uint32_t gradient_color{};
    int animation_id{};
};

struct WindowCompositionAttributeData {
    int attribute{};
    void* data{};
    std::size_t data_size{};
};

bool set_overlay_acrylic(HWND window, bool enabled) {
    using SetWindowCompositionAttributeFn =
        BOOL(WINAPI*)(HWND, WindowCompositionAttributeData*);
    static const auto set_window_composition_attribute =
        reinterpret_cast<SetWindowCompositionAttributeFn>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
    if (set_window_composition_attribute == nullptr) return false;

    AccentPolicy policy{
        enabled ? 4 : 0,
        enabled ? 2 : 0,
        enabled ? 0xCC000000U : 0U,
        0
    };
    WindowCompositionAttributeData data{19, &policy, sizeof(policy)};
    return set_window_composition_attribute(window, &data) != FALSE;
}

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr wchar_t window_class_name[] = L"AquaBedrockStandaloneHarness";
constexpr wchar_t window_title[] = L"Aqua Bedrock | Standalone UI Harness (not Minecraft)";
constexpr wchar_t overlay_window_class_name[] = L"AquaBedrockCompanionOverlay";
constexpr aqua::ui::Color clear_color{20, 20, 23, 255};
constexpr UINT_PTR overlay_tracking_timer = 1;
constexpr UINT_PTR overlay_render_timer = 2;
constexpr UINT overlay_tracking_interval_ms = 16;

std::string path_utf8(const std::filesystem::path& path) {
    const auto value = path.u8string();
    return {reinterpret_cast<const char*>(value.data()), value.size()};
}

std::filesystem::path executable_directory() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length == buffer.size()) return {};
    buffer.resize(length);
    return std::filesystem::path(buffer).parent_path();
}

bool local_config_path(std::filesystem::path& result, std::string& error) {
    PWSTR local_app_data = nullptr;
    const HRESULT status = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &local_app_data);
    if (FAILED(status)) {
        error = "Unable to locate the application data directory (HRESULT " +
                std::to_string(static_cast<unsigned long>(status)) + ").";
        return false;
    }
    result = std::filesystem::path(local_app_data) / L"AquaBedrock" / L"standalone-harness.cfg";
    CoTaskMemFree(local_app_data);
    return true;
}

struct ComApartment {
    ~ComApartment() { CoUninitialize(); }
};

float dpi_scale(HWND window) noexcept {
    const auto dpi = GetDpiForWindow(window);
    return dpi == 0 ? 1.0f : static_cast<float>(dpi) / 96.0f;
}

std::uint64_t filetime_value(const FILETIME& value) noexcept {
    ULARGE_INTEGER result{};
    result.LowPart = value.dwLowDateTime;
    result.HighPart = value.dwHighDateTime;
    return result.QuadPart;
}

std::uint32_t key_modifiers() noexcept {
    return (GetKeyState(VK_CONTROL) & 0x8000 ? 1U : 0U) |
           (GetKeyState(VK_MENU) & 0x8000 ? 2U : 0U) |
           (GetKeyState(VK_SHIFT) & 0x8000 ? 4U : 0U);
}

bool modifier_matches(const aqua::modules::KeybindValue& binding, std::uint32_t modifiers) noexcept {
    return binding.control == ((modifiers & 1U) != 0) &&
           binding.alt == ((modifiers & 2U) != 0) &&
           binding.shift == ((modifiers & 4U) != 0);
}

std::uint32_t physical_key_code(UINT key, LPARAM key_data) noexcept {
    const bool extended = (static_cast<std::uint64_t>(key_data) & (1ULL << 24)) != 0;
    if (key == VK_SHIFT) {
        const auto scan_code = static_cast<UINT>((static_cast<std::uint64_t>(key_data) >> 16) & 0xFFU);
        const UINT mapped = MapVirtualKeyW(scan_code, MAPVK_VSC_TO_VK_EX);
        return mapped == VK_LSHIFT || mapped == VK_RSHIFT ? mapped : key;
    }
    if (key == VK_CONTROL) return extended ? VK_RCONTROL : VK_LCONTROL;
    if (key == VK_MENU) return extended ? VK_RMENU : VK_LMENU;
    return key;
}

void append_utf8(std::string& text, std::uint32_t codepoint) {
    if (codepoint <= 0x7FU) {
        text.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FFU) {
        text.push_back(static_cast<char>(0xC0U | (codepoint >> 6)));
        text.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint <= 0xFFFFU) {
        text.push_back(static_cast<char>(0xE0U | (codepoint >> 12)));
        text.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
        text.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else {
        text.push_back(static_cast<char>(0xF0U | (codepoint >> 18)));
        text.push_back(static_cast<char>(0x80U | ((codepoint >> 12) & 0x3FU)));
        text.push_back(static_cast<char>(0x80U | ((codepoint >> 6) & 0x3FU)));
        text.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    }
}

class HarnessApp {
public:
    explicit HarnessApp(std::filesystem::path config_path, bool overlay_mode = false)
        : overlay_mode_(overlay_mode), config_(std::move(config_path)),
          profile_directory_(config_.path().parent_path() / L"profiles"),
          last_frame_(Clock::now()) {
        telemetry_.companion_overlay = overlay_mode_;
        state_ready_ = aqua::harness::register_harness_modules(
            modules_, hud_modules_, gui_.hud_studio(), startup_error_);
        if (state_ready_) {
            const auto result = config_.load(modules_, gui_);
            if (!result.ok && result.file_found) startup_error_ = result.message;
        }
        emote_catalog_path_ = config_.path().parent_path() / L"emotes" / L"wheel-catalog.tsv";
    }

    ~HarnessApp() {
        stop_present_helper();
        if (mouse_hook_ != nullptr) UnhookWindowsHookEx(mouse_hook_);
        if (keyboard_hook_ != nullptr) UnhookWindowsHookEx(keyboard_hook_);
        if (active_input_app_ == this) active_input_app_ = nullptr;
        if (game_memory_process_ != nullptr) CloseHandle(game_memory_process_);
        if (game_query_process_ != nullptr) CloseHandle(game_query_process_);
        resources_.unload_all(renderer_);
        renderer_.shutdown();
    }

    bool initialize(HWND window) {
        BOOL client_area_animations = TRUE;
        if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0,
                                  &client_area_animations, 0)) {
            gui_.set_system_reduced_motion(client_area_animations == FALSE);
        }
        if (!state_ready_) {
            if (startup_error_.empty()) startup_error_ = "Harness module registration failed.";
            report_error(window, startup_error_, "Aqua Bedrock harness");
            return false;
        }
        if (!startup_error_.empty()) {
            if (!overlay_mode_)
                MessageBoxA(window, startup_error_.c_str(), "Aqua Bedrock harness",
                            MB_OK | MB_ICONWARNING);
            startup_error_.clear();
        }

        std::string error;
        const bool initialized = overlay_mode_
            ? renderer_.initialize_composition(window, static_cast<float>(GetDpiForWindow(window)), error)
            : renderer_.initialize(window, static_cast<float>(GetDpiForWindow(window)), error);
        if (!initialized) {
            startup_error_ = error;
            report_error(window, error, "Aqua Bedrock renderer");
            return false;
        }
        window_ = window;
        const auto directory = executable_directory();
        if (directory.empty()) {
            startup_error_ = "Unable to locate the overlay host executable directory.";
            report_error(window, startup_error_, "Aqua Bedrock resources");
            return false;
        }
        resource_root_ = path_utf8(directory / L"resources");
        const auto report = resources_.load_all(renderer_, resource_root_);
        if (report.required_failures > 0) {
            error = "A required Aqua UI resource could not be loaded.";
            startup_error_ = error;
            report_error(window, error, "Aqua Bedrock resources");
            return false;
        }
        for (const auto& descriptor : aqua::ui::aqua_ui_resources()) {
            if (resources_.status(descriptor.id) == aqua::ui::ResourceStatus::failed) {
                const auto message = std::string(descriptor.relative_path) + ": " +
                                     std::string(resources_.error(descriptor.id)) + "\n";
                OutputDebugStringA(message.c_str());
            }
        }
        RECT client{};
        GetClientRect(window_, &client);
        pixel_width_ = static_cast<UINT>(std::max<LONG>(0, client.right - client.left));
        pixel_height_ = static_cast<UINT>(std::max<LONG>(0, client.bottom - client.top));
        last_frame_ = Clock::now();
        return true;
    }

    void stop_present_helper() noexcept {
        if (present_helper_ipc_ != nullptr) {
            aqua::telemetry::publish_present_telemetry(*present_helper_ipc_, "STOP");
            const auto deadline = Clock::now() + 1s;
            std::string response;
            while (Clock::now() < deadline) {
                if (aqua::telemetry::read_present_telemetry(*present_helper_ipc_, response) &&
                    response == "STOPPED") {
                    break;
                }
                if (present_helper_process_ != nullptr &&
                    WaitForSingleObject(present_helper_process_, 0) == WAIT_OBJECT_0) {
                    break;
                }
                Sleep(25);
            }
        }
        if (present_helper_process_ != nullptr) {
            if (WaitForSingleObject(present_helper_process_, 0) == WAIT_TIMEOUT)
                TerminateProcess(present_helper_process_, 0);
            CloseHandle(present_helper_process_);
        }
        if (present_helper_ipc_ != nullptr) UnmapViewOfFile(present_helper_ipc_);
        if (present_helper_mapping_ != nullptr) CloseHandle(present_helper_mapping_);
        present_helper_process_ = nullptr;
        present_helper_ipc_ = nullptr;
        present_helper_mapping_ = nullptr;
        present_helper_mapping_name_.clear();
        present_helper_elevation_requested_ = false;
        last_present_ipc_sequence_ = -1;
        last_present_ipc_update_ = {};
        telemetry_.fps = std::numeric_limits<double>::quiet_NaN();
        telemetry_.frame_time_ms = std::numeric_limits<double>::quiet_NaN();
    }

    bool launch_present_helper(DWORD process_id, bool elevated) noexcept {
        const auto directory = executable_directory();
        const auto helper = directory / L"aqua_present_helper.exe";
        if (!std::filesystem::exists(helper) || present_helper_mapping_name_.empty()) return false;
        std::wstring parameters =
            L"--pid " + std::to_wstring(process_id) +
            L" --parent-pid " + std::to_wstring(GetCurrentProcessId()) +
            L" --ipc-name \"" + present_helper_mapping_name_ + L"\"";
        if (elevated) {
            const auto result = ShellExecuteW(window_, L"runas", helper.c_str(),
                                               parameters.c_str(), directory.c_str(), SW_HIDE);
            return reinterpret_cast<INT_PTR>(result) > 32;
        }

        std::wstring command = L"\"" + helper.wstring() + L"\" " + parameters;
        std::vector<wchar_t> mutable_command(command.begin(), command.end());
        mutable_command.push_back(L'\0');
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(helper.c_str(), mutable_command.data(), nullptr, nullptr,
                            FALSE, CREATE_NO_WINDOW, nullptr, directory.c_str(),
                            &startup, &process)) {
            return false;
        }
        CloseHandle(process.hThread);
        present_helper_process_ = process.hProcess;
        return true;
    }

    void start_present_helper(DWORD process_id) noexcept {
        stop_present_helper();
        const auto directory = executable_directory();
        if (!std::filesystem::exists(directory / L"aqua_present_helper.exe")) return;

        present_helper_mapping_name_ =
            L"Local\\AquaBedrockPresent-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(process_id);
        present_helper_mapping_ = CreateFileMappingW(
            INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
            static_cast<DWORD>(sizeof(aqua::telemetry::PresentTelemetryIpc)),
            present_helper_mapping_name_.c_str());
        if (present_helper_mapping_ == nullptr) {
            present_helper_mapping_name_.clear();
            return;
        }
        present_helper_ipc_ = static_cast<aqua::telemetry::PresentTelemetryIpc*>(
            MapViewOfFile(present_helper_mapping_, FILE_MAP_ALL_ACCESS, 0, 0,
                          sizeof(aqua::telemetry::PresentTelemetryIpc)));
        if (present_helper_ipc_ == nullptr) {
            CloseHandle(present_helper_mapping_);
            present_helper_mapping_ = nullptr;
            present_helper_mapping_name_.clear();
            return;
        }
        std::memset(present_helper_ipc_, 0, sizeof(*present_helper_ipc_));
        if (!launch_present_helper(process_id, false)) {
            OutputDebugStringA("Aqua could not start the Minecraft present telemetry helper.\n");
        }
    }

    void poll_present_helper() noexcept {
        if (present_helper_ipc_ == nullptr) return;
        std::string output;
        LONG sequence = -1;
        if (!aqua::telemetry::read_present_telemetry(
                *present_helper_ipc_, output, &sequence)) {
            return;
        }
        if (sequence != last_present_ipc_sequence_) {
            last_present_ipc_sequence_ = sequence;
            last_present_ipc_update_ = Clock::now();
        }
        if (output.rfind("FPS ", 0) == 0) {
            char* end = nullptr;
            const double fps = std::strtod(output.c_str() + 4, &end);
            const auto frame_time = output.find("FT ", end == nullptr ? 4 :
                static_cast<std::size_t>(end - output.c_str()));
            if (fps > 0.0 && std::isfinite(fps) && frame_time != std::string::npos) {
                char* frame_end = nullptr;
                const double frame_time_ms =
                    std::strtod(output.c_str() + frame_time + 3, &frame_end);
                if (!std::isfinite(frame_time_ms) || frame_time_ms <= 0.0 ||
                    frame_end == output.c_str() + frame_time + 3) {
                    telemetry_.fps = std::numeric_limits<double>::quiet_NaN();
                    telemetry_.frame_time_ms = std::numeric_limits<double>::quiet_NaN();
                    return;
                }
                telemetry_.fps = fps;
                telemetry_.frame_time_ms = frame_time_ms;
            } else {
                telemetry_.fps = std::numeric_limits<double>::quiet_NaN();
                telemetry_.frame_time_ms = std::numeric_limits<double>::quiet_NaN();
            }
        } else if (output.rfind("FPS —", 0) == 0 ||
                   output.find("UNAVAILABLE") != std::string::npos) {
            telemetry_.fps = std::numeric_limits<double>::quiet_NaN();
            telemetry_.frame_time_ms = std::numeric_limits<double>::quiet_NaN();
            if (output.find("elevated=1") != std::string::npos &&
                target_process_id_ != 0 && !present_helper_elevation_requested_) {
                present_helper_elevation_requested_ = true;
                if (present_helper_process_ != nullptr) {
                    WaitForSingleObject(present_helper_process_, 500);
                    CloseHandle(present_helper_process_);
                    present_helper_process_ = nullptr;
                }
                if (!launch_present_helper(target_process_id_, true)) {
                    OutputDebugStringA(
                        "Aqua could not obtain elevation for the present telemetry helper.\n");
                }
            }
        }
        if (last_present_ipc_update_ != Clock::time_point{} &&
            Clock::now() - last_present_ipc_update_ > 1500ms) {
            telemetry_.fps = std::numeric_limits<double>::quiet_NaN();
            telemetry_.frame_time_ms = std::numeric_limits<double>::quiet_NaN();
        }
    }

    void set_overlay_target(HWND target) noexcept {
        stop_present_helper();
        if (game_memory_process_ != nullptr) CloseHandle(game_memory_process_);
        if (game_query_process_ != nullptr) CloseHandle(game_query_process_);
        game_memory_process_ = nullptr;
        game_query_process_ = nullptr;
        target_window_ = target;
        target_process_id_ = 0;
        DWORD process_id{};
        if (target == nullptr || GetWindowThreadProcessId(target, &process_id) == 0 ||
            process_id == 0) {
            return;
        }
        target_process_id_ = process_id;
        game_query_process_ = OpenProcess(
            SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
        game_memory_process_ = OpenProcess(
            PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, process_id);
        start_present_helper(process_id);
    }

    void install_game_input_hooks() noexcept {
        if (!overlay_mode_) return;
        active_input_app_ = this;
        const auto instance = GetModuleHandleW(nullptr);
        keyboard_hook_ = SetWindowsHookExW(
            WH_KEYBOARD_LL, keyboard_hook_proc, instance, 0);
        mouse_hook_ = SetWindowsHookExW(
            WH_MOUSE_LL, mouse_hook_proc, instance, 0);
        telemetry_.keyboard_input_hook_available = keyboard_hook_ != nullptr;
        telemetry_.mouse_input_hook_available = mouse_hook_ != nullptr;
        if (keyboard_hook_ == nullptr || mouse_hook_ == nullptr) {
            const auto error = GetLastError();
            const std::string message =
                "Aqua game input display hooks are unavailable (Windows error " +
                std::to_string(error) + ").";
            OutputDebugStringA(message.c_str());
        }
    }
    const std::string& startup_error() const noexcept { return startup_error_; }
    int shutdown_code() const noexcept { return shutdown_code_; }
    std::uint32_t gui_frame_limit() const noexcept { return gui_.frame_limit(); }
    bool gui_vsync_enabled() const noexcept { return gui_.vsync_enabled(); }

    void update_overlay_window() {
        if (!overlay_mode_ || window_ == nullptr || target_window_ == nullptr) return;
        RECT bounds{};
        const bool target_visible = IsWindow(target_window_) &&
            IsWindowVisible(target_window_) && !IsIconic(target_window_) &&
            aqua::harness::overlay::client_bounds(target_window_, bounds);
        const HWND foreground = GetForegroundWindow();
        update_game_input_focus(foreground == target_window_);
        const bool target_focused =
            aqua::harness::overlay::overlay_foreground_is_allowed(
                foreground, target_window_, window_);
        const auto toggle_key = static_cast<int>(gui_.gui_toggle_key());
        const bool toggle_key_down = toggle_key != 0 &&
            (GetAsyncKeyState(toggle_key) & 0x8000) != 0;
        const bool toggle_key_pressed = toggle_key_down && !overlay_toggle_key_down_;
        overlay_toggle_key_down_ = toggle_key_down;
        if (target_visible && target_focused && toggle_key_pressed &&
            (!gui_.target_visible() || !gui_.capturing_keybind())) {
            if (emote_wheel_.is_open()) close_emote_wheel(false);
            set_overlay_gui_open(!gui_.target_visible(), true);
        }
        update_emote_wheel_input(target_visible, target_focused);
        const bool should_show = target_visible && target_focused;

        if (!should_show) {
            if (gui_.target_visible()) set_overlay_gui_open(false, false);
            if (emote_wheel_.is_open()) close_emote_wheel(false, false);
            if (overlay_visible_) {
                ShowWindow(window_, SW_HIDE);
                overlay_visible_ = false;
                KillTimer(window_, overlay_render_timer);
                render_timer_running_ = false;
                release_all_inputs();
            }
            last_frame_ = Clock::now();
            return;
        }

        const int width = bounds.right - bounds.left;
        const int height = bounds.bottom - bounds.top;
        if (width <= 0 || height <= 0) return;
        if (bounds.left != last_target_bounds_.left || bounds.top != last_target_bounds_.top ||
            bounds.right != last_target_bounds_.right || bounds.bottom != last_target_bounds_.bottom) {
            SetWindowPos(window_, HWND_TOPMOST, bounds.left, bounds.top, width, height,
                         SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            last_target_bounds_ = bounds;
        }
        if (!overlay_visible_) {
            ShowWindow(window_, SW_SHOWNOACTIVATE);
            overlay_visible_ = true;
            last_frame_ = Clock::now();
        }
        if (!render_timer_running_) {
            render_timer_running_ = SetTimer(window_, overlay_render_timer, 1, nullptr) != 0;
            if (!render_timer_running_) {
                shutdown_code_ = 2;
                startup_error_ = "Windows could not create the Aqua overlay render timer.";
                OutputDebugStringA(startup_error_.c_str());
                PostMessageW(window_, WM_CLOSE, 0, 0);
            }
        }
    }

    void request_shutdown() noexcept {
        if (window_ != nullptr) PostMessageW(window_, WM_CLOSE, 0, 0);
    }

    LRESULT handle_message(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_TIMER:
            if (overlay_mode_ && wparam == overlay_tracking_timer) {
                update_overlay_window();
                return 0;
            }
            if (overlay_mode_ && wparam == overlay_render_timer) {
                frame();
                return 0;
            }
            return DefWindowProcW(window_, message, wparam, lparam);
        case WM_SIZE:
            pixel_width_ = LOWORD(lparam);
            pixel_height_ = HIWORD(lparam);
            if (renderer_.ready() && pixel_width_ > 0 && pixel_height_ > 0 &&
                !renderer_.resize(pixel_width_, pixel_height_, static_cast<float>(GetDpiForWindow(window_)))) {
                recover_renderer();
            }
            return 0;
        case WM_DPICHANGED: {
            if (overlay_mode_) {
                update_overlay_window();
                return 0;
            }
            const auto* suggested = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(window_, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_MOUSEMOVE:
            if (!tracking_mouse_) {
                TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE, window_, 0};
                TrackMouseEvent(&tracking);
                tracking_mouse_ = true;
            }
            send_pointer(aqua::input::EventType::pointer_move, aqua::input::MouseButton::none,
                         GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            return 0;
        case WM_MOUSELEAVE:
            tracking_mouse_ = false;
            return 0;
        case WM_LBUTTONDOWN:
            if (input_state_.press_mouse_button(aqua::input::MouseButton::left)) {
                SetCapture(window_);
                sync_input_telemetry();
                if (!overlay_mode_) record_click(left_clicks_);
                send_pointer(aqua::input::EventType::pointer_down, aqua::input::MouseButton::left,
                             GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            }
            return 0;
        case WM_RBUTTONDOWN:
            if (input_state_.press_mouse_button(aqua::input::MouseButton::right)) {
                SetCapture(window_);
                sync_input_telemetry();
                if (!overlay_mode_) record_click(right_clicks_);
                send_pointer(aqua::input::EventType::pointer_down, aqua::input::MouseButton::right,
                             GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            }
            return 0;
        case WM_LBUTTONUP:
            if (input_state_.release_mouse_button(aqua::input::MouseButton::left)) {
                sync_input_telemetry();
                send_pointer(aqua::input::EventType::pointer_up, aqua::input::MouseButton::left,
                             GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            }
            if (!input_state_.any_mouse_button_down() && GetCapture() == window_) ReleaseCapture();
            return 0;
        case WM_RBUTTONUP:
            if (input_state_.release_mouse_button(aqua::input::MouseButton::right)) {
                sync_input_telemetry();
                send_pointer(aqua::input::EventType::pointer_up, aqua::input::MouseButton::right,
                             GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            }
            if (!input_state_.any_mouse_button_down() && GetCapture() == window_) ReleaseCapture();
            return 0;
        case WM_MOUSEWHEEL: {
            if (emote_wheel_.is_open()) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
                emote_wheel_.change_page(delta > 0 ? -1 : 1);
                return 0;
            }
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(window_, &point);
            auto event = pointer_event(aqua::input::EventType::scroll, aqua::input::MouseButton::none,
                                       point.x, point.y);
            event.scroll_delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) /
                                 static_cast<float>(WHEEL_DELTA);
            dispatch_gui_event(event);
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            key_down(physical_key_code(static_cast<UINT>(wparam), lparam),
                     (static_cast<std::uint64_t>(lparam) & (1ULL << 30)) != 0);
            return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            key_up(physical_key_code(static_cast<UINT>(wparam), lparam));
            return 0;
        case WM_CHAR:
            text_input(static_cast<wchar_t>(wparam));
            return 0;
        case WM_KILLFOCUS:
            release_all_inputs();
            if (overlay_mode_ && gui_.target_visible()) set_overlay_gui_open(false, false);
            if (emote_wheel_.is_open()) close_emote_wheel(false, false);
            return 0;
        case WM_ACTIVATEAPP:
            if (wparam == FALSE) {
                release_all_inputs();
                if (emote_wheel_.is_open()) close_emote_wheel(false, false);
            }
            return 0;
        case WM_CAPTURECHANGED:
        case WM_CANCELMODE:
            release_mouse_inputs();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            BeginPaint(window_, &paint);
            EndPaint(window_, &paint);
            return 0;
        }
        case WM_CLOSE:
            save_config();
            DestroyWindow(window_);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window_, message, wparam, lparam);
        }
    }

    void frame() {
        if (!renderer_.ready() || pixel_width_ == 0 || pixel_height_ == 0) return;
        if (IsIconic(window_) || (overlay_mode_ && !overlay_visible_)) {
            last_frame_ = Clock::now();
            return;
        }
        const auto now = Clock::now();
        const float delta = std::max(0.0f, std::chrono::duration<float>(now - last_frame_).count());
        last_frame_ = now;

        sync_hud_modules(now);
        if (!renderer_.begin_frame(overlay_mode_ ? aqua::ui::Color{0, 0, 0, 0} : clear_color)) return;
        const float scale = dpi_scale(window_);
        const aqua::ui::Viewport viewport{
            static_cast<float>(pixel_width_) / scale,
            static_cast<float>(pixel_height_) / scale,
            1.0f
        };
        draw_hud(viewport);
        gui_.render(renderer_, modules_, viewport, delta);
        emote_wheel_.render(renderer_, viewport, delta, gui_.animations_active());
        if (!gui_.render_active() && !emote_wheel_.render_active() &&
            !overlay_mode_ && !has_visible_hud()) {
            renderer_.text({20.0f, 20.0f}, "Aqua Bedrock | Native standalone harness",
                           15.0f, {231, 231, 237, 255}, aqua::ui::TextWeight::semibold);
            renderer_.text({20.0f, 45.0f}, "Not connected to Minecraft. Press Right Shift to open the UI.",
                           12.0f, {151, 151, 160, 255}, aqua::ui::TextWeight::regular);
        }
        const HRESULT result = renderer_.end_frame(gui_.vsync_enabled());
        if (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET) {
            recover_renderer();
        } else if (FAILED(result)) {
            const auto message = "Presenting a harness frame failed (HRESULT " +
                                 std::to_string(static_cast<unsigned long>(result)) + ").";
            if (overlay_mode_) {
                shutdown_code_ = 2;
                startup_error_ = message;
                OutputDebugStringA(message.c_str());
            } else {
                MessageBoxA(window_, message.c_str(), "Aqua Bedrock renderer", MB_OK | MB_ICONERROR);
            }
            PostMessageW(window_, WM_CLOSE, 0, 0);
        }
    }

    bool gui_visible() const noexcept { return gui_.target_visible(); }
    bool ready() const noexcept { return state_ready_ && renderer_.ready(); }
    void attach_window(HWND window) noexcept { window_ = window; }

private:
    void report_error(HWND window, const std::string& message, const char* title) {
        if (window == nullptr) return;
        if (overlay_mode_) {
            OutputDebugStringA(message.c_str());
            OutputDebugStringA("\n");
        } else {
            MessageBoxA(window, message.c_str(), title, MB_OK | MB_ICONERROR);
        }
    }

    void set_overlay_gui_open(bool open, bool restore_game_focus) {
        if (!overlay_mode_ || window_ == nullptr) return;
        const bool was_open = gui_.target_visible();
        if (was_open == open && open) return;
        if (open) {
            gui_.open();
        } else {
            if (was_open) {
                gui_.close();
                release_all_inputs();
            }
        }

        LONG_PTR extended_style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
        if (open) {
            extended_style &= ~(static_cast<LONG_PTR>(WS_EX_TRANSPARENT) |
                                static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
        } else {
            extended_style |= WS_EX_TRANSPARENT | WS_EX_NOACTIVATE;
        }
        SetWindowLongPtrW(window_, GWL_EXSTYLE, extended_style);
        SetWindowPos(window_, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED | SWP_NOOWNERZORDER |
                     (open ? 0 : SWP_NOACTIVATE));
        if (open) {
            SetForegroundWindow(window_);
            SetFocus(window_);
        } else if (restore_game_focus && target_window_ != nullptr) {
            SetForegroundWindow(target_window_);
        }
        update_overlay_window();
    }

    bool set_overlay_wheel_capture(bool capture, bool restore_game_focus = true) {
        if (!overlay_mode_ || window_ == nullptr || gui_.target_visible()) return true;
        LONG_PTR extended_style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
        if (capture) {
            const HWND foreground = GetForegroundWindow();
            wheel_restore_focus_ = foreground == target_window_ || foreground == window_;
            extended_style &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
            extended_style &= ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE);
        } else {
            extended_style |= static_cast<LONG_PTR>(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE);
        }
        SetWindowLongPtrW(window_, GWL_EXSTYLE, extended_style);
        SetWindowPos(window_, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED |
                         SWP_NOOWNERZORDER | (capture ? 0 : SWP_NOACTIVATE));
        if (capture) {
            if (!set_overlay_acrylic(window_, true)) {
                OutputDebugStringW(
                    L"Aqua emote wheel: acrylic blur unavailable; using dim-only fallback.\n");
            }
            SetForegroundWindow(window_);
            SetFocus(window_);
        } else {
            set_overlay_acrylic(window_, false);
            if (restore_game_focus && wheel_restore_focus_ && target_window_ != nullptr &&
                IsWindow(target_window_) && IsWindowVisible(target_window_)) {
                SetForegroundWindow(target_window_);
            }
            wheel_restore_focus_ = false;
        }
        return !capture || GetForegroundWindow() == window_;
    }

    void open_emote_wheel() {
        std::string error;
        if (!emote_wheel_.load_catalog(emote_catalog_path_, error)) {
            report_error(window_, error, "Aqua Bedrock emote wheel");
        }
        emote_wheel_.open();
        if (!set_overlay_wheel_capture(true)) {
            emote_wheel_.cancel();
            set_overlay_wheel_capture(false, false);
            report_error(window_,
                         "Windows did not grant the overlay focus. The emote wheel was cancelled "
                         "so Minecraft input is not left partially captured.",
                         "Aqua Bedrock emote wheel");
        }
    }

    void close_emote_wheel(bool commit, bool restore_game_focus = true) {
        if (commit) emote_wheel_.select_current(emote_trigger_, &emote_broadcast_);
        else emote_wheel_.cancel();
        set_overlay_wheel_capture(false, restore_game_focus);
    }

    void update_emote_wheel_input(bool target_visible, bool target_focused) {
        if (!target_visible || !target_focused) {
            if (emote_wheel_.is_open()) close_emote_wheel(false, false);
            return;
        }
        if (gui_.target_visible() || gui_.capturing_keybind()) return;
        if (!emote_wheel_.is_open()) return;

        if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0) {
            close_emote_wheel(false);
            return;
        }
        POINT cursor{};
        if (GetCursorPos(&cursor) && ScreenToClient(window_, &cursor)) {
            const float scale = dpi_scale(window_);
            emote_wheel_.update_pointer(static_cast<float>(cursor.x) / scale,
                                        static_cast<float>(cursor.y) / scale,
                                        viewport());
        }
        for (std::size_t index = 0; index < emote_number_was_down_.size(); ++index) {
            const int number_key = '1' + static_cast<int>(index);
            const bool number_down = (GetAsyncKeyState(number_key) & 0x8000) != 0;
            if (number_down && !emote_number_was_down_[index])
                emote_wheel_.select_number(static_cast<unsigned>(index + 1));
            emote_number_was_down_[index] = number_down;
        }
        constexpr std::array<int, 2> page_keys{VK_LEFT, VK_RIGHT};
        for (std::size_t index = 0; index < page_keys.size(); ++index) {
            const bool page_key_down = (GetAsyncKeyState(page_keys[index]) & 0x8000) != 0;
            if (page_key_down && !emote_page_key_was_down_[index])
                emote_wheel_.change_page(index == 0 ? -1 : 1);
            emote_page_key_was_down_[index] = page_key_down;
        }
    }

    aqua::ui::Viewport viewport() const noexcept {
        const float scale = dpi_scale(window_);
        return {static_cast<float>(pixel_width_) / scale, static_cast<float>(pixel_height_) / scale, 1.0f};
    }

    aqua::input::Event pointer_event(aqua::input::EventType type, aqua::input::MouseButton button,
                                    int x, int y) const noexcept {
        const float scale = dpi_scale(window_);
        aqua::input::Event event{};
        event.type = type;
        event.button = button;
        event.x = static_cast<float>(x) / scale;
        event.y = static_cast<float>(y) / scale;
        return event;
    }

    void send_pointer(aqua::input::EventType type, aqua::input::MouseButton button, int x, int y) {
        dispatch_gui_event(pointer_event(type, button, x, y));
    }

    void dispatch_gui_event(const aqua::input::Event& event) {
        const bool was_open = gui_.target_visible();
        if (was_open) {
            gui_.handle_event(event, modules_, viewport());
            process_gui_actions();
        }
        if (overlay_mode_ && was_open && !gui_.target_visible())
            set_overlay_gui_open(false, true);
    }

    void process_gui_actions() {
        if (!gui_.take_rickroll_open_request()) return;
        const auto result = ShellExecuteW(
            window_, L"open",
            L"https://www.youtube.com/watch?v=dQw4w9WgXcQ",
            nullptr, nullptr, SW_SHOWNORMAL);
        const bool failed = reinterpret_cast<INT_PTR>(result) <= 32;
        gui_.set_rickroll_open_failed(failed);
        if (failed) gui_.set_rickroll_enabled(false);
    }

    void key_down(std::uint32_t key, bool repeat) {
        const bool transitioned = input_state_.press_key(key);
        sync_input_telemetry();
        const auto modifiers = key_modifiers();
        if (transitioned && !repeat && (modifiers & 0x5U) == 0x5U) {
            if (key == 'S') {
                save_profile();
                return;
            }
            if (key == 'O') {
                load_profile();
                return;
            }
        }
        aqua::input::Event event{};
        event.type = aqua::input::EventType::key_down;
        event.key_code = key;
        event.control = (modifiers & 1U) != 0;
        event.alt = (modifiers & 2U) != 0;
        event.shift = (modifiers & 4U) != 0;
        event.key = key == VK_ESCAPE ? aqua::input::Key::escape
            : key == VK_RETURN ? aqua::input::Key::enter
            : key == VK_BACK ? aqua::input::Key::backspace
            : key == VK_TAB ? aqua::input::Key::tab : aqua::input::Key::other;

        if (gui_.target_visible()) {
            const bool was_capturing = gui_.capturing_keybind();
            const bool was_open = gui_.target_visible();
            gui_.handle_event(event, modules_, viewport());
            process_gui_actions();
            if (overlay_mode_ && was_open && !gui_.target_visible()) {
                set_overlay_gui_open(false, true);
                return;
            }
            if (!overlay_mode_ && transitioned && !repeat && !was_capturing &&
                key == gui_.gui_toggle_key()) gui_.close();
            return;
        }
        if (!overlay_mode_ && transitioned && !repeat && key == gui_.gui_toggle_key()) {
            gui_.open();
            return;
        }
        if (repeat || !transitioned || key == 0) return;
        // Record key for history in standalone mode
        if (!overlay_mode_ && key <= 0xFF) {
            record_key_press(static_cast<std::uint8_t>(key));
        }
        apply_module_key(key, modifiers, true);
    }

    void key_up(std::uint32_t key) {
        if (!input_state_.release_key(key)) return;
        sync_input_telemetry();
        aqua::input::Event event{};
        event.type = aqua::input::EventType::key_up;
        event.key_code = key;
        if (gui_.target_visible()) {
            gui_.handle_event(event, modules_, viewport());
            process_gui_actions();
        }
        apply_module_key(key, key_modifiers(), false);
    }

    void apply_module_key(std::uint32_t key, std::uint32_t modifiers, bool down) {
        for (const auto& module : modules_.modules()) {
            if (module.availability != aqua::modules::ModuleAvailability::available ||
                module.keybind.key_code != key || key == 0 ||
                (down && !modifier_matches(module.keybind, modifiers))) continue;
            if (module.hold_keybind) {
                modules_.set_enabled(module.id, down);
                gui_.hud_studio().set_enabled(module.id, down);
            } else if (down) {
                // Special actions for timer/screenshot modules
                if (module.id == "hud.stopwatch" && module.enabled) {
                    toggle_stopwatch();
                    continue;
                }
                if (module.id == "hud.countdown" && module.enabled) {
                    toggle_countdown();
                    continue;
                }
                if (module.id == "hud.screenshot" && module.enabled) {
                    take_screenshot();
                    continue;
                }
                const bool enabled = !module.enabled;
                modules_.set_enabled(module.id, enabled);
                gui_.hud_studio().set_enabled(module.id, enabled);
                // When enabling stopwatch/countdown, start fresh
                if (enabled && module.id == "hud.stopwatch") reset_stopwatch();
                if (enabled && module.id == "hud.countdown") reset_countdown();
            }
        }
    }

    void text_input(wchar_t character) {
        std::uint32_t codepoint = static_cast<std::uint16_t>(character);
        if (codepoint >= 0xD800U && codepoint <= 0xDBFFU) {
            pending_high_surrogate_ = static_cast<std::uint16_t>(codepoint);
            return;
        }
        std::string text;
        if (codepoint >= 0xDC00U && codepoint <= 0xDFFFU) {
            if (pending_high_surrogate_ != 0) {
                codepoint = 0x10000U +
                    ((static_cast<std::uint32_t>(pending_high_surrogate_) - 0xD800U) << 10) +
                    (codepoint - 0xDC00U);
            } else {
                return;
            }
        } else if (pending_high_surrogate_ != 0) {
            append_utf8(text, 0xFFFDU);
        }
        pending_high_surrogate_ = 0;
        if (codepoint < 0x20U && codepoint != '\b') return;
        append_utf8(text, codepoint);
        aqua::input::Event event{};
        event.type = aqua::input::EventType::text_input;
        event.text = text;
        dispatch_gui_event(event);
    }

    void record_click(std::deque<Clock::time_point>& clicks) {
        const auto now = Clock::now();
        clicks.push_back(now);
        prune_clicks(clicks, now, 2s);
    }

    static void prune_clicks(std::deque<Clock::time_point>& clicks, Clock::time_point now,
                             std::chrono::milliseconds window) {
        while (!clicks.empty() && now - clicks.front() > window) clicks.pop_front();
    }

    const aqua::modules::SettingDescriptor* setting(std::string_view module_id,
                                                     std::string_view setting_id) const noexcept {
        return modules_.find_setting(module_id, setting_id);
    }

    void update_process_telemetry(Clock::time_point now) {
        telemetry_.minecraft_running = false;
        bool process_state_known = false;
        if (game_query_process_ != nullptr) {
            const DWORD wait_result = WaitForSingleObject(game_query_process_, 0);
            if (wait_result == WAIT_TIMEOUT) {
                telemetry_.minecraft_running = true;
                process_state_known = true;
            } else if (wait_result == WAIT_OBJECT_0) {
                process_state_known = true;
            } else {
                DWORD exit_code = 0;
                if (GetExitCodeProcess(game_query_process_, &exit_code) != FALSE) {
                    telemetry_.minecraft_running = exit_code == STILL_ACTIVE;
                    process_state_known = true;
                }
            }
        }
        if (!process_state_known && target_process_id_ != 0 &&
            target_window_ != nullptr && IsWindow(target_window_)) {
            DWORD window_process_id = 0;
            telemetry_.minecraft_running =
                GetWindowThreadProcessId(target_window_, &window_process_id) != 0 &&
                window_process_id == target_process_id_;
        }
        if (!telemetry_.minecraft_running) {
            telemetry_.session_available = false;
            telemetry_.session_seconds = 0;
            last_process_sample_ = {};
            return;
        }
        if (last_process_sample_ != Clock::time_point{} &&
            now - last_process_sample_ < 250ms) {
            return;
        }
        last_process_sample_ = now;
        telemetry_.session_available = false;
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (game_query_process_ != nullptr &&
            GetProcessTimes(game_query_process_, &creation, &exit, &kernel, &user)) {
            FILETIME current_time{};
            GetSystemTimeAsFileTime(&current_time);
            const auto created_at = filetime_value(creation);
            const auto current = filetime_value(current_time);
            telemetry_.session_available = current >= created_at;
            telemetry_.session_seconds = telemetry_.session_available
                ? (current - created_at) / 10'000'000ULL : 0;
        }
    }

    void update_power_telemetry(Clock::time_point now) {
        if (last_power_sample_ != Clock::time_point{} &&
            now - last_power_sample_ < 1s) {
            return;
        }
        last_power_sample_ = now;
        SYSTEM_POWER_STATUS status{};
        telemetry_.battery_status_available = GetSystemPowerStatus(&status) != FALSE;
        if (!telemetry_.battery_status_available) return;
        telemetry_.battery_present = (status.BatteryFlag & 128U) == 0;
        telemetry_.battery_percent = status.BatteryLifePercent;
        telemetry_.battery_charging = (status.BatteryFlag & 8U) != 0;
        telemetry_.ac_power = status.ACLineStatus == 1;
        telemetry_.battery_seconds_remaining = status.BatteryLifeTime;
    }

    void update_stopwatch(Clock::time_point now) {
        telemetry_.stopwatch_running = stopwatch_running_;
        if (stopwatch_running_) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - stopwatch_start_) + stopwatch_accumulated_;
            telemetry_.stopwatch_elapsed_ms = static_cast<std::uint64_t>(elapsed.count());
        } else {
            telemetry_.stopwatch_elapsed_ms = static_cast<std::uint64_t>(stopwatch_accumulated_.count());
        }
    }

    void toggle_stopwatch() {
        if (stopwatch_running_) {
            stopwatch_accumulated_ += std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now() - stopwatch_start_);
            stopwatch_running_ = false;
        } else {
            stopwatch_start_ = Clock::now();
            stopwatch_running_ = true;
        }
    }

    void reset_stopwatch() {
        stopwatch_running_ = false;
        stopwatch_accumulated_ = std::chrono::milliseconds{};
        telemetry_.stopwatch_elapsed_ms = 0;
    }

    void update_countdown(Clock::time_point now) {
        telemetry_.countdown_running = countdown_running_;
        if (countdown_running_) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - countdown_start_) + countdown_elapsed_;
            const auto remaining = countdown_duration_ - elapsed;
            telemetry_.countdown_remaining_ms = remaining.count();
        } else {
            const auto remaining = countdown_duration_ - countdown_elapsed_;
            telemetry_.countdown_remaining_ms = remaining.count();
        }
    }

    void toggle_countdown() {
        if (countdown_running_) {
            countdown_elapsed_ += std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now() - countdown_start_);
            countdown_running_ = false;
        } else {
            // Read duration from settings
            const auto* min_setting = setting("hud.countdown", "duration-minutes");
            const auto* sec_setting = setting("hud.countdown", "duration-seconds");
            double minutes = 5.0;
            double seconds = 0.0;
            if (min_setting && std::holds_alternative<double>(min_setting->value))
                minutes = std::get<double>(min_setting->value);
            if (sec_setting && std::holds_alternative<double>(sec_setting->value))
                seconds = std::get<double>(sec_setting->value);
            if (countdown_elapsed_.count() == 0) {
                countdown_duration_ = std::chrono::milliseconds(
                    static_cast<std::int64_t>((minutes * 60.0 + seconds) * 1000.0));
                countdown_elapsed_ = std::chrono::milliseconds{};
            }
            countdown_start_ = Clock::now();
            countdown_running_ = true;
        }
    }

    void reset_countdown() {
        countdown_running_ = false;
        countdown_elapsed_ = std::chrono::milliseconds{};
        countdown_duration_ = std::chrono::milliseconds{};
        telemetry_.countdown_remaining_ms = 0;
    }

    void update_key_history() {
        telemetry_.key_history.assign(key_history_buffer_.begin(), key_history_buffer_.end());
    }

    void record_key_press(std::uint8_t key_code) {
        const auto now = Clock::now();
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now.time_since_epoch()).count();
        key_history_buffer_.push_back({key_code, static_cast<std::uint64_t>(ms)});
        while (key_history_buffer_.size() > 50) {
            key_history_buffer_.pop_front();
        }
    }

    void update_now_playing() {
        const auto np = now_playing_.snapshot();
        telemetry_.now_playing_available = np.available;
        telemetry_.now_playing_title = np.title;
        telemetry_.now_playing_artist = np.artist;
    }

    void take_screenshot() {
        if (target_window_ == nullptr && !overlay_mode_) {
            // Standalone: capture our own window
            capture_window(window_);
        } else if (target_window_ != nullptr) {
            capture_window(target_window_);
        }
    }

    void capture_window(HWND target) {
        if (target == nullptr) return;
        RECT rect{};
        GetClientRect(target, &rect);
        const int width = rect.right - rect.left;
        const int height = rect.bottom - rect.top;
        if (width <= 0 || height <= 0) return;

        HDC window_dc = GetDC(target);
        if (window_dc == nullptr) return;
        HDC mem_dc = CreateCompatibleDC(window_dc);
        HBITMAP bitmap = CreateCompatibleBitmap(window_dc, width, height);
        HGDIOBJ old = SelectObject(mem_dc, bitmap);
        BitBlt(mem_dc, 0, 0, width, height, window_dc, 0, 0, SRCCOPY);
        SelectObject(mem_dc, old);

        // Save to Pictures\AquaBedrock folder
        PWSTR pictures = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pictures))) {
            const auto dir = std::filesystem::path(pictures) / L"AquaBedrock";
            CoTaskMemFree(pictures);
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
            if (!ec) {
                SYSTEMTIME time{};
                GetLocalTime(&time);
                wchar_t filename[128]{};
                swprintf_s(filename, L"screenshot_%04d%02d%02d_%02d%02d%02d.bmp",
                    time.wYear, time.wMonth, time.wDay,
                    time.wHour, time.wMinute, time.wSecond);
                const auto path = dir / filename;

                BITMAPINFOHEADER info{};
                info.biSize = sizeof(info);
                info.biWidth = width;
                info.biHeight = -height; // top-down
                info.biPlanes = 1;
                info.biBitCount = 24;
                info.biCompression = BI_RGB;
                const DWORD row_bytes = ((width * 3 + 3) / 4) * 4;
                const DWORD data_size = row_bytes * static_cast<DWORD>(height);
                std::vector<std::uint8_t> pixels(data_size);
                GetDIBits(mem_dc, bitmap, 0, height, pixels.data(),
                          reinterpret_cast<BITMAPINFO*>(&info), DIB_RGB_COLORS);

                BITMAPFILEHEADER file_header{};
                file_header.bfType = 0x4D42; // 'BM'
                file_header.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
                file_header.bfSize = file_header.bfOffBits + data_size;

                std::ofstream out(path, std::ios::binary);
                if (out) {
                    out.write(reinterpret_cast<const char*>(&file_header), sizeof(file_header));
                    out.write(reinterpret_cast<const char*>(&info), sizeof(info));
                    out.write(reinterpret_cast<const char*>(pixels.data()), data_size);
                    screenshot_taken_ = true;
                    last_screenshot_time_ = Clock::now();
                }
            }
        } else {
            CoTaskMemFree(pictures);
        }
        DeleteObject(bitmap);
        DeleteDC(mem_dc);
        ReleaseDC(target, window_dc);
    }

    void sync_hud_modules(Clock::time_point now) {
        poll_present_helper();
        update_process_telemetry(now);
        update_power_telemetry(now);
        update_stopwatch(now);
        update_countdown(now);
        update_key_history();
        update_now_playing();
        SYSTEMTIME local_time{};
        GetLocalTime(&local_time);
        telemetry_.local_hour = static_cast<std::uint8_t>(local_time.wHour);
        telemetry_.local_minute = static_cast<std::uint8_t>(local_time.wMinute);
        telemetry_.local_second = static_cast<std::uint8_t>(local_time.wSecond);

        const auto* cps_setting = setting("hud.cps", "window-ms");
        const double cps_window_ms = cps_setting != nullptr && std::holds_alternative<double>(cps_setting->value)
            ? std::get<double>(cps_setting->value) : 1000.0;
        const auto window = std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double, std::milli>(cps_window_ms));
        prune_clicks(left_clicks_, now, std::chrono::milliseconds(2000));
        prune_clicks(right_clicks_, now, std::chrono::milliseconds(2000));
        const auto count_in_window = [now, window](const auto& clicks) {
            return static_cast<std::uint32_t>(std::count_if(clicks.begin(), clicks.end(),
                [now, window](Clock::time_point click) { return now - click <= window; }));
        };
        const double multiplier = cps_window_ms > 0.0 ? 1000.0 / cps_window_ms : 1.0;
        telemetry_.left_cps = static_cast<std::uint32_t>(
            std::lround(static_cast<double>(count_in_window(left_clicks_)) * multiplier));
        telemetry_.right_cps = static_cast<std::uint32_t>(
            std::lround(static_cast<double>(count_in_window(right_clicks_)) * multiplier));
        if (!overlay_mode_) {
            telemetry_.left_mouse_down =
                input_state_.is_mouse_button_down(aqua::input::MouseButton::left);
            telemetry_.right_mouse_down =
                input_state_.is_mouse_button_down(aqua::input::MouseButton::right);
        }

        for (const auto& module : modules_.modules()) {
            const auto* hold_mode = setting(module.id, "hold-mode");
            if (hold_mode != nullptr && std::holds_alternative<bool>(hold_mode->value))
                modules_.set_hold_keybind(module.id, std::get<bool>(hold_mode->value));
            gui_.hud_studio().set_enabled(module.id, module.enabled);
            gui_.hud_studio().set_visible(module.id, module.visible);
            const auto* scale_setting = setting(module.id, "scale");
            if (scale_setting != nullptr && std::holds_alternative<double>(scale_setting->value) &&
                gui_.screen() != aqua::ui::Screen::hud_editor) {
                gui_.hud_studio().set_scale(module.id, static_cast<float>(std::get<double>(scale_setting->value)));
            }
            const auto* opacity = setting(module.id, "opacity");
            if (opacity != nullptr && std::holds_alternative<double>(opacity->value))
                gui_.hud_studio().set_opacity(module.id, static_cast<float>(std::get<double>(opacity->value)));
            const auto* padding_x = setting(module.id, "padding-x");
            const auto* padding_y = setting(module.id, "padding-y");
            if (padding_x != nullptr && padding_y != nullptr &&
                std::holds_alternative<double>(padding_x->value) &&
                std::holds_alternative<double>(padding_y->value)) {
                gui_.hud_studio().set_padding(module.id,
                    static_cast<float>(std::get<double>(padding_x->value)),
                    static_cast<float>(std::get<double>(padding_y->value)));
            }
        }
        hud_modules_.update(modules_, telemetry_);
        for (const auto& descriptor : hud_modules_.modules()) {
            gui_.hud_studio().set_preview_text(
                descriptor.id, hud_modules_.display_text(descriptor.id), descriptor.simulated);
        }
    }

    bool has_visible_hud() const noexcept {
        for (const auto& element : gui_.hud_studio().elements()) {
            if (element.enabled && element.visible) return true;
        }
        return false;
    }

    bool module_bool_setting(std::string_view module_id, std::string_view setting_id,
                             bool fallback) const noexcept {
        const auto* descriptor = setting(module_id, setting_id);
        if (descriptor == nullptr) return fallback;
        const auto* value = std::get_if<bool>(&descriptor->value);
        return value == nullptr ? fallback : *value;
    }

    aqua::ui::Color module_color(std::string_view module_id) const noexcept {
        const auto* descriptor = setting(module_id, "color");
        if (descriptor == nullptr) return {255, 255, 255, 255};
        const auto* value = std::get_if<aqua::modules::ColorValue>(&descriptor->value);
        if (value == nullptr) return {255, 255, 255, 255};
        return {value->red, value->green, value->blue, value->alpha};
    }

    aqua::ui::Color module_background_color(std::string_view module_id) const noexcept {
        const auto* descriptor = setting(module_id, "background-color");
        if (descriptor == nullptr) return {0, 0, 0, 140};
        const auto* value = std::get_if<aqua::modules::ColorValue>(&descriptor->value);
        if (value == nullptr) return {0, 0, 0, 140};
        return {value->red, value->green, value->blue, value->alpha};
    }

    void draw_hud(aqua::ui::Viewport viewport) {
        const aqua::ui::HudBounds screen{0.0f, 0.0f, viewport.width, viewport.height};
        for (const auto& element : gui_.hud_studio().elements()) {
            if (!element.enabled || !element.visible) continue;
            constexpr float font_size = aqua::ui::ui_body_font_size;
            const float widget_scale = std::max(element.scale, 0.25f);
            const float opacity = std::clamp(element.opacity, 0.0f, 1.0f);
            const bool bg_enabled = module_bool_setting(element.id, "background-enabled", true);
            auto widget_color = module_color(element.id);
            widget_color.alpha = static_cast<std::uint8_t>(
                static_cast<float>(widget_color.alpha) * opacity);
            auto background_color = module_background_color(element.id);
            background_color.alpha = static_cast<std::uint8_t>(
                static_cast<float>(background_color.alpha) * opacity);

            if (element.id == "hud.keystrokes") {
                const bool show_mouse = module_bool_setting(element.id, "show-mouse", true);
                const bool show_cps = module_bool_setting(element.id, "show-cps", true);
                const bool show_space = module_bool_setting(element.id, "show-space", true);
                const float cap = 32.0f;
                const float gap = 4.0f;
                const float pad = 4.0f;
                const float grid_w = 3.0f * cap + 2.0f * gap;
                const float mouse_h = cap * 0.9f;
                const float space_h = cap * 0.78f;
                float grid_h = 2.0f * cap + gap;
                if (show_mouse) grid_h += gap + mouse_h;
                if (show_space) grid_h += gap + space_h;
                if (!gui_.hud_studio().set_content_size(
                        element.id, grid_w + 2.0f * pad, grid_h + 2.0f * pad,
                        viewport.width, viewport.height)) {
                    continue;
                }
                const auto bounds = aqua::ui::HudStudio::element_bounds(element, screen);
                const aqua::ui::Rect rect{bounds.x, bounds.y, bounds.width, bounds.height};
                if (bg_enabled) {
                    renderer_.fill_rounded_rect(rect, background_color, 6.0f * widget_scale);
                }

                const float s_cap = cap * widget_scale;
                const float s_gap = gap * widget_scale;
                const float left = rect.x + pad * widget_scale;
                float cursor_y = rect.y + pad * widget_scale;

                const auto draw_cap = [&](float x, float y, float w, float h,
                                          std::string_view label, std::string_view sublabel,
                                          bool pressed) {
                    const aqua::ui::Color cap_bg = pressed
                        ? aqua::ui::Color{255, 255, 255, static_cast<std::uint8_t>(255.0f * opacity)}
                        : aqua::ui::Color{0, 0, 0, static_cast<std::uint8_t>(
                              (bg_enabled ? 150.0f : 110.0f) * opacity)};
                    const aqua::ui::Color cap_fg = pressed
                        ? aqua::ui::Color{0, 0, 0, static_cast<std::uint8_t>(255.0f * opacity)}
                        : widget_color;
                    renderer_.fill_rounded_rect({x, y, w, h}, cap_bg, 6.0f * widget_scale);
                    const aqua::ui::TextStyle style{
                        std::max(sublabel.empty() ? 11.5f : 10.5f,
                                 aqua::ui::ui_min_font_size) * widget_scale,
                        cap_fg,
                        aqua::ui::TextWeight::semibold,
                        aqua::ui::ui_font_family
                    };
                    const auto m = renderer_.measure_text(label, style);
                    if (sublabel.empty()) {
                        renderer_.draw_text(
                            {x + (w - m.width) * 0.5f, y + (h - m.height) * 0.5f},
                            label, style);
                    } else {
                        const aqua::ui::TextStyle sub_style{
                            aqua::ui::ui_min_font_size * widget_scale,
                            cap_fg,
                            aqua::ui::TextWeight::regular,
                            aqua::ui::ui_font_family
                        };
                        const auto sm = renderer_.measure_text(sublabel, sub_style);
                        const float total_h = m.height + sm.height;
                        const float start_y = y + (h - total_h) * 0.5f;
                        renderer_.draw_text({x + (w - m.width) * 0.5f, start_y}, label, style);
                        renderer_.draw_text({x + (w - sm.width) * 0.5f, start_y + m.height},
                                            sublabel, sub_style);
                    }
                };

                draw_cap(left + s_cap + s_gap, cursor_y, s_cap, s_cap,
                         "W", {}, telemetry_.keys_down[0x57]);
                cursor_y += s_cap + s_gap;
                draw_cap(left, cursor_y, s_cap, s_cap, "A", {}, telemetry_.keys_down[0x41]);
                draw_cap(left + s_cap + s_gap, cursor_y, s_cap, s_cap, "S", {}, telemetry_.keys_down[0x53]);
                draw_cap(left + 2.0f * (s_cap + s_gap), cursor_y, s_cap, s_cap, "D", {}, telemetry_.keys_down[0x44]);
                cursor_y += s_cap + s_gap;

                if (show_mouse) {
                    const float s_mouse_h = mouse_h * widget_scale;
                    const float m_w = (grid_w * widget_scale - s_gap) * 0.5f;
                    const std::string l_cps = show_cps ? (std::to_string(telemetry_.left_cps) + " CPS") : std::string{};
                    const std::string r_cps = show_cps ? (std::to_string(telemetry_.right_cps) + " CPS") : std::string{};
                    draw_cap(left, cursor_y, m_w, s_mouse_h, "LMB", l_cps, telemetry_.left_mouse_down);
                    draw_cap(left + m_w + s_gap, cursor_y, m_w, s_mouse_h, "RMB", r_cps, telemetry_.right_mouse_down);
                    cursor_y += s_mouse_h + s_gap;
                }
                if (show_space) {
                    const float s_space_h = space_h * widget_scale;
                    draw_cap(left, cursor_y, grid_w * widget_scale, s_space_h,
                             "SPACE", {}, telemetry_.keys_down[0x20]);
                }
                continue;
            }

            // --- Custom Crosshair ---
            if (element.id == "hud.crosshair") {
                const auto* shape_setting = setting(element.id, "shape");
                const std::string shape = (shape_setting && std::holds_alternative<std::string>(shape_setting->value))
                    ? std::get<std::string>(shape_setting->value) : "cross";
                const auto* size_setting = setting(element.id, "crosshair-size");
                const float ch_size = (size_setting && std::holds_alternative<double>(size_setting->value))
                    ? static_cast<float>(std::get<double>(size_setting->value)) : 12.0f;
                const auto* gap_setting = setting(element.id, "gap");
                const float ch_gap = (gap_setting && std::holds_alternative<double>(gap_setting->value))
                    ? static_cast<float>(std::get<double>(gap_setting->value)) : 3.0f;
                const auto* thick_setting = setting(element.id, "thickness");
                const float ch_thick = (thick_setting && std::holds_alternative<double>(thick_setting->value))
                    ? static_cast<float>(std::get<double>(thick_setting->value)) : 2.0f;
                const bool outline = module_bool_setting(element.id, "outline-enabled", true);
                const auto* outline_color_setting = setting(element.id, "outline-color");
                aqua::ui::Color outline_color{0, 0, 0, 200};
                if (outline_color_setting) {
                    const auto* cv = std::get_if<aqua::modules::ColorValue>(&outline_color_setting->value);
                    if (cv) outline_color = {cv->red, cv->green, cv->blue, static_cast<std::uint8_t>(static_cast<float>(cv->alpha) * opacity)};
                }
                const auto* outline_thick_setting = setting(element.id, "outline-thickness");
                const float outline_thick = (outline_thick_setting && std::holds_alternative<double>(outline_thick_setting->value))
                    ? static_cast<float>(std::get<double>(outline_thick_setting->value)) : 1.0f;

                const float cx = viewport.width * 0.5f;
                const float cy = viewport.height * 0.5f;
                const float s = ch_size * widget_scale;
                const float g = ch_gap * widget_scale;
                const float t = ch_thick * widget_scale;
                const float ot = outline_thick * widget_scale;

                if (shape == "dot") {
                    const float dot_r = s * 0.5f;
                    if (outline) {
                        renderer_.fill_rounded_rect(
                            {cx - dot_r - ot, cy - dot_r - ot, (dot_r + ot) * 2.0f, (dot_r + ot) * 2.0f},
                            outline_color, dot_r + ot);
                    }
                    renderer_.fill_rounded_rect(
                        {cx - dot_r, cy - dot_r, dot_r * 2.0f, dot_r * 2.0f},
                        widget_color, dot_r);
                } else if (shape == "circle") {
                    if (outline) {
                        renderer_.stroke_rounded_rect(
                            {cx - s - ot * 0.5f, cy - s - ot * 0.5f, (s + ot * 0.5f) * 2.0f, (s + ot * 0.5f) * 2.0f},
                            outline_color, s + ot * 0.5f, t + ot);
                    }
                    renderer_.stroke_rounded_rect(
                        {cx - s, cy - s, s * 2.0f, s * 2.0f},
                        widget_color, s, t);
                } else { // cross
                    const auto draw_line = [&](float x1, float y1, float x2, float y2, aqua::ui::Color color, float thickness) {
                        renderer_.line({x1, y1}, {x2, y2}, color, thickness);
                    };
                    // Outline pass
                    if (outline) {
                        const float total_t = t + ot * 2.0f;
                        draw_line(cx - s, cy, cx - g, cy, outline_color, total_t);
                        draw_line(cx + g, cy, cx + s, cy, outline_color, total_t);
                        draw_line(cx, cy - s, cx, cy - g, outline_color, total_t);
                        draw_line(cx, cy + g, cx, cy + s, outline_color, total_t);
                    }
                    // Main crosshair
                    draw_line(cx - s, cy, cx - g, cy, widget_color, t);
                    draw_line(cx + g, cy, cx + s, cy, widget_color, t);
                    draw_line(cx, cy - s, cx, cy - g, widget_color, t);
                    draw_line(cx, cy + g, cx, cy + s, widget_color, t);
                }
                continue;
            }

            // --- Screenshot (flash indicator) ---
            if (element.id == "hud.screenshot") {
                // Show a brief "SCREENSHOT SAVED" text for 2 seconds
                if (screenshot_taken_) {
                    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                        Clock::now() - last_screenshot_time_);
                    if (elapsed.count() < 2000) {
                        const float alpha_fade = std::max(0.0f, 1.0f - static_cast<float>(elapsed.count()) / 2000.0f);
                        aqua::ui::Color flash_color = widget_color;
                        flash_color.alpha = static_cast<std::uint8_t>(255.0f * alpha_fade * opacity);
                        aqua::ui::TextStyle flash_style{
                            13.0f * widget_scale, flash_color,
                            aqua::ui::TextWeight::semibold, aqua::ui::ui_font_family
                        };
                        const auto bounds = aqua::ui::HudStudio::element_bounds(element, screen);
                        renderer_.draw_text({bounds.x + 8.0f, bounds.y + 6.0f},
                                            "SCREENSHOT SAVED", flash_style);
                    } else {
                        screenshot_taken_ = false;
                    }
                }
                continue;
            }

            // --- Custom Text / Image Label ---
            if (element.id == "hud.custom_label") {
                const auto* img_setting = setting(element.id, "image-path");
                const std::string img_path_str = (img_setting && std::holds_alternative<std::string>(img_setting->value))
                    ? std::get<std::string>(img_setting->value) : std::string{};
                if (!img_path_str.empty()) {
                    const std::filesystem::path img_path(img_path_str);
                    const auto* txt_setting = setting(element.id, "text");
                    const std::string txt_str = (txt_setting && std::holds_alternative<std::string>(txt_setting->value))
                        ? std::get<std::string>(txt_setting->value) : std::string{};
                    const float img_size = 40.0f;
                    aqua::ui::TextStyle text_style{
                        font_size, widget_color, aqua::ui::TextWeight::semibold, aqua::ui::ui_font_family
                    };
                    const auto metrics = txt_str.empty()
                        ? aqua::ui::TextMetrics{} : renderer_.measure_text(txt_str, text_style);
                    const float content_w = img_size + (txt_str.empty() ? 0.0f : 8.0f + metrics.width);
                    const float content_h = std::max(img_size, metrics.height);
                    const float base_w = content_w + 2.0f * element.padding_x;
                    const float base_h = content_h + 2.0f * element.padding_y;
                    if (!gui_.hud_studio().set_content_size(element.id, base_w, base_h,
                                                             viewport.width, viewport.height)) {
                        continue;
                    }
                    const auto bounds = aqua::ui::HudStudio::element_bounds(element, screen);
                    const aqua::ui::Rect rect{bounds.x, bounds.y, bounds.width, bounds.height};
                    if (bg_enabled) {
                        renderer_.fill_rounded_rect(rect, background_color, 6.0f * widget_scale);
                    }
                    const float pad_x = element.padding_x * widget_scale;
                    const float pad_y = element.padding_y * widget_scale;
                    const float s_img = img_size * widget_scale;
                    renderer_.draw_image_file(
                        img_path,
                        {rect.x + pad_x, rect.y + (rect.height - s_img) * 0.5f, s_img, s_img},
                        aqua::ui::ImageFit::contain, opacity);
                    if (!txt_str.empty()) {
                        text_style.size *= widget_scale;
                        renderer_.draw_text(
                            {rect.x + pad_x + s_img + 8.0f * widget_scale,
                             rect.y + (rect.height - metrics.height * widget_scale) * 0.5f},
                            txt_str, text_style);
                    }
                    continue;
                }
            }

            if (element.preview_text.empty()) continue;

            aqua::ui::TextStyle text_style{
                font_size,
                {},
                aqua::ui::TextWeight::semibold,
                aqua::ui::ui_font_family,
                std::max(1.0f, viewport.width / widget_scale - 2.0f * element.padding_x),
                std::max(1.0f, viewport.height / widget_scale - 2.0f * element.padding_y),
                true
            };
            const auto metrics = renderer_.measure_text(element.preview_text, text_style);
            if (metrics.width <= 0.0f || metrics.height <= 0.0f) continue;
            const float base_width = metrics.width + 2.0f * element.padding_x;
            const float base_height = metrics.height + 2.0f * element.padding_y;
            if (!gui_.hud_studio().set_content_size(element.id, base_width, base_height,
                                                     viewport.width, viewport.height)) continue;
            const auto bounds = aqua::ui::HudStudio::element_bounds(element, screen);
            const aqua::ui::Rect rect{bounds.x, bounds.y, bounds.width, bounds.height};
            if (bg_enabled) {
                renderer_.fill_rounded_rect(rect, background_color, 6.0f * widget_scale);
            }
            renderer_.push_clip(rect);
            text_style.size *= widget_scale;
            text_style.max_width *= widget_scale;
            text_style.max_height *= widget_scale;
            text_style.color = widget_color;
            const float baseline_y = rect.y + element.padding_y * widget_scale +
                metrics.baseline * widget_scale;
            renderer_.draw_text({rect.x + element.padding_x * widget_scale,
                                 baseline_y - metrics.baseline * widget_scale},
                                element.preview_text, text_style);
            renderer_.pop_clip();
        }
    }

    void recover_renderer() {
        resources_.unload_all(renderer_);
        renderer_.shutdown();
        std::string error;
        const bool initialized = overlay_mode_
            ? renderer_.initialize_composition(window_, static_cast<float>(GetDpiForWindow(window_)), error)
            : renderer_.initialize(window_, static_cast<float>(GetDpiForWindow(window_)), error);
        if (!initialized) {
            if (overlay_mode_) {
                shutdown_code_ = 2;
                startup_error_ = error;
                OutputDebugStringA(error.c_str());
            } else {
                MessageBoxA(window_, error.c_str(), "Aqua Bedrock renderer recovery",
                            MB_OK | MB_ICONERROR);
            }
            PostMessageW(window_, WM_CLOSE, 0, 0);
            return;
        }
        const auto report = resources_.load_all(renderer_, resource_root_);
        if (report.required_failures > 0) {
            MessageBoxW(window_, L"Aqua UI resources could not be restored after device recovery.",
                        L"Aqua Bedrock renderer recovery", MB_OK | MB_ICONERROR);
            PostMessageW(window_, WM_CLOSE, 0, 0);
        }
    }

    void sync_input_telemetry() noexcept {
        if (overlay_mode_) return;
        telemetry_.keys_down = input_state_.keys_down();
        telemetry_.keys_down[VK_SHIFT] =
            input_state_.is_key_down(VK_LSHIFT) || input_state_.is_key_down(VK_RSHIFT);
        telemetry_.keys_down[VK_CONTROL] =
            input_state_.is_key_down(VK_LCONTROL) || input_state_.is_key_down(VK_RCONTROL);
        telemetry_.keys_down[VK_MENU] =
            input_state_.is_key_down(VK_LMENU) || input_state_.is_key_down(VK_RMENU);
        telemetry_.left_mouse_down = input_state_.is_mouse_button_down(aqua::input::MouseButton::left);
        telemetry_.right_mouse_down = input_state_.is_mouse_button_down(aqua::input::MouseButton::right);
    }

    static std::uint32_t displayed_game_key(UINT key) noexcept {
        switch (key) {
        case VK_LSHIFT:
        case VK_RSHIFT: return VK_SHIFT;
        case VK_LCONTROL:
        case VK_RCONTROL: return VK_CONTROL;
        case 'W':
        case 'A':
        case 'S':
        case 'D':
        case VK_SPACE: return key;
        default: return 0;
        }
    }

    void update_game_input_focus(bool focused) noexcept {
        const bool was_focused = telemetry_.minecraft_foreground;
        telemetry_.minecraft_foreground =
            focused && target_window_ != nullptr && IsWindow(target_window_);
        if (was_focused && !telemetry_.minecraft_foreground) clear_game_input();
    }

    void update_game_keyboard(WPARAM message, const KBDLLHOOKSTRUCT& key) {
        if (!telemetry_.keyboard_input_hook_available ||
            (key.flags & (LLKHF_INJECTED | LLKHF_LOWER_IL_INJECTED)) != 0) {
            return;
        }
        const HWND foreground = GetForegroundWindow();
        const bool emote_key_down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        const bool emote_key_up = message == WM_KEYUP || message == WM_SYSKEYUP;
        if (key.vkCode == static_cast<DWORD>(gui_.emote_wheel_key()) &&
            (emote_key_down || emote_key_up) &&
            (foreground == target_window_ || foreground == window_) &&
            !gui_.target_visible() && !gui_.capturing_keybind()) {
            if (emote_key_down && !emote_key_was_down_) {
                emote_key_was_down_ = true;
                if (!emote_wheel_.is_open()) {
                    open_emote_wheel();
                } else if (!gui_.emote_wheel_hold_to_open()) {
                    close_emote_wheel(true);
                }
            } else if (emote_key_up && emote_key_was_down_) {
                emote_key_was_down_ = false;
                if (emote_wheel_.is_open() && gui_.emote_wheel_hold_to_open()) {
                    close_emote_wheel(true);
                }
            }
        }
        if (foreground != target_window_) return;
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        const bool up = message == WM_KEYUP || message == WM_SYSKEYUP;
        if (!down && !up) return;
        // Record for key history module (before display-key filter)
        if (down && key.vkCode <= 0xFF) {
            record_key_press(static_cast<std::uint8_t>(key.vkCode));
        }
        telemetry_.minecraft_foreground = true;
        const auto displayed_key = displayed_game_key(key.vkCode);
        if (displayed_key == 0 || displayed_key >= telemetry_.keys_down.size()) return;
        telemetry_.keys_down[displayed_key] = down;
    }

    void update_game_mouse(WPARAM message, const MSLLHOOKSTRUCT& mouse) {
        if (!telemetry_.mouse_input_hook_available ||
            GetForegroundWindow() != target_window_ ||
            (mouse.flags & LLMHF_INJECTED) != 0) {
            return;
        }
        telemetry_.minecraft_foreground = true;
        bool* button_state = nullptr;
        std::deque<Clock::time_point>* clicks = nullptr;
        bool pressed = false;
        switch (message) {
        case WM_LBUTTONDOWN:
            button_state = &telemetry_.left_mouse_down;
            clicks = &left_clicks_;
            pressed = true;
            break;
        case WM_LBUTTONUP:
            button_state = &telemetry_.left_mouse_down;
            break;
        case WM_RBUTTONDOWN:
            button_state = &telemetry_.right_mouse_down;
            clicks = &right_clicks_;
            pressed = true;
            break;
        case WM_RBUTTONUP:
            button_state = &telemetry_.right_mouse_down;
            break;
        case WM_MBUTTONDOWN:
            button_state = &telemetry_.middle_mouse_down;
            pressed = true;
            break;
        case WM_MBUTTONUP:
            button_state = &telemetry_.middle_mouse_down;
            break;
        default:
            return;
        }
        if (button_state == nullptr) return;
        if (pressed && !*button_state && clicks != nullptr) record_click(*clicks);
        *button_state = pressed;
    }

    void clear_game_input() noexcept {
        telemetry_.keys_down.fill(false);
        telemetry_.left_mouse_down = false;
        telemetry_.right_mouse_down = false;
        telemetry_.middle_mouse_down = false;
        left_clicks_.clear();
        right_clicks_.clear();
        telemetry_.left_cps = 0;
        telemetry_.right_cps = 0;
    }

    static LRESULT CALLBACK keyboard_hook_proc(int code, WPARAM message, LPARAM data) {
        auto* app = active_input_app_;
        if (code >= 0 && app != nullptr && data != 0) {
            app->update_game_keyboard(
                message, *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data));
        }
        return CallNextHookEx(app == nullptr ? nullptr : app->keyboard_hook_,
                              code, message, data);
    }

    static LRESULT CALLBACK mouse_hook_proc(int code, WPARAM message, LPARAM data) {
        auto* app = active_input_app_;
        if (code >= 0 && app != nullptr && data != 0) {
            app->update_game_mouse(
                message, *reinterpret_cast<const MSLLHOOKSTRUCT*>(data));
        }
        return CallNextHookEx(app == nullptr ? nullptr : app->mouse_hook_,
                              code, message, data);
    }

    void release_mouse_inputs() {
        for (const auto button : {aqua::input::MouseButton::left, aqua::input::MouseButton::right}) {
            if (input_state_.release_mouse_button(button)) {
                aqua::input::Event event{};
                event.type = aqua::input::EventType::pointer_up;
                event.button = button;
                event.x = std::numeric_limits<float>::quiet_NaN();
                event.y = std::numeric_limits<float>::quiet_NaN();
                dispatch_gui_event(event);
            }
        }
        sync_input_telemetry();
        if (GetCapture() == window_) ReleaseCapture();
    }

    void release_all_inputs() {
        const auto held_keys = input_state_.keys_down();
        for (std::size_t key = 0; key < held_keys.size(); ++key) {
            if (!held_keys[key]) continue;
            aqua::input::Event event{};
            event.type = aqua::input::EventType::key_up;
            event.key_code = static_cast<std::uint32_t>(key);
            dispatch_gui_event(event);
        }
        release_mouse_inputs();
        input_state_.release_all();
        sync_input_telemetry();
        for (const auto& module : modules_.modules()) {
            if (module.hold_keybind) {
                modules_.set_enabled(module.id, false);
                gui_.hud_studio().set_enabled(module.id, false);
            }
        }
    }

    void save_config() {
        const auto result = config_.save(modules_, gui_);
        if (!result.ok) {
            if (overlay_mode_) OutputDebugStringA(result.message.c_str());
            else MessageBoxA(window_, result.message.c_str(), "Aqua Bedrock configuration",
                             MB_OK | MB_ICONWARNING);
        }
    }

    void save_profile() {
        std::error_code directory_error;
        std::filesystem::create_directories(profile_directory_, directory_error);
        if (directory_error) {
            const auto message = "Unable to create the profiles directory: " +
                                 directory_error.message();
            MessageBoxA(window_, message.c_str(), "Aqua Bedrock profiles", MB_OK | MB_ICONWARNING);
            return;
        }

        constexpr wchar_t profile_filter[] =
            L"Aqua profile (*.aqua-profile)\0*.aqua-profile\0All files (*.*)\0*.*\0\0";
        std::array<wchar_t, 32768> selected_file{};
        constexpr std::wstring_view default_name = L"profile.aqua-profile";
        std::copy(default_name.begin(), default_name.end(), selected_file.begin());
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = window_;
        dialog.lpstrFilter = profile_filter;
        dialog.nFilterIndex = 1;
        dialog.lpstrFile = selected_file.data();
        dialog.nMaxFile = static_cast<DWORD>(selected_file.size());
        dialog.lpstrInitialDir = profile_directory_.c_str();
        dialog.lpstrDefExt = L"aqua-profile";
        dialog.lpstrTitle = L"Save Aqua profile";
        dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                       OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY;
        if (!GetSaveFileNameW(&dialog)) {
            const DWORD dialog_error = CommDlgExtendedError();
            if (dialog_error != 0) {
                const auto message = "The profile save dialog failed (Windows error " +
                                     std::to_string(dialog_error) + ").";
                MessageBoxA(window_, message.c_str(), "Aqua Bedrock profiles",
                            MB_OK | MB_ICONWARNING);
            }
            return;
        }

        const aqua::harness::ConfigStore profile(selected_file.data());
        const auto result = profile.save(modules_, gui_);
        MessageBoxA(window_, result.message.c_str(), "Aqua Bedrock profiles",
                    MB_OK | (result.ok ? MB_ICONINFORMATION : MB_ICONWARNING));
    }

    void load_profile() {
        std::error_code directory_error;
        std::filesystem::create_directories(profile_directory_, directory_error);
        if (directory_error) {
            const auto message = "Unable to access the profiles directory: " +
                                 directory_error.message();
            MessageBoxA(window_, message.c_str(), "Aqua Bedrock profiles", MB_OK | MB_ICONWARNING);
            return;
        }

        constexpr wchar_t profile_filter[] =
            L"Aqua profile (*.aqua-profile)\0*.aqua-profile\0All files (*.*)\0*.*\0\0";
        std::array<wchar_t, 32768> selected_file{};
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = window_;
        dialog.lpstrFilter = profile_filter;
        dialog.nFilterIndex = 1;
        dialog.lpstrFile = selected_file.data();
        dialog.nMaxFile = static_cast<DWORD>(selected_file.size());
        dialog.lpstrInitialDir = profile_directory_.c_str();
        dialog.lpstrTitle = L"Load Aqua profile";
        dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
                       OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
        if (!GetOpenFileNameW(&dialog)) {
            const DWORD dialog_error = CommDlgExtendedError();
            if (dialog_error != 0) {
                const auto message = "The profile load dialog failed (Windows error " +
                                     std::to_string(dialog_error) + ").";
                MessageBoxA(window_, message.c_str(), "Aqua Bedrock profiles",
                            MB_OK | MB_ICONWARNING);
            }
            return;
        }

        const aqua::harness::ConfigStore profile(selected_file.data());
        const auto result = profile.load(modules_, gui_);
        MessageBoxA(window_, result.message.c_str(), "Aqua Bedrock profiles",
                    MB_OK | (result.ok ? MB_ICONINFORMATION : MB_ICONWARNING));
    }

    inline static HarnessApp* active_input_app_{};
    HHOOK keyboard_hook_{};
    HHOOK mouse_hook_{};
    HWND window_{};
    HWND target_window_{};
    bool state_ready_{};
    bool tracking_mouse_{};
    bool overlay_mode_{};
    bool overlay_visible_{};
    bool render_timer_running_{};
    bool overlay_toggle_key_down_{};
    bool emote_key_was_down_{};
    bool wheel_restore_focus_{};
    std::array<bool, 8> emote_number_was_down_{};
    std::array<bool, 2> emote_page_key_was_down_{};
    int shutdown_code_{};
    RECT last_target_bounds_{};
    UINT pixel_width_{};
    UINT pixel_height_{};
    std::uint16_t pending_high_surrogate_{};
    DWORD target_process_id_{};
    HANDLE game_query_process_{};
    HANDLE present_helper_process_{};
    HANDLE present_helper_mapping_{};
    aqua::telemetry::PresentTelemetryIpc* present_helper_ipc_{};
    HANDLE game_memory_process_{};
    std::uint64_t previous_process_kernel_{};
    std::uint64_t previous_process_user_{};
    std::uint64_t previous_system_idle_{};
    std::uint64_t previous_system_kernel_{};
    std::uint64_t previous_system_user_{};
    bool last_process_times_valid_{};
    bool last_system_times_valid_{};
    bool present_helper_elevation_requested_{};
    LONG last_present_ipc_sequence_{-1};
    Clock::time_point last_present_ipc_update_{};
    std::string startup_error_;
    std::string resource_root_;
    std::wstring present_helper_mapping_name_;
    aqua::modules::ModuleRegistry modules_;
    aqua::modules::HudModuleRegistry hud_modules_;
    aqua::modules::HarnessTelemetry telemetry_;
    aqua::input::InputState input_state_;
    aqua::ui::ClickGui gui_;
    aqua::emotes::EmoteWheel emote_wheel_;
    aqua::emotes::UnsupportedEmoteTrigger emote_trigger_;
    aqua::emotes::LocalLoopbackEmoteBroadcast emote_broadcast_;
    aqua::ui::Win32Renderer renderer_;
    aqua::ui::ResourceCatalog resources_;
    aqua::harness::ConfigStore config_;
    std::filesystem::path profile_directory_;
    std::filesystem::path emote_catalog_path_;
    std::deque<Clock::time_point> left_clicks_;
    std::deque<Clock::time_point> right_clicks_;
    Clock::time_point last_frame_;
    Clock::time_point last_process_sample_{};
    Clock::time_point last_process_cpu_sample_{};
    Clock::time_point last_power_sample_{};

    // Stopwatch state
    bool stopwatch_running_{};
    Clock::time_point stopwatch_start_{};
    std::chrono::milliseconds stopwatch_accumulated_{};

    // Countdown state
    bool countdown_running_{};
    Clock::time_point countdown_start_{};
    std::chrono::milliseconds countdown_duration_{};
    std::chrono::milliseconds countdown_elapsed_{};

    // Key history
    std::deque<aqua::modules::HarnessTelemetry::KeyEvent> key_history_buffer_;

    // Now Playing
    aqua::harness::NowPlayingMonitor now_playing_;

    // Screenshot flash
    Clock::time_point last_screenshot_time_{};
    bool screenshot_taken_{};
};

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* app = reinterpret_cast<HarnessApp*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        app = static_cast<HarnessApp*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        app->attach_window(window);
    }
    if (app != nullptr) return app->handle_message(message, wparam, lparam);
    return DefWindowProcW(window, message, wparam, lparam);
}

}

int run_standalone(HINSTANCE instance, int show_command) {
    std::filesystem::path config_path;
    std::string error;
    if (!local_config_path(config_path, error)) {
        MessageBoxA(nullptr, error.c_str(), "Aqua Bedrock harness", MB_OK | MB_ICONERROR);
        return 1;
    }

    HarnessApp app(std::move(config_path));
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hbrBackground = nullptr;
    window_class.lpszClassName = window_class_name;
    if (RegisterClassExW(&window_class) == 0) {
        MessageBoxW(nullptr, L"Unable to register the standalone harness window.",
                    L"Aqua Bedrock harness", MB_OK | MB_ICONERROR);
        return 1;
    }

    RECT bounds{0, 0, 1280, 720};
    const DWORD style = WS_OVERLAPPEDWINDOW;
    AdjustWindowRectExForDpi(&bounds, style, FALSE, 0, 96);
    HWND window = CreateWindowExW(0, window_class_name, window_title, style,
                                  CW_USEDEFAULT, CW_USEDEFAULT,
                                  bounds.right - bounds.left, bounds.bottom - bounds.top,
                                  nullptr, nullptr, instance, &app);
    if (window == nullptr) {
        MessageBoxW(nullptr, L"Unable to create the standalone harness window.",
                    L"Aqua Bedrock harness", MB_OK | MB_ICONERROR);
        return 1;
    }
    if (!app.initialize(window)) {
        DestroyWindow(window);
        return 1;
    }
    ShowWindow(window, show_command);
    UpdateWindow(window);

    HANDLE frame_timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002, TIMER_ALL_ACCESS);
    if (frame_timer == nullptr) frame_timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    HANDLE master_visibility_event = OpenEventW(
        SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE, L"AquaBedrockMasterVisibility");
    bool master_overlay_visible = true;
    auto next_frame = Clock::now();
    MSG message{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!running) break;

        if (master_visibility_event != nullptr &&
            WaitForSingleObject(master_visibility_event, 0) == WAIT_OBJECT_0) {
            master_overlay_visible = !master_overlay_visible;
            ShowWindow(window, master_overlay_visible ? SW_SHOW : SW_HIDE);
            UpdateWindow(window);
            ResetEvent(master_visibility_event);
        }

        const auto frame_limit = app.gui_frame_limit();
        if (frame_limit > 0 && !app.gui_vsync_enabled()) {
            const auto now = Clock::now();
            if (now < next_frame) {
                const auto remaining = next_frame - now;
                const auto timeout_ms = static_cast<DWORD>(std::max<std::int64_t>(
                    1, std::chrono::duration_cast<std::chrono::milliseconds>(remaining).count()));
                if (frame_timer != nullptr) {
                    const auto due_100ns = std::chrono::duration_cast<
                        std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>>(remaining).count();
                    LARGE_INTEGER due{};
                    due.QuadPart = -std::max<LONGLONG>(1, due_100ns);
                    if (!SetWaitableTimer(frame_timer, &due, 0, nullptr, nullptr, FALSE)) {
                        const DWORD error = GetLastError();
                        const auto message_text = "The high-resolution frame timer failed (Windows error " +
                            std::to_string(error) + "); falling back to the standard message timer.";
                        OutputDebugStringA(message_text.c_str());
                        CloseHandle(frame_timer);
                        frame_timer = nullptr;
                    }
                }
                HANDLE timers[]{frame_timer};
                const DWORD wait_result = frame_timer != nullptr
                    ? MsgWaitForMultipleObjectsEx(1, timers, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE)
                    : MsgWaitForMultipleObjectsEx(0, nullptr, timeout_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                if ((frame_timer != nullptr && wait_result == WAIT_OBJECT_0 + 1) ||
                    (frame_timer == nullptr && wait_result == WAIT_OBJECT_0)) {
                    continue;
                }
                if ((frame_timer != nullptr && wait_result != WAIT_OBJECT_0) ||
                    (frame_timer == nullptr && wait_result != WAIT_TIMEOUT)) {
                    const auto error_text = "Waiting for the next harness frame failed (Windows result " +
                        std::to_string(wait_result) + ").";
                    MessageBoxA(window, error_text.c_str(), "Aqua Bedrock frame pacing",
                                MB_OK | MB_ICONERROR);
                    running = false;
                    break;
                }
            }
        }

        const auto frame_started = Clock::now();
        app.frame();
        const auto active_limit = app.gui_frame_limit();
        next_frame = active_limit > 0 && !app.gui_vsync_enabled()
            ? frame_started + std::chrono::duration_cast<Clock::duration>(
                  std::chrono::duration<double>(1.0 / static_cast<double>(active_limit)))
            : Clock::now();
    }
    if (frame_timer != nullptr) CloseHandle(frame_timer);
    if (master_visibility_event != nullptr) CloseHandle(master_visibility_event);
    return static_cast<int>(message.wParam);
}

struct OverlayArguments {
    bool requested{};
    DWORD game_pid{};
    DWORD parent_pid{};
    std::uintptr_t game_window_handle{};
    std::wstring game_image_path;
    std::wstring package_family;
    std::wstring package_name;
    std::wstring package_version;
    std::wstring parent_image_path;
    std::string error;
};

bool parse_process_id(std::wstring_view value, DWORD& process_id) {
    if (value.empty()) return false;
    const std::wstring input(value);
    wchar_t* end = nullptr;
    const unsigned long parsed = std::wcstoul(input.c_str(), &end, 10);
    if (end == nullptr || *end != L'\0' || parsed == 0 || parsed > MAXDWORD) return false;
    process_id = static_cast<DWORD>(parsed);
    return true;
}

bool parse_window_handle(std::wstring_view value, std::uintptr_t& window_handle) {
    if (value.empty()) return false;
    const std::wstring input(value);
    wchar_t* end = nullptr;
    const unsigned long long parsed = std::wcstoull(input.c_str(), &end, 10);
    if (end == nullptr || *end != L'\0') return false;
    const auto converted = static_cast<std::uintptr_t>(parsed);
    if (static_cast<unsigned long long>(converted) != parsed) return false;
    window_handle = converted;
    return true;
}

OverlayArguments parse_overlay_arguments() {
    OverlayArguments arguments;
    int count = 0;
    LPWSTR* values = CommandLineToArgvW(GetCommandLineW(), &count);
    if (values == nullptr) {
        arguments.error = "Unable to parse the overlay host command line.";
        return arguments;
    }

    for (int index = 1; index < count; ++index) {
        const std::wstring_view argument(values[index]);
        if (argument == L"--overlay") {
            arguments.requested = true;
        } else if (argument == L"--pid" && index + 1 < count) {
            if (!parse_process_id(values[++index], arguments.game_pid))
                arguments.error = "The game process ID is invalid.";
        } else if (argument == L"--hwnd" && index + 1 < count) {
            if (!parse_window_handle(values[++index], arguments.game_window_handle))
                arguments.error = "The game window handle is invalid.";
        } else if (argument == L"--parent-pid" && index + 1 < count) {
            if (!parse_process_id(values[++index], arguments.parent_pid))
                arguments.error = "The launcher process ID is invalid.";
        } else if (argument == L"--image" && index + 1 < count) {
            arguments.game_image_path = values[++index];
        } else if (argument == L"--package-family" && index + 1 < count) {
            arguments.package_family = values[++index];
        } else if (argument == L"--package-name" && index + 1 < count) {
            arguments.package_name = values[++index];
        } else if (argument == L"--package-version" && index + 1 < count) {
            arguments.package_version = values[++index];
        } else if (argument == L"--parent-image" && index + 1 < count) {
            arguments.parent_image_path = values[++index];
        }
    }
    LocalFree(values);
    if (arguments.requested && arguments.error.empty() &&
        (arguments.game_pid == 0 || arguments.parent_pid == 0 ||
         arguments.game_image_path.empty() || arguments.package_family.empty() ||
         arguments.package_name.empty() || arguments.package_version.empty() ||
         arguments.parent_image_path.empty())) {
        arguments.error = "The overlay host is missing its validated process identity arguments.";
    }
    return arguments;
}

std::wstring module_path() {
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return {};
    path.resize(length);
    return path;
}

int overlay_error(const std::string& message) {
    const std::string line = "ERROR:" + message + "\r\n";
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (output != nullptr && output != INVALID_HANDLE_VALUE) {
        DWORD written{};
        WriteFile(output, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    }
    return 2;
}

void emit_overlay_status(std::string_view status) {
    std::string line(status);
    line += "\r\n";
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (output != nullptr && output != INVALID_HANDLE_VALUE) {
        DWORD written{};
        WriteFile(output, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    }
}

int run_companion_overlay(HINSTANCE instance, const OverlayArguments& arguments) {
    if (!arguments.error.empty()) return overlay_error(arguments.error);
    std::string error;
    if (!aqua::harness::overlay::process_gdk_package_matches(
            arguments.game_pid, arguments.game_image_path, arguments.package_family,
            arguments.package_name, arguments.package_version, error)) {
        return overlay_error(error);
    }
    if (!aqua::harness::overlay::process_image_matches(
            arguments.parent_pid, arguments.parent_image_path, error)) {
        return overlay_error("Launcher process identity check failed: " + error);
    }

    HANDLE game_process = OpenProcess(
        SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, arguments.game_pid);
    if (game_process == nullptr) {
        return overlay_error("Unable to monitor the validated Minecraft process (Windows error " +
                             std::to_string(GetLastError()) + ").");
    }
    HANDLE parent_process = OpenProcess(
        SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, arguments.parent_pid);
    if (parent_process == nullptr) {
        const auto open_error = GetLastError();
        CloseHandle(game_process);
        return overlay_error("Unable to monitor the Aqua launcher process (Windows error " +
                             std::to_string(open_error) + ").");
    }

    const std::wstring mutex_name =
        L"Local\\AquaBedrockOverlay-" + std::to_wstring(arguments.game_pid);
    SetLastError(ERROR_SUCCESS);
    HANDLE overlay_mutex = CreateMutexW(nullptr, TRUE, mutex_name.c_str());
    if (overlay_mutex == nullptr || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (overlay_mutex != nullptr) CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error("An Aqua overlay host is already attached to this game process.");
    }

    HWND game_window = reinterpret_cast<HWND>(arguments.game_window_handle);
    if (game_window != nullptr &&
        !aqua::harness::overlay::is_visible_top_level_window_for_process(
            game_window, arguments.game_pid)) {
        error = "The launcher-provided Minecraft window handle is not a visible top-level window for the validated game process.";
    }
    const ULONGLONG discovery_deadline = GetTickCount64() + 30000;
    emit_overlay_status("WAITING_FOR_GAME_WINDOW");
    while (game_window == nullptr && GetTickCount64() < discovery_deadline) {
        if (!error.empty()) break;
        if (WaitForSingleObject(game_process, 0) == WAIT_OBJECT_0) {
            error = "Minecraft exited before its visible game window appeared.";
            break;
        }
        if (WaitForSingleObject(parent_process, 0) == WAIT_OBJECT_0) {
            error = "The Aqua launcher exited before the overlay attached.";
            break;
        }
        game_window = aqua::harness::overlay::find_visible_window(arguments.game_pid);
        if (game_window != nullptr) break;
        Sleep(100);
    }
    if (game_window == nullptr) {
        if (error.empty()) error = "No visible top-level window for the validated Minecraft process appeared within 30 seconds.";
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error(error);
    }
    if (WaitForSingleObject(game_process, 0) == WAIT_OBJECT_0 ||
        WaitForSingleObject(parent_process, 0) == WAIT_OBJECT_0) {
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error("Aqua or Minecraft exited while the overlay window was being discovered.");
    }

    std::filesystem::path config_path;
    if (!local_config_path(config_path, error)) {
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error(error);
    }

    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_HREDRAW | CS_VREDRAW;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = instance;
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hbrBackground = nullptr;
    window_class.lpszClassName = overlay_window_class_name;
    if (RegisterClassExW(&window_class) == 0) {
        const auto register_error = GetLastError();
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error("Unable to register the Aqua companion overlay window (Windows error " +
                             std::to_string(register_error) + ").");
    }

    HarnessApp app(std::move(config_path), true);
    app.set_overlay_target(game_window);
    RECT bounds{};
    if (!aqua::harness::overlay::client_bounds(game_window, bounds)) {
        UnregisterClassW(overlay_window_class_name, instance);
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error("Unable to query Minecraft's client window bounds.");
    }
    const DWORD extended_style = WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                                 WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP;
    HWND window = CreateWindowExW(
        extended_style, overlay_window_class_name, L"Aqua Bedrock companion overlay",
        WS_POPUP, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
        nullptr, nullptr, instance, &app);
    if (window == nullptr) {
        const auto create_error = GetLastError();
        UnregisterClassW(overlay_window_class_name, instance);
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error("Unable to create the transparent Aqua overlay window (Windows error " +
                             std::to_string(create_error) + ").");
    }
    if (!SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA)) {
        const auto layered_error = GetLastError();
        DestroyWindow(window);
        UnregisterClassW(overlay_window_class_name, instance);
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error("Unable to enable click-through for the Aqua overlay window (Windows error " +
                             std::to_string(layered_error) + ").");
    }

    if (!app.initialize(window)) {
        error = app.startup_error();
        DestroyWindow(window);
        UnregisterClassW(overlay_window_class_name, instance);
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error(error.empty() ? "Aqua overlay initialization failed." : error);
    }
    app.install_game_input_hooks();
    ShowWindow(window, SW_SHOWNOACTIVATE);
    if (SetTimer(window, overlay_tracking_timer, overlay_tracking_interval_ms, nullptr) == 0) {
        error = "Windows could not create the Aqua overlay window-tracking timer.";
        DestroyWindow(window);
        UnregisterClassW(overlay_window_class_name, instance);
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error(error);
    }
    SetForegroundWindow(game_window);
    for (int attempt = 0; attempt < 20; ++attempt) {
        app.update_overlay_window();
        if (IsWindowVisible(window)) break;
        Sleep(100);
    }
    if (!IsWindowVisible(window) || app.shutdown_code() != 0) {
        if (!app.startup_error().empty()) error = app.startup_error();
        else error = "Windows did not make the Minecraft window foreground, so the overlay could not attach visibly.";
        app.request_shutdown();
        DestroyWindow(window);
        UnregisterClassW(overlay_window_class_name, instance);
        ReleaseMutex(overlay_mutex);
        CloseHandle(overlay_mutex);
        CloseHandle(parent_process);
        CloseHandle(game_process);
        return overlay_error(error);
    }

    emit_overlay_status("READY:" + std::to_string(reinterpret_cast<std::uintptr_t>(window)));
    MSG message{};
    bool running = true;
    HANDLE observed_processes[]{game_process, parent_process};
    while (running) {
        const DWORD wait_result = MsgWaitForMultipleObjectsEx(
            2, observed_processes, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (wait_result == WAIT_OBJECT_0 || wait_result == WAIT_OBJECT_0 + 1) {
            app.request_shutdown();
        } else if (wait_result == WAIT_OBJECT_0 + 2) {
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) {
                    running = false;
                    break;
                }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        } else if (wait_result == WAIT_FAILED) {
            OutputDebugStringA("Aqua overlay process wait failed; shutting down.\n");
            app.request_shutdown();
            running = false;
        }
    }

    UnregisterClassW(overlay_window_class_name, instance);
    ReleaseMutex(overlay_mutex);
    CloseHandle(overlay_mutex);
    CloseHandle(parent_process);
    CloseHandle(game_process);
    return app.shutdown_code() == 0 ? static_cast<int>(message.wParam) : app.shutdown_code();
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_command) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT com_status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com_status)) {
        const auto arguments = parse_overlay_arguments();
        if (arguments.requested) return overlay_error("COM initialization failed; DirectComposition cannot start.");
        MessageBoxW(nullptr, L"COM initialization failed; the native renderer cannot start.",
                    L"Aqua Bedrock harness", MB_OK | MB_ICONERROR);
        return 1;
    }
    ComApartment com_apartment;

    const auto arguments = parse_overlay_arguments();
    if (arguments.requested) return run_companion_overlay(instance, arguments);
    return run_standalone(instance, show_command);
}
