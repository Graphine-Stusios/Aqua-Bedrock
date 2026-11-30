#include "config_store.hpp"
#include "harness_state.hpp"

#include "aqua/win32_renderer.hpp"

#include <Windows.h>
#include <KnownFolders.h>
#include <ShlObj.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr wchar_t window_class_name[] = L"AquaBedrockStandaloneHarness";
constexpr wchar_t window_title[] = L"Aqua Bedrock | Standalone UI Harness (not Minecraft)";
constexpr aqua::ui::Color clear_color{20, 20, 23, 255};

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
    explicit HarnessApp(std::filesystem::path config_path)
        : config_(std::move(config_path)), started_(Clock::now()), last_frame_(started_) {
        state_ready_ = aqua::harness::register_harness_modules(
            modules_, hud_modules_, gui_.hud_studio(), startup_error_);
        if (state_ready_) {
            const auto result = config_.load(modules_, gui_);
            if (!result.ok && result.file_found) startup_error_ = result.message;
        }
    }

    ~HarnessApp() {
        resources_.unload_all(renderer_);
        renderer_.shutdown();
    }

    bool initialize(HWND window) {
        if (!state_ready_) {
            MessageBoxA(window, startup_error_.empty() ? "Harness module registration failed."
                                                       : startup_error_.c_str(),
                        "Aqua Bedrock harness", MB_OK | MB_ICONERROR);
            return false;
        }
        if (!startup_error_.empty()) {
            MessageBoxA(window, startup_error_.c_str(), "Aqua Bedrock harness", MB_OK | MB_ICONWARNING);
            startup_error_.clear();
        }

        std::string error;
        if (!renderer_.initialize(window, static_cast<float>(GetDpiForWindow(window)), error)) {
            MessageBoxA(window, error.c_str(), "Aqua Bedrock renderer", MB_OK | MB_ICONERROR);
            return false;
        }
        window_ = window;
        const auto directory = executable_directory();
        if (directory.empty()) {
            MessageBoxW(window, L"Unable to locate the harness executable directory.",
                        L"Aqua Bedrock resources", MB_OK | MB_ICONERROR);
            return false;
        }
        resource_root_ = path_utf8(directory / L"resources");
        const auto report = resources_.load_all(renderer_, resource_root_);
        if (report.required_failures > 0) {
            error = "A required Aqua UI resource could not be loaded.";
            MessageBoxA(window, error.c_str(), "Aqua Bedrock resources", MB_OK | MB_ICONERROR);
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
        return true;
    }

    LRESULT handle_message(UINT message, WPARAM wparam, LPARAM lparam) {
        switch (message) {
        case WM_SIZE:
            pixel_width_ = LOWORD(lparam);
            pixel_height_ = HIWORD(lparam);
            if (renderer_.ready() && pixel_width_ > 0 && pixel_height_ > 0 &&
                !renderer_.resize(pixel_width_, pixel_height_, static_cast<float>(GetDpiForWindow(window_)))) {
                recover_renderer();
            }
            return 0;
        case WM_DPICHANGED: {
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
            SetCapture(window_);
            left_mouse_down_ = true;
            record_click(left_clicks_);
            send_pointer(aqua::input::EventType::pointer_down, aqua::input::MouseButton::left,
                         GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            return 0;
        case WM_RBUTTONDOWN:
            SetCapture(window_);
            right_mouse_down_ = true;
            record_click(right_clicks_);
            send_pointer(aqua::input::EventType::pointer_down, aqua::input::MouseButton::right,
                         GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            return 0;
        case WM_LBUTTONUP:
            left_mouse_down_ = false;
            send_pointer(aqua::input::EventType::pointer_up, aqua::input::MouseButton::left,
                         GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            if (!right_mouse_down_ && GetCapture() == window_) ReleaseCapture();
            return 0;
        case WM_RBUTTONUP:
            right_mouse_down_ = false;
            send_pointer(aqua::input::EventType::pointer_up, aqua::input::MouseButton::right,
                         GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            if (!left_mouse_down_ && GetCapture() == window_) ReleaseCapture();
            return 0;
        case WM_MOUSEWHEEL: {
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
            key_down(static_cast<std::uint32_t>(wparam), (static_cast<std::uint64_t>(lparam) & (1ULL << 30)) != 0);
            return 0;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            key_up(static_cast<std::uint32_t>(wparam));
            return 0;
        case WM_CHAR:
            text_input(static_cast<wchar_t>(wparam));
            return 0;
        case WM_KILLFOCUS:
            release_all_inputs();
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
        if (!renderer_.ready() || pixel_width_ == 0 || pixel_height_ == 0 || IsIconic(window_)) return;
        const auto now = Clock::now();
        const float delta = std::clamp(std::chrono::duration<float>(now - last_frame_).count(), 0.0f, 0.25f);
        last_frame_ = now;
        if (delta > 0.0001f) {
            const double instantaneous_fps = 1.0 / static_cast<double>(delta);
            smoothed_fps_ = smoothed_fps_ == 0.0 ? instantaneous_fps
                                                  : smoothed_fps_ * 0.90 + instantaneous_fps * 0.10;
        }

        sync_hud_modules(now);
        if (!renderer_.begin_frame(clear_color)) return;
        const float scale = dpi_scale(window_);
        const aqua::ui::Viewport viewport{
            static_cast<float>(pixel_width_) / scale,
            static_cast<float>(pixel_height_) / scale,
            1.0f
        };
        draw_hud(viewport);
        if (gui_.target_visible()) {
            gui_.render(renderer_, modules_, viewport, delta);
        } else if (!has_visible_hud()) {
            renderer_.text({20.0f, 20.0f}, "Aqua Bedrock | Native standalone harness",
                           15.0f, {231, 231, 237, 255}, aqua::ui::TextWeight::semibold);
            renderer_.text({20.0f, 45.0f}, "Not connected to Minecraft. Press Right Shift to open the UI.",
                           12.0f, {151, 151, 160, 255}, aqua::ui::TextWeight::regular);
        }
        const HRESULT result = renderer_.end_frame();
        if (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET) {
            recover_renderer();
        } else if (FAILED(result)) {
            const auto message = "Presenting a harness frame failed (HRESULT " +
                                 std::to_string(static_cast<unsigned long>(result)) + ").";
            MessageBoxA(window_, message.c_str(), "Aqua Bedrock renderer", MB_OK | MB_ICONERROR);
            PostMessageW(window_, WM_CLOSE, 0, 0);
        }
    }

    bool gui_visible() const noexcept { return gui_.target_visible(); }
    bool ready() const noexcept { return state_ready_ && renderer_.ready(); }
    void attach_window(HWND window) noexcept { window_ = window; }

private:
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
        if (gui_.target_visible()) gui_.handle_event(event, modules_, viewport());
    }

    void key_down(std::uint32_t key, bool repeat) {
        if (key < telemetry_.keys_down.size()) telemetry_.keys_down[key] = true;
        const auto modifiers = key_modifiers();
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
            gui_.handle_event(event, modules_, viewport());
            if (!was_capturing && key == gui_.gui_toggle_key()) gui_.close();
            return;
        }
        if (key == gui_.gui_toggle_key()) {
            gui_.open();
            return;
        }
        if (repeat || key == 0) return;
        apply_module_key(key, modifiers, true);
    }

    void key_up(std::uint32_t key) {
        if (key < telemetry_.keys_down.size()) telemetry_.keys_down[key] = false;
        aqua::input::Event event{};
        event.type = aqua::input::EventType::key_up;
        event.key_code = key;
        if (gui_.target_visible()) gui_.handle_event(event, modules_, viewport());
        apply_module_key(key, key_modifiers(), false);
    }

    void apply_module_key(std::uint32_t key, std::uint32_t modifiers, bool down) {
        for (const auto& module : modules_.modules()) {
            if (module.keybind.key_code != key || key == 0 ||
                (down && !modifier_matches(module.keybind, modifiers))) continue;
            if (module.hold_keybind) {
                modules_.set_enabled(module.id, down);
                gui_.hud_studio().set_enabled(module.id, down);
            } else if (down) {
                const bool enabled = !module.enabled;
                modules_.set_enabled(module.id, enabled);
                gui_.hud_studio().set_enabled(module.id, enabled);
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

    void sync_hud_modules(Clock::time_point now) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - started_).count();
        telemetry_.session_seconds = static_cast<std::uint64_t>(std::max<std::int64_t>(0, elapsed));
        telemetry_.fps = smoothed_fps_;
        telemetry_.frame_time_ms = smoothed_fps_ > 0.0 ? 1000.0 / smoothed_fps_ : 0.0;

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
        telemetry_.left_mouse_down = left_mouse_down_;
        telemetry_.right_mouse_down = right_mouse_down_;

        for (const auto& module : modules_.modules()) {
            const auto* hold_mode = setting(module.id, "hold-mode");
            if (hold_mode != nullptr && std::holds_alternative<bool>(hold_mode->value))
                modules_.set_hold_keybind(module.id, std::get<bool>(hold_mode->value));
            gui_.hud_studio().set_enabled(module.id, module.enabled);
            gui_.hud_studio().set_visible(module.id, module.visible);
            const auto* opacity = setting(module.id, "opacity");
            if (opacity != nullptr && std::holds_alternative<double>(opacity->value))
                gui_.hud_studio().set_opacity(module.id, static_cast<float>(std::get<double>(opacity->value)));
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

    aqua::ui::Color module_color(std::string_view module_id) const noexcept {
        const auto* descriptor = setting(module_id, "color");
        if (descriptor == nullptr) return {43, 118, 251, 255};
        const auto* value = std::get_if<aqua::modules::ColorValue>(&descriptor->value);
        if (value == nullptr) return {43, 118, 251, 255};
        return {value->red, value->green, value->blue, value->alpha};
    }

    void draw_hud(aqua::ui::Viewport viewport) {
        const aqua::ui::HudBounds screen{0.0f, 0.0f, viewport.width, viewport.height};
        for (const auto& element : gui_.hud_studio().elements()) {
            if (!element.enabled || !element.visible || element.preview_text.empty()) continue;
            const auto bounds = aqua::ui::HudStudio::element_bounds(element, screen);
            const aqua::ui::Rect rect{bounds.x, bounds.y, bounds.width, bounds.height};
            const float opacity = std::clamp(element.opacity, 0.0f, 1.0f);
            auto accent = module_color(element.id);
            accent.alpha = static_cast<std::uint8_t>(static_cast<float>(accent.alpha) * opacity);
            renderer_.fill_rounded_rect(rect, {28, 28, 33,
                static_cast<std::uint8_t>(215.0f * opacity)}, 5.0f);
            renderer_.stroke_rounded_rect(rect, accent, 5.0f, 1.0f);
            renderer_.push_clip(rect);
            renderer_.text({rect.x + 8.0f, rect.y + 7.0f}, element.preview_text,
                           11.0f * element.scale, {243, 243, 246,
                               static_cast<std::uint8_t>(255.0f * opacity)},
                           aqua::ui::TextWeight::regular);
            renderer_.pop_clip();
        }
    }

    void recover_renderer() {
        resources_.unload_all(renderer_);
        renderer_.shutdown();
        std::string error;
        if (!renderer_.initialize(window_, static_cast<float>(GetDpiForWindow(window_)), error)) {
            MessageBoxA(window_, error.c_str(), "Aqua Bedrock renderer recovery", MB_OK | MB_ICONERROR);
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

    void release_all_inputs() {
        telemetry_.keys_down.fill(false);
        left_mouse_down_ = false;
        right_mouse_down_ = false;
        for (const auto& module : modules_.modules()) {
            if (module.hold_keybind) {
                modules_.set_enabled(module.id, false);
                gui_.hud_studio().set_enabled(module.id, false);
            }
        }
    }

    void save_config() {
        const auto result = config_.save(modules_, gui_);
        if (!result.ok) MessageBoxA(window_, result.message.c_str(), "Aqua Bedrock configuration", MB_OK | MB_ICONWARNING);
    }

    HWND window_{};
    bool state_ready_{};
    bool tracking_mouse_{};
    bool left_mouse_down_{};
    bool right_mouse_down_{};
    UINT pixel_width_{};
    UINT pixel_height_{};
    std::uint16_t pending_high_surrogate_{};
    std::string startup_error_;
    std::string resource_root_;
    aqua::modules::ModuleRegistry modules_;
    aqua::modules::HudModuleRegistry hud_modules_;
    aqua::modules::HarnessTelemetry telemetry_;
    aqua::ui::ClickGui gui_;
    aqua::ui::Win32Renderer renderer_;
    aqua::ui::ResourceCatalog resources_;
    aqua::harness::ConfigStore config_;
    std::deque<Clock::time_point> left_clicks_;
    std::deque<Clock::time_point> right_clicks_;
    Clock::time_point started_;
    Clock::time_point last_frame_;
    double smoothed_fps_{};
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

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show_command) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT com_status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com_status)) {
        MessageBoxW(nullptr, L"COM initialization failed; the native renderer cannot start.",
                    L"Aqua Bedrock harness", MB_OK | MB_ICONERROR);
        return 1;
    }
    ComApartment com_apartment;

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
        app.frame();
        MsgWaitForMultipleObjectsEx(0, nullptr, 8, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    return static_cast<int>(message.wParam);
}
