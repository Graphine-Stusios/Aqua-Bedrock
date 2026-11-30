#include "aqua/emote_wheel.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <unordered_map>
#include <numbers>
#include <string_view>
#include <utility>

namespace aqua::emotes {
namespace {

constexpr std::size_t visible_emotes = 8;
constexpr float open_duration_seconds = 0.15f;
constexpr float dead_zone_fraction = 0.42f;

std::vector<std::string_view> split_tabs(std::string_view line) {
    std::vector<std::string_view> fields;
    std::size_t start = 0;
    while (true) {
        const auto separator = line.find('\t', start);
        fields.push_back(line.substr(start, separator == std::string_view::npos
                                                ? line.size() - start
                                                : separator - start));
        if (separator == std::string_view::npos) break;
        start = separator + 1;
    }
    return fields;
}

template <typename Number>
bool parse_number(std::string_view input, Number& output) {
    const auto [end, error] = std::from_chars(input.data(), input.data() + input.size(), output);
    return error == std::errc{} && end == input.data() + input.size();
}

ui::Color alpha(ui::Color color, float opacity) {
    color.alpha = static_cast<std::uint8_t>(
        std::clamp(opacity, 0.0f, 1.0f) * static_cast<float>(color.alpha));
    return color;
}

ui::Point rotated_end(ui::Point start, float length, float angle_degrees,
                      float vertical_offset = 0.0f) {
    const float radians = angle_degrees * std::numbers::pi_v<float> / 180.0f;
    return {start.x + std::sin(radians) * length,
            start.y + std::cos(radians) * length + vertical_offset};
}

} // namespace

TriggerResult UnsupportedEmoteTrigger::trigger(std::string_view emote_id) {
    return {false, "Game-side animation trigger unavailable for " + std::string(emote_id) + "."};
}

void LocalLoopbackEmoteBroadcast::publish(std::string_view emote_id) {
    const auto listeners = listeners_;
    for (const auto& listener : listeners) {
        if (listener) listener(emote_id);
    }
}

void LocalLoopbackEmoteBroadcast::subscribe(Listener listener) {
    if (listener) listeners_.push_back(std::move(listener));
}

bool EmoteWheel::load_catalog(const std::filesystem::path& path, std::string& error) {
    error.clear();
    emotes_.clear();
    hover_progress_.clear();
    selected_index_ = static_cast<std::size_t>(-1);
    page_ = 0;
    status_message_.clear();
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "Owned emote catalog is missing. Build and install the emote pack from the launcher.";
        return false;
    }

    std::string line;
    if (!std::getline(input, line) || line != "AQUA_EMOTE_WHEEL\t1") {
        error = "Unsupported or invalid emote wheel catalog header.";
        return false;
    }

    std::vector<Emote> parsed;
    std::unordered_map<std::string, std::size_t> indices;
    std::size_t line_number = 1;
    while (std::getline(input, line)) {
        ++line_number;
        if (line.empty()) continue;
        const auto fields = split_tabs(line);
        if (fields[0] == "E") {
            unsigned looped{};
            float length{};
            if (fields.size() != 7 || fields[1].empty() ||
                !parse_number(fields[4], looped) || looped > 1 ||
                !parse_number(fields[5], length) || !std::isfinite(length) || length < 0.0f) {
                error = "Invalid emote catalog record at line " + std::to_string(line_number) + ".";
                return false;
            }
            const auto relative_icon = std::filesystem::u8path(fields[6].begin(), fields[6].end());
            if (relative_icon.empty() || relative_icon.is_absolute() ||
                relative_icon.has_root_name() ||
                std::any_of(relative_icon.begin(), relative_icon.end(),
                            [](const auto& part) { return part == L".."; })) {
                error = "Invalid emote icon path at line " + std::to_string(line_number) + ".";
                return false;
            }
            Emote emote;
            emote.id = fields[1];
            emote.name = fields[2];
            emote.author = fields[3];
            emote.icon_path = path.parent_path() / relative_icon;
            emote.looped = looped != 0;
            emote.length_seconds = length;
            if (indices.contains(emote.id)) {
                error = "Duplicate emote id at catalog line " + std::to_string(line_number) + ".";
                return false;
            }
            indices.emplace(emote.id, parsed.size());
            parsed.push_back(std::move(emote));
        } else if (fields[0] == "K") {
            int tick{};
            std::array<float, 6> values{};
            if (fields.size() != 10 || !parse_number(fields[2], tick) || tick < 0) {
                error = "Invalid preview key at catalog line " + std::to_string(line_number) + ".";
                return false;
            }
            const auto index = indices.find(std::string(fields[1]));
            if (index == indices.end() || fields[3].empty()) {
                error = "Preview key references an unknown emote at line " +
                        std::to_string(line_number) + ".";
                return false;
            }
            for (std::size_t i = 0; i < values.size(); ++i) {
                if (!parse_number(fields[4 + i], values[i]) || !std::isfinite(values[i])) {
                    error = "Invalid preview transform at catalog line " +
                            std::to_string(line_number) + ".";
                    return false;
                }
            }
            auto& frames = parsed[index->second].frames;
            if (frames.empty() || frames.back().tick != tick) frames.push_back({tick, {}});
            frames.back().bones[std::string(fields[3])] = {
                values[0], values[1], values[2], values[3], values[4], values[5]
            };
        } else {
            error = "Unknown emote catalog record at line " + std::to_string(line_number) + ".";
            return false;
        }
    }
    if (input.bad()) {
        error = "Unable to read the complete emote wheel catalog.";
        return false;
    }

    emotes_ = std::move(parsed);
    hover_progress_.assign(emotes_.size(), 0.0f);
    selected_index_ = static_cast<std::size_t>(-1);
    page_ = 0;
    page_transition_ = 1.0f;
    status_message_.clear();
    return true;
}

void EmoteWheel::open() noexcept {
    target_open_ = true;
    status_message_.clear();
}

void EmoteWheel::cancel() noexcept {
    target_open_ = false;
    selected_index_ = static_cast<std::size_t>(-1);
}

void EmoteWheel::select_current(EmoteTrigger& trigger, EmoteBroadcast* broadcast) {
    const auto selected = selected_index_;
    target_open_ = false;
    selected_index_ = static_cast<std::size_t>(-1);
    if (selected >= emotes_.size()) return;
    const auto result = trigger.trigger(emotes_[selected].id);
    if (result.triggered && broadcast != nullptr)
        broadcast->publish(emotes_[selected].id);
    status_message_ = result.triggered ? "Emote triggered." : result.message;
}

void EmoteWheel::update_pointer(float x, float y, ui::Viewport viewport) noexcept {
    pointer_x_ = x;
    pointer_y_ = y;
    if (!target_open_ || emotes_.empty()) {
        selected_index_ = static_cast<std::size_t>(-1);
        return;
    }
    const float center_x = viewport.width * 0.5f;
    const float center_y = viewport.height * 0.5f;
    const float dx = x - center_x;
    const float dy = y - center_y;
    const float radius = std::min(viewport.width, viewport.height) * 0.28f;
    if (std::hypot(dx, dy) < radius * dead_zone_fraction) {
        selected_index_ = static_cast<std::size_t>(-1);
        return;
    }

    float angle = std::atan2(dy, dx) + std::numbers::pi_v<float> * 0.5f;
    if (angle < 0.0f) angle += 2.0f * std::numbers::pi_v<float>;
    const auto count = std::min(visible_emotes, emotes_.size() - page_ * visible_emotes);
    const auto segment = static_cast<std::size_t>(
        angle / (2.0f * std::numbers::pi_v<float>) * static_cast<float>(count));
    selected_index_ = page_ * visible_emotes + std::min(segment, count - 1);
}

void EmoteWheel::select_number(unsigned number) noexcept {
    if (!target_open_ || number == 0 || number > visible_emotes) return;
    const auto index = page_ * visible_emotes + number - 1;
    if (index < emotes_.size()) selected_index_ = index;
}

void EmoteWheel::change_page(int direction) noexcept {
    if (!target_open_ || emotes_.size() <= visible_emotes || direction == 0) return;
    const auto page_count = (emotes_.size() + visible_emotes - 1) / visible_emotes;
    if (direction > 0) page_ = (page_ + 1) % page_count;
    else page_ = page_ == 0 ? page_count - 1 : page_ - 1;
    selected_index_ = static_cast<std::size_t>(-1);
    page_transition_ = 0.0f;
}

PreviewBone EmoteWheel::sample_bone(const Emote& emote, std::string_view name,
                                    float tick) const noexcept {
    if (emote.frames.empty()) return {};
    const auto upper = std::lower_bound(
        emote.frames.begin(), emote.frames.end(), tick,
        [](const PreviewFrame& frame, float value) { return static_cast<float>(frame.tick) < value; });
    const auto read = [name](const PreviewFrame& frame) -> const PreviewBone* {
        const auto found = frame.bones.find(name);
        return found == frame.bones.end() ? nullptr : &found->second;
    };
    if (upper == emote.frames.begin()) {
        const auto* bone = read(*upper);
        return bone == nullptr ? PreviewBone{} : *bone;
    }
    if (upper == emote.frames.end()) {
        const auto* bone = read(emote.frames.back());
        return bone == nullptr ? PreviewBone{} : *bone;
    }
    const auto* after = read(*upper);
    const auto* before = read(*(upper - 1));
    if (before == nullptr) return after == nullptr ? PreviewBone{} : *after;
    if (after == nullptr) return *before;
    const float span = static_cast<float>(upper->tick - (upper - 1)->tick);
    const float fraction = span > 0.0f
        ? std::clamp((tick - static_cast<float>((upper - 1)->tick)) / span, 0.0f, 1.0f)
        : 0.0f;
    const auto blend = [fraction](float start, float end) {
        return start + (end - start) * fraction;
    };
    return {
        blend(before->x, after->x),
        blend(before->y, after->y),
        blend(before->z, after->z),
        blend(before->pitch, after->pitch),
        blend(before->yaw, after->yaw),
        blend(before->roll, after->roll)
    };
}

void EmoteWheel::draw_preview(ui::Canvas& canvas, const Emote& emote, ui::Point center,
                              float scale, float tick, ui::Color ink) {
    const auto body = sample_bone(emote, "body", tick);
    const auto head = sample_bone(emote, "head", tick);
    const auto right_arm = sample_bone(emote, "rightArm", tick);
    const auto left_arm = sample_bone(emote, "leftArm", tick);
    const auto right_leg = sample_bone(emote, "rightLeg", tick);
    const auto left_leg = sample_bone(emote, "leftLeg", tick);
    const float shift_x = body.x * 1.4f * scale;
    const float shift_y = body.y * 1.4f * scale;
    const float torso_angle = body.roll + body.yaw * 0.35f;
    const ui::Point pelvis{center.x + shift_x, center.y + 24.0f * scale + shift_y};
    const ui::Point shoulders = rotated_end(pelvis, 47.0f * scale, torso_angle + 180.0f);
    const ui::Point head_center = rotated_end(
        shoulders, 26.0f * scale, torso_angle + 180.0f,
        head.y * 0.8f * scale);

    const ui::Rect head_box{head_center.x - 12.0f * scale, head_center.y - 12.0f * scale,
                            24.0f * scale, 24.0f * scale};
    const ui::Rect body_box{center.x - 15.0f * scale + shift_x,
                            center.y - 14.0f * scale + shift_y,
                            30.0f * scale, 48.0f * scale};
    canvas.stroke_rounded_rect(head_box, ink, 2.0f * scale, 1.8f * scale);
    canvas.stroke_rounded_rect(body_box, ink, 3.0f * scale, 1.8f * scale);

    const auto draw_limb = [&](ui::Point start, float length, float base_angle,
                               const PreviewBone& bone, float width) {
        const float rotation = bone.roll + bone.yaw * 0.35f;
        const float pitch_offset = bone.pitch * 0.04f * scale;
        const auto end = rotated_end(start, length, base_angle + rotation, pitch_offset);
        canvas.line(start, end, ink, width * scale);
        canvas.fill_rounded_rect({end.x - 2.3f * scale, end.y - 2.3f * scale,
                                  4.6f * scale, 4.6f * scale}, ink, 2.3f * scale);
    };

    const ui::Point right_shoulder{shoulders.x + 14.0f * scale, shoulders.y + 8.0f * scale};
    const ui::Point left_shoulder{shoulders.x - 14.0f * scale, shoulders.y + 8.0f * scale};
    const ui::Point right_hip{pelvis.x + 8.0f * scale, pelvis.y};
    const ui::Point left_hip{pelvis.x - 8.0f * scale, pelvis.y};
    draw_limb(right_shoulder, 35.0f, 35.0f, right_arm, 2.3f);
    draw_limb(left_shoulder, 35.0f, -35.0f, left_arm, 2.3f);
    draw_limb(right_hip, 39.0f, 18.0f, right_leg, 2.5f);
    draw_limb(left_hip, 39.0f, -18.0f, left_leg, 2.5f);
}

void EmoteWheel::render(ui::Canvas& canvas, ui::Viewport viewport, float delta_seconds,
                        bool animations_enabled) {
    const float safe_delta = std::clamp(delta_seconds, 0.0f, 0.05f);
    if (animations_enabled) {
        const float amount = 1.0f - std::pow(0.001f, safe_delta / open_duration_seconds);
        open_progress_ += ((target_open_ ? 1.0f : 0.0f) - open_progress_) * amount;
        if (!target_open_ && open_progress_ < 0.001f) open_progress_ = 0.0f;
        page_transition_ = std::min(
            1.0f, page_transition_ + safe_delta / open_duration_seconds);
        for (std::size_t index = 0; index < hover_progress_.size(); ++index) {
            const bool hovered = target_open_ && index == selected_index_;
            const float target = hovered ? 1.0f : 0.0f;
            hover_progress_[index] += (target - hover_progress_[index]) * amount;
        }
    } else {
        open_progress_ = target_open_ ? 1.0f : 0.0f;
        page_transition_ = 1.0f;
        for (std::size_t index = 0; index < hover_progress_.size(); ++index)
            hover_progress_[index] = target_open_ && index == selected_index_ ? 1.0f : 0.0f;
    }
    if (!render_active() || viewport.width <= 0.0f || viewport.height <= 0.0f) return;

    const float scale = std::clamp(std::min(viewport.width, viewport.height) / 900.0f, 0.72f, 1.35f);
    const ui::Point center{viewport.width * 0.5f, viewport.height * 0.5f};
    const float radius = std::min(viewport.width, viewport.height) * 0.28f;
    const float inner_radius = radius * 0.70f;
    canvas.fill_rounded_rect({0.0f, 0.0f, viewport.width, viewport.height},
                             alpha({0, 0, 0, 150}, open_progress_), 0.0f);
    const auto ink = alpha({255, 255, 255, 255}, open_progress_);
    const auto muted = alpha({145, 145, 145, 255}, open_progress_);
    const auto stroke_circle = [&](float circle_radius, ui::Color color, float thickness) {
        constexpr unsigned segments = 64;
        for (unsigned index = 0; index < segments; ++index) {
            const float a = static_cast<float>(index) * 2.0f * std::numbers::pi_v<float> /
                            static_cast<float>(segments);
            const float b = static_cast<float>(index + 1) * 2.0f * std::numbers::pi_v<float> /
                            static_cast<float>(segments);
            canvas.line({center.x + std::cos(a) * circle_radius, center.y + std::sin(a) * circle_radius},
                        {center.x + std::cos(b) * circle_radius, center.y + std::sin(b) * circle_radius},
                        color, thickness);
        }
    };
    stroke_circle(radius, muted, 1.4f * scale);
    stroke_circle(inner_radius, alpha({80, 80, 80, 255}, open_progress_), 1.0f * scale);

    if (emotes_.empty()) {
        canvas.text({center.x - 90.0f * scale, center.y - 12.0f * scale},
                    "No converted emotes", 17.0f * scale, ink, ui::TextWeight::semibold);
        canvas.text({center.x - 133.0f * scale, center.y + 16.0f * scale},
                    "Build the emote pack in Aqua Bedrock.", 11.0f * scale,
                    muted, ui::TextWeight::regular);
        return;
    }

    const auto count = std::min(visible_emotes, emotes_.size() - page_ * visible_emotes);
    const float segment_angle = 2.0f * std::numbers::pi_v<float> / static_cast<float>(count);
    const float page_opacity = 1.0f - std::pow(1.0f - page_transition_, 3.0f);
    for (std::size_t index = 0; index < count; ++index) {
        const float angle = static_cast<float>(index) * segment_angle -
                            std::numbers::pi_v<float> * 0.5f;
        const float boundary = angle;
        canvas.line({center.x + std::cos(boundary) * inner_radius,
                     center.y + std::sin(boundary) * inner_radius},
                    {center.x + std::cos(boundary) * radius,
                     center.y + std::sin(boundary) * radius},
                    muted, 1.0f * scale);
        const auto global_index = page_ * visible_emotes + index;
        const float hover = hover_progress_[global_index];
        if (hover > 0.001f) {
            constexpr unsigned arc_segments = 8;
            const float inset = segment_angle * 0.06f;
            for (unsigned arc = 0; arc < arc_segments; ++arc) {
                const float a = angle + inset +
                    (segment_angle - inset * 2.0f) * static_cast<float>(arc) / arc_segments;
                const float b = angle + inset +
                    (segment_angle - inset * 2.0f) * static_cast<float>(arc + 1) / arc_segments;
                canvas.line({center.x + std::cos(a) * radius, center.y + std::sin(a) * radius},
                            {center.x + std::cos(b) * radius, center.y + std::sin(b) * radius},
                            alpha(ink, hover), (2.0f + 3.0f * hover) * scale);
            }
        }
        const float middle = angle + segment_angle * 0.5f;
        const float label_radius = radius * 0.88f;
        const float icon_radius = inner_radius + 16.0f * scale;
        const auto& emote = emotes_[global_index];
        const ui::Point icon_center{center.x + std::cos(middle) * icon_radius,
                                    center.y + std::sin(middle) * icon_radius};
        const float icon_size = 20.0f * scale;
        canvas.draw_image_file(
            emote.icon_path,
            {icon_center.x - icon_size * 0.5f, icon_center.y - icon_size * 0.5f,
             icon_size, icon_size},
            ui::ImageFit::contain,
            open_progress_ * page_opacity * (0.65f + hover * 0.35f));
        const auto metrics = canvas.measure_text(
            emote.name, {15.0f * scale, ink, ui::TextWeight::regular});
        canvas.text({center.x + std::cos(middle) * label_radius - metrics.width * 0.5f,
                     center.y + std::sin(middle) * label_radius - metrics.height * 0.5f},
                    emote.name, 15.0f * scale,
                    alpha(hover > 0.5f ? ink : muted, page_opacity),
                    hover > 0.5f ? ui::TextWeight::semibold : ui::TextWeight::regular);
    }

    if (selected_index_ < emotes_.size()) {
        const auto& emote = emotes_[selected_index_];
        if (target_open_ && emote.length_seconds > 0.0f) {
            preview_time_ += safe_delta;
            if (emote.looped) {
                preview_time_ = std::fmod(preview_time_, emote.length_seconds);
            } else {
                preview_time_ = std::min(preview_time_, emote.length_seconds);
            }
        }
        const ui::Rect preview{center.x - 52.0f * scale, center.y - 66.0f * scale,
                               104.0f * scale, 104.0f * scale};
        if (!emote.frames.empty()) {
            draw_preview(canvas, emote, {center.x, center.y - 14.0f * scale}, scale,
                         preview_time_ * 20.0f, ink);
        } else if (!canvas.draw_image_file(emote.icon_path, preview, ui::ImageFit::contain,
                                           open_progress_)) {
            canvas.text({center.x - 54.0f * scale, center.y - 10.0f * scale},
                        "Preview unavailable", 11.0f * scale, muted, ui::TextWeight::regular);
        }
        const auto name_metrics = canvas.measure_text(
            emote.name, {14.0f * scale, ink, ui::TextWeight::semibold});
        canvas.text({center.x - name_metrics.width * 0.5f,
                     center.y + 69.0f * scale},
                    emote.name, 14.0f * scale, ink, ui::TextWeight::semibold);
        const auto author_metrics = canvas.measure_text(
            emote.author, {10.0f * scale, muted, ui::TextWeight::regular});
        canvas.text({center.x - author_metrics.width * 0.5f,
                     center.y + 85.0f * scale},
                    emote.author, 10.0f * scale, muted, ui::TextWeight::regular);
    } else {
        const auto hint = canvas.measure_text(
            "Move to select", {13.0f * scale, ink, ui::TextWeight::regular});
        canvas.text({center.x - hint.width * 0.5f, center.y - hint.height * 0.5f},
                    "Move to select", 13.0f * scale, ink, ui::TextWeight::regular);
    }
    if (emotes_.size() > visible_emotes) {
        const std::string page = std::to_string(page_ + 1) + " / " +
            std::to_string((emotes_.size() + visible_emotes - 1) / visible_emotes);
        const auto metrics = canvas.measure_text(page, {11.0f * scale, muted, ui::TextWeight::regular});
        canvas.text({center.x - metrics.width * 0.5f, center.y + radius + 16.0f * scale},
                    page, 11.0f * scale, muted, ui::TextWeight::regular);
    }
    if (!status_message_.empty()) {
        const auto metrics = canvas.measure_text(
            status_message_, {11.0f * scale, muted, ui::TextWeight::regular, ui::ui_font_family,
                              viewport.width - 24.0f * scale});
        canvas.text({center.x - metrics.width * 0.5f, center.y + radius + 34.0f * scale},
                    status_message_, 11.0f * scale, muted, ui::TextWeight::regular);
    }
}

} // namespace aqua::emotes
