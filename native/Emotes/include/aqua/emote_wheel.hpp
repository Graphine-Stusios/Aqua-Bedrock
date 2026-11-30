#pragma once

#include "aqua/clickgui.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace aqua::emotes {

struct PreviewBone {
    float x{};
    float y{};
    float z{};
    float pitch{};
    float yaw{};
    float roll{};
};

struct PreviewFrame {
    int tick{};
    std::map<std::string, PreviewBone, std::less<>> bones;
};

struct Emote {
    std::string id;
    std::string name;
    std::string author;
    std::filesystem::path icon_path;
    bool looped{};
    float length_seconds{};
    std::vector<PreviewFrame> frames;
};

struct TriggerResult {
    bool triggered{};
    std::string message;
};

class EmoteTrigger {
public:
    virtual ~EmoteTrigger() = default;
    virtual TriggerResult trigger(std::string_view emote_id) = 0;
};

class UnsupportedEmoteTrigger final : public EmoteTrigger {
public:
    TriggerResult trigger(std::string_view emote_id) override;
};

class EmoteBroadcast {
public:
    using Listener = std::function<void(std::string_view)>;

    virtual ~EmoteBroadcast() = default;
    virtual void publish(std::string_view emote_id) = 0;
    virtual void subscribe(Listener listener) = 0;
};

class LocalLoopbackEmoteBroadcast final : public EmoteBroadcast {
public:
    void publish(std::string_view emote_id) override;
    void subscribe(Listener listener) override;

private:
    std::vector<Listener> listeners_;
};

class EmoteWheel {
public:
    bool load_catalog(const std::filesystem::path& path, std::string& error);
    void open() noexcept;
    void cancel() noexcept;
    void select_current(EmoteTrigger& trigger, EmoteBroadcast* broadcast = nullptr);
    void update_pointer(float x, float y, ui::Viewport viewport) noexcept;
    void select_number(unsigned number) noexcept;
    void change_page(int direction) noexcept;
    void render(ui::Canvas& canvas, ui::Viewport viewport, float delta_seconds,
                bool animations_enabled);

    bool is_open() const noexcept { return target_open_; }
    bool render_active() const noexcept { return target_open_ || open_progress_ > 0.001f; }
    const std::string& status_message() const noexcept { return status_message_; }
    std::size_t emote_count() const noexcept { return emotes_.size(); }
    std::size_t selected_index() const noexcept { return selected_index_; }

private:
    PreviewBone sample_bone(const Emote& emote, std::string_view name, float tick) const noexcept;
    void draw_preview(ui::Canvas& canvas, const Emote& emote, ui::Point center,
                      float scale, float tick, ui::Color ink);

    std::vector<Emote> emotes_;
    std::vector<float> hover_progress_;
    std::size_t selected_index_{static_cast<std::size_t>(-1)};
    std::size_t page_{};
    float open_progress_{};
    float page_transition_{1.0f};
    float preview_time_{};
    float pointer_x_{};
    float pointer_y_{};
    bool target_open_{};
    std::string status_message_;
};

} // namespace aqua::emotes
