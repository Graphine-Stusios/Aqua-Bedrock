#include "runtime.hpp"

#include "harness_state.hpp"

#include "aqua/hud_widgets.hpp"

#include <KnownFolders.h>
#include <ShlObj.h>
#include <timeapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <numbers>
#include <cwchar>

namespace aqua::hook {
namespace {

constexpr std::size_t max_click_history = 100;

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

std::uint32_t key_modifiers() noexcept {
    return (GetKeyState(VK_CONTROL) & 0x8000 ? 1U : 0U) | (GetKeyState(VK_MENU) & 0x8000 ? 2U : 0U) |
           (GetKeyState(VK_SHIFT) & 0x8000 ? 4U : 0U);
}

bool modifier_matches(const modules::KeybindValue& binding, std::uint32_t modifiers) noexcept {
    return binding.control == ((modifiers & 1U) != 0) && binding.alt == ((modifiers & 2U) != 0) &&
           binding.shift == ((modifiers & 4U) != 0);
}

std::uint64_t filetime_value(const FILETIME& value) noexcept {
    return (static_cast<std::uint64_t>(value.dwHighDateTime) << 32) | value.dwLowDateTime;
}

// Keys worth polling: everything that can appear in Keystrokes, Key History or a keybind.
bool is_pollable_key(unsigned key) noexcept {
    if (key == VK_LBUTTON || key == VK_RBUTTON || key == VK_MBUTTON || key == VK_CANCEL) return false;
    if (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU) return false; // use L/R variants
    return key >= 0x08 && key <= 0xFE;
}

std::filesystem::path local_data_directory() {
    PWSTR path = nullptr;
    std::filesystem::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &path)) &&
        path != nullptr) {
        result = std::filesystem::path(path) / L"AquaBedrock";
    }
    if (path != nullptr) CoTaskMemFree(path);
    return result;
}

Runtime* g_runtime_for_proc = nullptr;

} // namespace

Runtime& Runtime::instance() {
    static Runtime runtime;
    return runtime;
}

bool Runtime::start(const std::filesystem::path& module_directory) {
    std::lock_guard lock(mutex_);
    if (running_.load()) return true;

    const auto data_dir = local_data_directory();
    if (data_dir.empty()) return false;
    std::error_code ignored;
    std::filesystem::create_directories(data_dir, ignored);
    profile_directory_ = data_dir / L"profiles";
    std::filesystem::create_directories(profile_directory_, ignored);

    std::string error;
    if (!harness::register_harness_modules(modules_, hud_modules_, gui_.hud_studio(), error)) {
        OutputDebugStringA(("Aqua: module registration failed: " + error + "\n").c_str());
        return false;
    }
    // Same file the launcher-side harness uses, so settings carry over.
    config_ = std::make_unique<harness::ConfigStore>(data_dir / L"standalone-harness.cfg");
    const auto loaded = config_->load(modules_, gui_);
    if (!loaded.ok && loaded.file_found)
        OutputDebugStringA(("Aqua: config load failed: " + loaded.message + "\n").c_str());

    icons_.load_all(module_directory / L"resources");
    now_playing_ = std::make_unique<harness::NowPlayingMonitor>();
    process_id_ = GetCurrentProcessId();
    startup_time_ = Clock::now();
    telemetry_.companion_overlay = false;
    telemetry_.minecraft_running = true;
    // Input is sampled in-process, so these are genuinely available.
    telemetry_.keyboard_input_hook_available = true;
    telemetry_.mouse_input_hook_available = true;

    g_runtime_for_proc = this;
    running_.store(true);
    sampler_ = std::thread([this] { sampler_loop(); });
    return true;
}

void Runtime::stop() {
    if (!running_.exchange(false)) return;
    if (sampler_.joinable()) sampler_.join();
    detach_window();
    std::lock_guard lock(mutex_);
    if (gui_.target_visible()) close_gui_locked();
    save_config_locked();
    now_playing_.reset();
    icons_.clear();
    g_runtime_for_proc = nullptr;
}

void Runtime::attach_window(HWND window) noexcept {
    if (window == nullptr) return;
    std::lock_guard lock(mutex_);
    if (window_ == window && original_wndproc_ != nullptr) return;
    if (original_wndproc_ != nullptr && window_ != nullptr && IsWindow(window_)) {
        // Window changed (swapchain recreated on another window): restore the old subclass.
        SetWindowLongPtrW(window_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(original_wndproc_));
    }
    window_ = window;
    original_wndproc_ = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Runtime::window_proc)));
}

void Runtime::detach_window() noexcept {
    std::lock_guard lock(mutex_);
    if (original_wndproc_ != nullptr && window_ != nullptr && IsWindow(window_) &&
        reinterpret_cast<WNDPROC>(GetWindowLongPtrW(window_, GWLP_WNDPROC)) == &Runtime::window_proc) {
        SetWindowLongPtrW(window_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(original_wndproc_));
    }
    original_wndproc_ = nullptr;
}

LRESULT CALLBACK Runtime::window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    Runtime* runtime = g_runtime_for_proc;
    if (runtime == nullptr) return DefWindowProcW(window, message, wparam, lparam);
    LRESULT result = 0;
    if (runtime->handle_message(window, message, wparam, lparam, result)) return result;
    WNDPROC original = runtime->original_wndproc_;
    return original != nullptr ? CallWindowProcW(original, window, message, wparam, lparam)
                               : DefWindowProcW(window, message, wparam, lparam);
}

float Runtime::dpi_scale_locked() const noexcept {
    if (window_ == nullptr) return 1.0f;
    const UINT dpi = GetDpiForWindow(window_);
    return dpi == 0 ? 1.0f : static_cast<float>(dpi) / 96.0f;
}

ui::Viewport Runtime::viewport_locked(float width_px, float height_px) const noexcept {
    const float scale = dpi_scale_locked();
    return {width_px / scale, height_px / scale, 1.0f};
}

bool Runtime::dispatch_locked(const input::Event& event, float width_px, float height_px) {
    if (!gui_.target_visible()) return false;
    return gui_.handle_event(event, modules_, viewport_locked(width_px, height_px));
}

bool Runtime::capture_gui_pointer_locked(float x, float y, float width_px, float height_px) const noexcept {
    return gui_.captures_pointer(x, y, viewport_locked(width_px, height_px));
}

int Runtime::radial_selection_locked(float x, float y, float width_px, float height_px) const noexcept {
    const float cx = width_px * 0.5f;
    const float cy = height_px * 0.5f;
    const float dx = x - cx;
    const float dy = y - cy;
    const float radius = std::min(width_px, height_px) * 0.30f;
    const float distance = std::sqrt(dx * dx + dy * dy);
    if (distance < radius * 0.34f || distance > radius * 1.55f) return -1;
    float angle = std::atan2(dy, dx);
    if (angle < -std::numbers::pi_v<float> / 2.0f) angle += 2.0f * std::numbers::pi_v<float>;
    const std::array<float, 3> centers{
        -std::numbers::pi_v<float> / 2.0f,
        std::numbers::pi_v<float> / 6.0f,
        5.0f * std::numbers::pi_v<float> / 6.0f
    };
    int selected = 0;
    float closest = std::numeric_limits<float>::max();
    for (int index = 0; index < static_cast<int>(centers.size()); ++index) {
        float difference = std::abs(angle - centers[static_cast<std::size_t>(index)]);
        difference = std::min(difference, 2.0f * std::numbers::pi_v<float> - difference);
        if (difference < closest) {
            closest = difference;
            selected = index;
        }
    }
    return selected;
}

void Runtime::open_radial_locked() {
    if (radial_open_) return;
    radial_open_ = true;
    radial_closing_ = false;
    radial_selection_ = -1;
    radial_progress_ = 0.0f;
    gui_open_.store(true);
    ClipCursor(nullptr);
    for (int i = 0; i < 32; ++i) {
        const int count = ShowCursor(TRUE);
        ++cursor_show_balance_;
        if (count >= 0) break;
    }
    left_clicks_.clear();
    right_clicks_.clear();
}

void Runtime::finish_radial_locked(bool commit) {
    radial_open_ = false;
    radial_closing_ = gui_.animations_active() && radial_progress_ > 0.02f;
    if (commit && radial_selection_ >= 0) {
        const auto screen = radial_selection_ == 0 ? ui::Screen::settings
            : radial_selection_ == 1 ? ui::Screen::modules : ui::Screen::hud_editor;
        gui_.set_screen(screen);
        gui_.open();
        gui_open_.store(true);
    } else {
        gui_open_.store(false);
        while (cursor_show_balance_ > 0) {
            ShowCursor(FALSE);
            --cursor_show_balance_;
        }
    }
    radial_selection_ = -1;
}

void Runtime::render_radial_locked(ui::Viewport viewport, float delta, bool animations_enabled) {
    if ((!radial_open_ && !radial_closing_) || viewport.width <= 0.0f || viewport.height <= 0.0f) return;
    if (animations_enabled) {
        const float blend = 1.0f - std::exp(-18.0f * std::clamp(delta, 0.0f, 0.1f));
        if (radial_open_) radial_progress_ += (1.0f - radial_progress_) * blend;
        else radial_progress_ += (0.0f - radial_progress_) * blend;
    } else {
        radial_progress_ = radial_open_ ? 1.0f : 0.0f;
    }
    if (radial_closing_ && radial_progress_ < 0.02f) {
        radial_closing_ = false;
        return;
    }
    const float center_x = viewport.width * 0.5f;
    const float center_y = viewport.height * 0.5f;
    const float radius = std::min(viewport.width, viewport.height) * 0.30f;
    const float card_width = std::clamp(radius * 0.86f, 112.0f, 176.0f);
    const float card_height = std::clamp(radius * 0.34f, 44.0f, 64.0f);
    const std::array<float, 3> angles{
        -std::numbers::pi_v<float> / 2.0f,
        std::numbers::pi_v<float> / 6.0f,
        5.0f * std::numbers::pi_v<float> / 6.0f
    };
    const std::array<std::string_view, 3> labels{"Settings", "Modules", "Edit Mode"};
    const ui::Color glass{13, 20, 30, 210};
    const ui::Color edge{150, 186, 205, 150};
    for (int index = 0; index < 3; ++index) {
        const auto i = static_cast<std::size_t>(index);
        const float x = center_x + std::cos(angles[i]) * radius * radial_progress_ - card_width * 0.5f;
        const float y = center_y + std::sin(angles[i]) * radius * radial_progress_ - card_height * 0.5f;
        const ui::Rect card{x, y, card_width, card_height};
        if (radial_selection_ == index) {
            canvas_.draw_frost_backdrop(card, 14.0f, 1.0f);
            canvas_.fill_rounded_rect(card, {59, 119, 143, 222}, 14.0f);
            canvas_.stroke_rounded_rect(card, {178, 218, 232, 225}, 14.0f, 1.5f);
        } else {
            canvas_.draw_frost_backdrop(card, 14.0f, 0.92f);
            canvas_.fill_rounded_rect(card, glass, 14.0f);
            canvas_.stroke_rounded_rect(card, edge, 14.0f, 1.0f);
        }
        const auto metrics = canvas_.measure_text(labels[i],
            {15.0f, {245, 248, 250, 255}, ui::TextWeight::semibold});
        canvas_.draw_text({x + (card_width - metrics.width) * 0.5f,
                           y + (card_height - metrics.height) * 0.5f},
                          labels[i], {15.0f, {245, 248, 250, 255}, ui::TextWeight::semibold});
    }
    constexpr int segments = 72;
    const ui::Color ring{130, 165, 184, 118};
    for (int index = 0; index < segments; ++index) {
        const float a = static_cast<float>(index) * 2.0f * std::numbers::pi_v<float> / segments;
        const float b = static_cast<float>(index + 1) * 2.0f * std::numbers::pi_v<float> / segments;
        canvas_.line({center_x + std::cos(a) * radius * 0.58f,
                      center_y + std::sin(a) * radius * 0.58f},
                     {center_x + std::cos(b) * radius * 0.58f,
                      center_y + std::sin(b) * radius * 0.58f}, ring, 1.0f);
    }
    (void)animations_enabled;
}

void Runtime::open_gui_locked() {
    gui_.open();
    gui_open_.store(true);
    // Free the cursor. The game hides/locks it while in the world; every ShowCursor
    // call we make is counted so close can undo exactly what open did.
    ClipCursor(nullptr);
    for (int i = 0; i < 32; ++i) {
        const int count = ShowCursor(TRUE);
        ++cursor_show_balance_;
        if (count >= 0) break;
    }
    left_clicks_.clear();
    right_clicks_.clear();
}

void Runtime::close_gui_locked() {
    gui_.close();
    gui_open_.store(false);
    while (cursor_show_balance_ > 0) {
        ShowCursor(FALSE);
        --cursor_show_balance_;
    }
    save_config_locked();
}

void Runtime::save_config_locked() {
    if (config_ == nullptr) return;
    const auto saved = config_->save(modules_, gui_);
    if (!saved.ok) OutputDebugStringA(("Aqua: config save failed: " + saved.message + "\n").c_str());
}

bool Runtime::handle_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam,
                             LRESULT& result) {
    if (!running_.load()) return false;
    if (message == WM_KILLFOCUS || (message == WM_ACTIVATEAPP && wparam == FALSE)) {
        if (gui_open_.load()) {
            std::lock_guard lock(mutex_);
            if (radial_open_) finish_radial_locked(false);
            if (gui_.target_visible()) close_gui_locked();
        }
        return false;
    }
    const bool key_message = message == WM_KEYDOWN || message == WM_SYSKEYDOWN ||
                             message == WM_KEYUP || message == WM_SYSKEYUP;
    // Hot path: while the GUI is closed only key messages can matter (the toggle key).
    if (!gui_open_.load() && !key_message) return false;
    std::lock_guard lock(mutex_);
    RECT client{};
    GetClientRect(window, &client);
    const float width = static_cast<float>(client.right - client.left);
    const float height = static_cast<float>(client.bottom - client.top);
    const float scale = dpi_scale_locked();

    const bool is_key_message = message == WM_KEYDOWN || message == WM_SYSKEYDOWN ||
                                message == WM_KEYUP || message == WM_SYSKEYUP;
    if (is_key_message) {
        const std::uint32_t key = physical_key_code(static_cast<UINT>(wparam), lparam);
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        const bool repeat = (static_cast<std::uint64_t>(lparam) & (1ULL << 30)) != 0;
        if (radial_open_ && !down && key == VK_RSHIFT) {
            POINT cursor{};
            if (GetCursorPos(&cursor) && ScreenToClient(window, &cursor))
                radial_selection_ = radial_selection_locked(
                    static_cast<float>(cursor.x) / scale, static_cast<float>(cursor.y) / scale,
                    width / scale, height / scale);
            finish_radial_locked(true);
            result = 0;
            return true;
        }
        if (radial_open_ && down && key == VK_ESCAPE) {
            finish_radial_locked(false);
            result = 0;
            return true;
        }
        if (down && !repeat && key == VK_RSHIFT && !gui_.capturing_keybind()) {
            if (gui_.target_visible()) {
                close_gui_locked();
            } else {
                open_radial_locked();
            }
            result = 0;
            return true;
        }
        if (down && !repeat && key == gui_.gui_toggle_key() && key != VK_RSHIFT &&
            !gui_.capturing_keybind()) {
            if (gui_.target_visible()) close_gui_locked();
            else open_gui_locked();
            result = 0;
            return true;
        }
    }
    if (radial_open_) {
        if (message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN) {
            const float x = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
            const float y = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
            radial_selection_ = radial_selection_locked(x, y, width / scale, height / scale);
            finish_radial_locked(message == WM_LBUTTONDOWN);
            result = 0;
            return true;
        }
        if (message == WM_INPUT) {
            result = DefWindowProcW(window, message, wparam, lparam);
            return true;
        }
        return false;
    }
    if (!gui_.target_visible()) return false;

    switch (message) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        const std::uint32_t key = physical_key_code(static_cast<UINT>(wparam), lparam);
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        const auto modifiers = key_modifiers();
        input::Event event{};
        event.type = down ? input::EventType::key_down : input::EventType::key_up;
        event.key_code = key;
        event.control = (modifiers & 1U) != 0;
        event.alt = (modifiers & 2U) != 0;
        event.shift = (modifiers & 4U) != 0;
        event.key = key == VK_ESCAPE ? input::Key::escape
            : key == VK_RETURN ? input::Key::enter
            : key == VK_BACK ? input::Key::backspace
            : key == VK_TAB ? input::Key::tab : input::Key::other;
        dispatch_locked(event, width, height);
        if (!gui_.target_visible()) close_gui_locked(); // Escape closes the GUI
        result = 0;
        return true;
    }
    case WM_CHAR: {
        std::uint32_t codepoint = static_cast<std::uint16_t>(wparam);
        if (codepoint >= 0xD800U && codepoint <= 0xDBFFU) {
            pending_high_surrogate_ = static_cast<std::uint16_t>(codepoint);
            result = 0;
            return true;
        }
        std::string text;
        if (codepoint >= 0xDC00U && codepoint <= 0xDFFFU) {
            if (pending_high_surrogate_ == 0) { result = 0; return true; }
            codepoint = 0x10000U + ((static_cast<std::uint32_t>(pending_high_surrogate_) - 0xD800U) << 10) +
                        (codepoint - 0xDC00U);
        } else if (pending_high_surrogate_ != 0) {
            append_utf8(text, 0xFFFDU);
        }
        pending_high_surrogate_ = 0;
        if (codepoint >= 0x20U || codepoint == '\b') {
            append_utf8(text, codepoint);
            input::Event event{};
            event.type = input::EventType::text_input;
            event.text = text;
            dispatch_locked(event, width, height);
        }
        result = 0;
        return true;
    }
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONUP: {
        const bool down = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN;
        const bool left = message == WM_LBUTTONDOWN || message == WM_LBUTTONUP;
        input::Event event{};
        event.type = down ? input::EventType::pointer_down : input::EventType::pointer_up;
        event.button = left ? input::MouseButton::left : input::MouseButton::right;
        event.x = static_cast<float>(GET_X_LPARAM(lparam)) / scale;
        event.y = static_cast<float>(GET_Y_LPARAM(lparam)) / scale;
        if (!dispatch_locked(event, width, height)) return false;
        result = 0;
        return true;
    }
    case WM_MOUSEWHEEL: {
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(window, &point);
        input::Event event{};
        event.type = input::EventType::scroll;
        event.x = static_cast<float>(point.x) / scale;
        event.y = static_cast<float>(point.y) / scale;
        event.scroll_delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / static_cast<float>(WHEEL_DELTA);
        if (!dispatch_locked(event, width, height)) return false;
        result = 0;
        return true;
    }
    case WM_SETCURSOR:
        {
            POINT cursor{};
            if (GetCursorPos(&cursor) && ScreenToClient(window, &cursor) &&
                capture_gui_pointer_locked(static_cast<float>(cursor.x) / scale,
                                           static_cast<float>(cursor.y) / scale, width, height)) {
                SetCursor(LoadCursorW(nullptr, IDC_ARROW));
                result = TRUE;
                return true;
            }
            return false;
        }
    case WM_INPUT:
        {
            POINT cursor{};
            if (GetCursorPos(&cursor) && ScreenToClient(window, &cursor) &&
                capture_gui_pointer_locked(static_cast<float>(cursor.x) / scale,
                                           static_cast<float>(cursor.y) / scale, width, height)) {
                // DefWindowProc must still run so the system can free the raw input buffer.
                result = DefWindowProcW(window, message, wparam, lparam);
                return true;
            }
            return false;
        }
    case WM_MOUSEMOVE:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_MOUSEHWHEEL:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
        return false;
    default:
        return false;
    }
}

std::uint32_t Runtime::count_recent(std::deque<Clock::time_point>& clicks, Clock::time_point now) {
    while (!clicks.empty() && now - clicks.front() > std::chrono::seconds(1)) clicks.pop_front();
    return static_cast<std::uint32_t>(clicks.size());
}

void Runtime::sampler_loop() {
    timeBeginPeriod(1);
    while (running_.load()) {
        {
            std::lock_guard lock(mutex_);
            sample_input_locked(Clock::now());
        }
        Sleep(4);
    }
    timeEndPeriod(1);
}

void Runtime::sample_input_locked(Clock::time_point now) {
    const bool focused = window_ != nullptr && GetForegroundWindow() == window_;
    telemetry_.minecraft_foreground = focused;
    if (!focused || gui_.target_visible()) {
        // Never log input for other apps, and don't count clicks used to drive the GUI.
        telemetry_.keys_down.fill(false);
        telemetry_.left_mouse_down = false;
        telemetry_.right_mouse_down = false;
        telemetry_.middle_mouse_down = false;
        previous_keys_.fill(false);
        previous_left_ = false;
        previous_right_ = false;
        return;
    }

    const auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    const std::uint32_t modifiers = key_modifiers();
    std::array<bool, 256> current{};
    for (unsigned key = 0x08; key <= 0xFE; ++key) {
        if (!is_pollable_key(key)) continue;
        current[key] = down(static_cast<int>(key));
    }
    const bool shift = current[VK_LSHIFT] || current[VK_RSHIFT];
    const bool control = current[VK_LCONTROL] || current[VK_RCONTROL];
    const bool alt = current[VK_LMENU] || current[VK_RMENU];

    for (unsigned key = 0x08; key <= 0xFE; ++key) {
        if (!is_pollable_key(key) || current[key] == previous_keys_[key]) continue;
        const bool pressed = current[key];
        std::uint8_t displayed = static_cast<std::uint8_t>(key);
        if (key == VK_LSHIFT || key == VK_RSHIFT) displayed = VK_SHIFT;
        else if (key == VK_LCONTROL || key == VK_RCONTROL) displayed = VK_CONTROL;
        else if (key == VK_LMENU || key == VK_RMENU) displayed = VK_MENU;
        if (pressed) {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                now.time_since_epoch()).count();
            key_history_.push_back({displayed, static_cast<std::uint64_t>(ms)});
            while (key_history_.size() > 50) key_history_.pop_front();
        }
        apply_module_key_locked(key, modifiers, pressed);
    }
    previous_keys_ = current;

    telemetry_.keys_down.fill(false);
    for (unsigned key : {static_cast<unsigned>('W'), static_cast<unsigned>('A'),
                         static_cast<unsigned>('S'), static_cast<unsigned>('D'),
                         static_cast<unsigned>(VK_SPACE)})
        telemetry_.keys_down[key] = current[key];
    telemetry_.keys_down[VK_SHIFT] = shift;
    telemetry_.keys_down[VK_CONTROL] = control;
    telemetry_.keys_down[VK_MENU] = alt;

    const bool left = down(VK_LBUTTON);
    const bool right = down(VK_RBUTTON);
    if (left && !previous_left_) {
        left_clicks_.push_back(now);
        if (left_clicks_.size() > max_click_history) left_clicks_.pop_front();
    }
    if (right && !previous_right_) {
        right_clicks_.push_back(now);
        if (right_clicks_.size() > max_click_history) right_clicks_.pop_front();
    }
    previous_left_ = left;
    previous_right_ = right;
    telemetry_.left_mouse_down = left;
    telemetry_.right_mouse_down = right;
    telemetry_.middle_mouse_down = down(VK_MBUTTON);
}

void Runtime::apply_module_key_locked(std::uint32_t key, std::uint32_t modifiers, bool pressed) {
    if (key == 0 || key == gui_.gui_toggle_key()) return;
    for (const auto& module : modules_.modules()) {
        if (module.availability != modules::ModuleAvailability::available ||
            module.keybind.key_code != key || (pressed && !modifier_matches(module.keybind, modifiers)))
            continue;
        if (module.hold_keybind) {
            modules_.set_enabled(module.id, pressed);
            gui_.hud_studio().set_enabled(module.id, pressed);
            continue;
        }
        if (!pressed) continue;
        if (module.id == "hud.stopwatch" && module.enabled) {
            if (stopwatch_running_) {
                stopwatch_accumulated_ += std::chrono::duration_cast<std::chrono::milliseconds>(
                    Clock::now() - stopwatch_start_);
                stopwatch_running_ = false;
            } else {
                stopwatch_start_ = Clock::now();
                stopwatch_running_ = true;
            }
            continue;
        }
        if (module.id == "hud.countdown" && module.enabled) {
            if (countdown_running_) {
                countdown_elapsed_ += std::chrono::duration_cast<std::chrono::milliseconds>(
                    Clock::now() - countdown_start_);
                countdown_running_ = false;
            } else {
                double minutes = 5.0;
                double seconds = 0.0;
                if (const auto* m = modules_.find_setting("hud.countdown", "duration-minutes");
                    m != nullptr && std::holds_alternative<double>(m->value))
                    minutes = std::get<double>(m->value);
                if (const auto* s = modules_.find_setting("hud.countdown", "duration-seconds");
                    s != nullptr && std::holds_alternative<double>(s->value))
                    seconds = std::get<double>(s->value);
                if (countdown_elapsed_.count() == 0)
                    countdown_duration_ = std::chrono::milliseconds(
                        static_cast<std::int64_t>((minutes * 60.0 + seconds) * 1000.0));
                countdown_start_ = Clock::now();
                countdown_running_ = true;
            }
            continue;
        }
        if (module.id == "hud.screenshot") continue; // no in-game capture path yet
        const bool enabled = !module.enabled;
        modules_.set_enabled(module.id, enabled);
        gui_.hud_studio().set_enabled(module.id, enabled);
        if (enabled && module.id == "hud.stopwatch") {
            stopwatch_running_ = false;
            stopwatch_accumulated_ = {};
        }
        if (enabled && module.id == "hud.countdown") {
            countdown_running_ = false;
            countdown_elapsed_ = {};
            countdown_duration_ = {};
        }
    }
}

void Runtime::update_stopwatch_locked(Clock::time_point now) {
    telemetry_.stopwatch_running = stopwatch_running_;
    auto elapsed = stopwatch_accumulated_;
    if (stopwatch_running_)
        elapsed += std::chrono::duration_cast<std::chrono::milliseconds>(now - stopwatch_start_);
    telemetry_.stopwatch_elapsed_ms = static_cast<std::uint64_t>(elapsed.count());
}

void Runtime::update_countdown_locked(Clock::time_point now) {
    telemetry_.countdown_running = countdown_running_;
    auto elapsed = countdown_elapsed_;
    if (countdown_running_)
        elapsed += std::chrono::duration_cast<std::chrono::milliseconds>(now - countdown_start_);
    telemetry_.countdown_remaining_ms = (countdown_duration_ - elapsed).count();
}

void Runtime::update_process_telemetry_locked() {
    FILETIME creation{}, exit{}, kernel{}, user{};
    telemetry_.minecraft_running = true;
    telemetry_.session_available = false;
    if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        FILETIME current{};
        GetSystemTimeAsFileTime(&current);
        const auto created = filetime_value(creation);
        const auto now = filetime_value(current);
        telemetry_.session_available = now >= created;
        telemetry_.session_seconds = telemetry_.session_available ? (now - created) / 10'000'000ULL : 0;
    }
}

void Runtime::on_present() {
    const auto now = Clock::now();
    std::lock_guard lock(mutex_);
    if (fps_window_start_ == Clock::time_point{}) fps_window_start_ = now;
    ++fps_frames_;
    const auto elapsed = now - fps_window_start_;
    if (elapsed >= std::chrono::milliseconds(250)) {
        const double seconds = std::chrono::duration<double>(elapsed).count();
        telemetry_.fps = static_cast<double>(fps_frames_) / seconds;
        telemetry_.frame_time_ms = seconds * 1000.0 / static_cast<double>(fps_frames_);
        fps_frames_ = 0;
        fps_window_start_ = now;
    }
}

std::uint32_t Runtime::present_sync_interval(std::uint32_t requested) {
    std::lock_guard lock(mutex_);
    return gui_.vsync_enabled() ? std::max(1U, requested) : 0U;
}

void Runtime::sync_modules_locked(Clock::time_point now) {
    if (last_process_sample_ == Clock::time_point{} ||
        now - last_process_sample_ >= std::chrono::milliseconds(250)) {
        last_process_sample_ = now;
        update_process_telemetry_locked();
    }
    if (last_power_sample_ == Clock::time_point{} || now - last_power_sample_ >= std::chrono::seconds(1)) {
        last_power_sample_ = now;
        SYSTEM_POWER_STATUS status{};
        telemetry_.battery_status_available = GetSystemPowerStatus(&status) != FALSE;
        if (telemetry_.battery_status_available) {
            telemetry_.battery_present = (status.BatteryFlag & 128U) == 0;
            telemetry_.battery_percent = status.BatteryLifePercent;
            telemetry_.battery_charging = (status.BatteryFlag & 8U) != 0;
            telemetry_.ac_power = status.ACLineStatus == 1;
        }
    }
    update_stopwatch_locked(now);
    update_countdown_locked(now);
    telemetry_.key_history.assign(key_history_.begin(), key_history_.end());
    if (now_playing_ != nullptr) {
        const auto playing = now_playing_->snapshot();
        telemetry_.now_playing_available = playing.available;
        telemetry_.now_playing_title = playing.title;
        telemetry_.now_playing_artist = playing.artist;
        telemetry_.now_playing_source = playing.source_app;
    }
    SYSTEMTIME local{};
    GetLocalTime(&local);
    telemetry_.local_hour = static_cast<std::uint8_t>(local.wHour);
    telemetry_.local_minute = static_cast<std::uint8_t>(local.wMinute);
    telemetry_.local_second = static_cast<std::uint8_t>(local.wSecond);
    telemetry_.left_cps = count_recent(left_clicks_, now);
    telemetry_.right_cps = count_recent(right_clicks_, now);
    // No FPS sample for a while (loading screen, minimised): don't keep showing a stale number.
    if (fps_window_start_ != Clock::time_point{} &&
        now - fps_window_start_ > std::chrono::milliseconds(1500)) {
        telemetry_.fps = std::numeric_limits<double>::quiet_NaN();
        telemetry_.frame_time_ms = std::numeric_limits<double>::quiet_NaN();
    }

    for (const auto& module : modules_.modules()) {
        const auto* hold_mode = modules_.find_setting(module.id, "hold-mode");
        if (hold_mode != nullptr && std::holds_alternative<bool>(hold_mode->value))
            modules_.set_hold_keybind(module.id, std::get<bool>(hold_mode->value));
        gui_.hud_studio().set_enabled(module.id, module.enabled);
        gui_.hud_studio().set_visible(module.id, module.visible);
        const auto number = [&](std::string_view id) -> const double* {
            const auto* setting = modules_.find_setting(module.id, id);
            return setting != nullptr ? std::get_if<double>(&setting->value) : nullptr;
        };
        if (const auto* scale = number("scale"); scale != nullptr && gui_.screen() != ui::Screen::hud_editor)
            gui_.hud_studio().set_scale(module.id, static_cast<float>(*scale));
        if (const auto* opacity = number("opacity"); opacity != nullptr)
            gui_.hud_studio().set_opacity(module.id, static_cast<float>(*opacity));
        const auto* padding_x = number("padding-x");
        const auto* padding_y = number("padding-y");
        if (padding_x != nullptr && padding_y != nullptr)
            gui_.hud_studio().set_padding(module.id, static_cast<float>(*padding_x),
                                          static_cast<float>(*padding_y));
    }
    hud_modules_.update(modules_, telemetry_);
    for (const auto& descriptor : hud_modules_.modules())
        gui_.hud_studio().set_preview_text(descriptor.id, hud_modules_.display_text(descriptor.id),
                                           descriptor.simulated);
}

void Runtime::handle_profile_commands_locked() {
    ui::ClickGui::ProfileCommand command{};
    std::string name;
    while (gui_.take_profile_command(command, name)) {
        const auto sanitize = [](std::string value) {
            for (char& c : value)
                if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ' ')) c = '_';
            return value;
        };
        if (command == ui::ClickGui::ProfileCommand::save_new) {
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(now).count();
            if (name.empty()) name = "Profile-" + std::to_string(stamp);
            name = sanitize(name);
            const harness::ConfigStore store(profile_directory_ / (std::filesystem::path(name).wstring() + L".aqua-profile"));
            const auto result = store.save(modules_, gui_);
            gui_.push_toast(result.ok ? "Profile saved" : "Profile save failed", name);
        } else if (command == ui::ClickGui::ProfileCommand::load_named) {
            name = sanitize(name);
            const harness::ConfigStore store(profile_directory_ / (std::filesystem::path(name).wstring() + L".aqua-profile"));
            const auto result = store.load(modules_, gui_);
            gui_.push_toast(result.ok ? "Profile loaded" : "Profile load failed", name);
        } else if (command == ui::ClickGui::ProfileCommand::reset_defaults) {
            for (const auto& module : modules_.modules())
                for (const auto& setting : module.settings) modules_.reset_setting(module.id, setting.id);
            gui_.push_toast("Settings reset", "Module settings restored to defaults");
        }
    }
    std::vector<std::string> names;
    std::error_code ignored;
    for (const auto& entry : std::filesystem::directory_iterator(profile_directory_, ignored)) {
        if (entry.path().extension() == L".aqua-profile") names.push_back(entry.path().stem().string());
    }
    std::sort(names.begin(), names.end());
    gui_.set_available_profiles(std::move(names));
}

void Runtime::render(ImDrawList& list, ImFont* regular, ImFont* semibold, float width_px,
                     float height_px, ImTextureID frost_texture) {
    if (!running_.load() || width_px <= 0.0f || height_px <= 0.0f) return;
    std::lock_guard lock(mutex_);
    const auto now = Clock::now();
    const float delta = last_render_ == Clock::time_point{}
        ? 0.016f : std::max(0.0f, std::chrono::duration<float>(now - last_render_).count());
    last_render_ = now;

    sync_modules_locked(now);
    const float scale = dpi_scale_locked();
    const auto viewport = viewport_locked(width_px, height_px);
    canvas_.begin(&list, scale, regular, semibold, &icons_, frost_texture);

    if (gui_.target_visible() || radial_open_) {
        ClipCursor(nullptr); // the game may re-lock the cursor every frame
        POINT cursor{};
        if (GetCursorPos(&cursor) && window_ != nullptr && ScreenToClient(window_, &cursor)) {
            const float x = static_cast<float>(cursor.x) / scale;
            const float y = static_cast<float>(cursor.y) / scale;
            if (radial_open_) {
                radial_x_ = x;
                radial_y_ = y;
                radial_selection_ = radial_selection_locked(x, y, viewport.width, viewport.height);
            } else {
                input::Event move{};
                move.type = input::EventType::pointer_move;
                move.x = x;
                move.y = y;
                gui_.handle_event(move, modules_, viewport);
            }
        }
        if (gui_.target_visible()) handle_profile_commands_locked();
    }

    const auto animation_time = std::chrono::duration<float>(now - startup_time_).count();
    ui::HudWidgetTelemetry hud_telemetry;
    hud_telemetry.keys_down = telemetry_.keys_down;
    hud_telemetry.left_cps = telemetry_.left_cps;
    hud_telemetry.right_cps = telemetry_.right_cps;
    hud_telemetry.left_mouse_down = telemetry_.left_mouse_down;
    hud_telemetry.right_mouse_down = telemetry_.right_mouse_down;
    hud_telemetry.now_playing_available = telemetry_.now_playing_available;
    hud_telemetry.now_playing_title = telemetry_.now_playing_title;
    hud_telemetry.now_playing_artist = telemetry_.now_playing_artist;
    hud_telemetry.now_playing_source = telemetry_.now_playing_source;
    const auto state = ui::make_hud_widget_state(modules_, hud_telemetry, 0.0f, animation_time);
    ui::draw_hud_widgets(canvas_, gui_.hud_studio(), viewport, state);
    gui_.set_measured_frame_time_ms(std::isfinite(telemetry_.frame_time_ms)
        ? static_cast<float>(telemetry_.frame_time_ms) : 0.0f);
    gui_.render(canvas_, modules_, viewport, delta);
    render_radial_locked(viewport, delta, gui_.animations_active());
}

} // namespace aqua::hook
