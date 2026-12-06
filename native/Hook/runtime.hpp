#pragma once

#include "imgui_canvas.hpp"

#include "aqua/clickgui.hpp"
#include "aqua/hud_module_registry.hpp"
#include "aqua/module_registry.hpp"

#include "config_store.hpp"
#include "now_playing.hpp"

#include <Windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace aqua::hook {

// Everything the in-game client does that is not graphics-API specific:
// module state, config, telemetry, input routing and ClickGUI/HUD drawing.
// Threading: the render thread calls on_present()/render(); the game's window
// thread calls handle_message(); one sampler thread polls input state. All
// shared state is guarded by `mutex_`.
class Runtime {
public:
    static Runtime& instance();

    bool start(const std::filesystem::path& module_directory);
    void stop();
    bool running() const noexcept { return running_.load(); }

    // Subclasses the game window (once). Safe to call every frame.
    void attach_window(HWND window) noexcept;
    void detach_window() noexcept;

    // Render thread.
    void on_present();
    std::uint32_t present_sync_interval(std::uint32_t requested);
    void render(ImDrawList& list, ImFont* regular, ImFont* semibold, float width_px,
                float height_px, ImTextureID frost_texture = ImTextureID_Invalid);

    // Window thread. Returns true when the message was consumed by Aqua's GUI.
    bool handle_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam, LRESULT& result);

    bool gui_open() const noexcept { return gui_open_.load(); }

private:
    using Clock = std::chrono::steady_clock;

    Runtime() = default;

    void sampler_loop();
    void sample_input_locked(Clock::time_point now);
    void sync_modules_locked(Clock::time_point now);
    void update_process_telemetry_locked();
    void update_stopwatch_locked(Clock::time_point now);
    void update_countdown_locked(Clock::time_point now);
    void apply_module_key_locked(std::uint32_t key, std::uint32_t modifiers, bool down);
    void handle_profile_commands_locked();
    void open_gui_locked();
    void close_gui_locked();
    void save_config_locked();
    float dpi_scale_locked() const noexcept;
    ui::Viewport viewport_locked(float width_px, float height_px) const noexcept;
    bool dispatch_locked(const input::Event& event, float width_px, float height_px);
    void open_radial_locked();
    void finish_radial_locked(bool commit);
    int radial_selection_locked(float x, float y, float width_px, float height_px) const noexcept;
    void render_radial_locked(ui::Viewport viewport, float delta, bool animations_enabled);
    bool capture_gui_pointer_locked(float x, float y, float width_px, float height_px) const noexcept;
    static std::uint32_t count_recent(std::deque<Clock::time_point>& clicks, Clock::time_point now);

    std::mutex mutex_;
    std::atomic<bool> running_{false};
    std::atomic<bool> gui_open_{false};
    std::thread sampler_;

    HWND window_{};
    WNDPROC original_wndproc_{};
    DWORD process_id_{};

    modules::ModuleRegistry modules_;
    modules::HudModuleRegistry hud_modules_;
    ui::ClickGui gui_;
    std::unique_ptr<harness::ConfigStore> config_;
    std::filesystem::path profile_directory_;
    IconStore icons_;
    ImGuiCanvas canvas_;
    std::unique_ptr<harness::NowPlayingMonitor> now_playing_;

    modules::HarnessTelemetry telemetry_;
    std::deque<modules::HarnessTelemetry::KeyEvent> key_history_;
    std::array<bool, 256> previous_keys_{};
    bool previous_left_{};
    bool previous_right_{};
    std::deque<Clock::time_point> left_clicks_;
    std::deque<Clock::time_point> right_clicks_;

    // FPS measured from the game's own Present calls.
    Clock::time_point fps_window_start_{};
    std::uint32_t fps_frames_{};
    Clock::time_point last_render_{};
    Clock::time_point startup_time_{Clock::now()};
    Clock::time_point last_process_sample_{};
    Clock::time_point last_power_sample_{};

    bool stopwatch_running_{};
    Clock::time_point stopwatch_start_{};
    std::chrono::milliseconds stopwatch_accumulated_{};
    bool countdown_running_{};
    Clock::time_point countdown_start_{};
    std::chrono::milliseconds countdown_elapsed_{};
    std::chrono::milliseconds countdown_duration_{};

    int cursor_show_balance_{};
    std::uint16_t pending_high_surrogate_{};
    bool toggle_key_was_down_{};
    bool radial_open_{};
    bool radial_closing_{};
    int radial_selection_{-1};
    float radial_progress_{};
    float radial_x_{};
    float radial_y_{};

    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
};

} // namespace aqua::hook
