#include "imgui_canvas.hpp"

#define NANOSVG_IMPLEMENTATION
#include <nanosvg.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace aqua::hook {

IconStore::~IconStore() { clear(); }

void IconStore::clear() noexcept {
    for (auto& image : images_) {
        if (image != nullptr) nsvgDelete(image);
        image = nullptr;
    }
}

void IconStore::load_all(const std::filesystem::path& resource_root) {
    clear();
    for (const auto& descriptor : ui::aqua_ui_resources()) {
        if (descriptor.kind != ui::ResourceKind::svg_icon) continue;
        const auto path = resource_root / std::filesystem::path(std::string(descriptor.relative_path));
        // nsvgParseFromFile wants a narrow path; icon paths are ASCII resource names,
        // but the install directory may not be, so read the bytes ourselves.
        FILE* file = nullptr;
#if defined(_WIN32)
        file = _wfopen(path.c_str(), L"rb");
#else
        file = std::fopen(path.string().c_str(), "rb");
#endif
        if (file == nullptr) continue;
        std::string text;
        char buffer[4096];
        std::size_t read = 0;
        while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) text.append(buffer, read);
        std::fclose(file);
        // nsvgParse mutates its input and needs a NUL terminator.
        images_[static_cast<std::size_t>(descriptor.id)] = nsvgParse(text.data(), "px", 96.0f);
    }
}

bool IconStore::draw(ImDrawList& list, ui::ResourceId id, ImVec2 min, ImVec2 max,
                     ImU32 color) const {
    const auto index = static_cast<std::size_t>(id);
    if (index >= images_.size() || images_[index] == nullptr) return false;
    const NSVGimage* image = images_[index];
    if (image->width <= 0.0f || image->height <= 0.0f) return false;
    const float scale = std::min((max.x - min.x) / image->width, (max.y - min.y) / image->height);
    const ImVec2 offset{min.x + ((max.x - min.x) - image->width * scale) * 0.5f,
                        min.y + ((max.y - min.y) - image->height * scale) * 0.5f};
    for (const NSVGshape* shape = image->shapes; shape != nullptr; shape = shape->next) {
        if ((shape->flags & NSVG_FLAGS_VISIBLE) == 0) continue;
        const bool stroke = shape->stroke.type == NSVG_PAINT_COLOR;
        const bool fill = shape->fill.type == NSVG_PAINT_COLOR;
        if (!stroke && !fill) continue;
        for (const NSVGpath* path = shape->paths; path != nullptr; path = path->next) {
            if (path->npts < 2) continue;
            const auto point = [&](int i) {
                return ImVec2{offset.x + path->pts[i * 2] * scale, offset.y + path->pts[i * 2 + 1] * scale};
            };
            list.PathClear();
            list.PathLineTo(point(0));
            for (int i = 1; i + 2 < path->npts; i += 3)
                list.PathBezierCubicCurveTo(point(i), point(i + 1), point(i + 2));
            if (fill) {
                list.PathFillConcave(color);
            } else {
                list.PathStroke(color, path->closed ? ImDrawFlags_Closed : 0,
                                std::max(1.0f, shape->strokeWidth * scale));
            }
        }
    }
    return true;
}

void ImGuiCanvas::begin(ImDrawList* list, float scale, ImFont* regular, ImFont* semibold,
                        const IconStore* icons, ImTextureID frost_texture) noexcept {
    list_ = list;
    scale_ = scale > 0.0f ? scale : 1.0f;
    regular_ = regular;
    semibold_ = semibold != nullptr ? semibold : regular;
    icons_ = icons;
    frost_texture_ = frost_texture;
}

ImU32 ImGuiCanvas::pack(ui::Color color) noexcept {
    return IM_COL32(color.red, color.green, color.blue, color.alpha);
}

ImFont* ImGuiCanvas::font_for(ui::TextWeight weight) const noexcept {
    return weight == ui::TextWeight::semibold ? semibold_ : regular_;
}

void ImGuiCanvas::fill_rounded_rect(ui::Rect rect, ui::Color color, float radius) {
    if (list_ == nullptr || color.alpha == 0) return;
    list_->AddRectFilled(px(rect.x, rect.y), px(rect.x + rect.width, rect.y + rect.height),
                         pack(color), radius * scale_);
}

void ImGuiCanvas::stroke_rounded_rect(ui::Rect rect, ui::Color color, float radius, float thickness) {
    if (list_ == nullptr || color.alpha == 0) return;
    // Inset by half the stroke so the outline stays inside the rect, like Direct2D inner strokes
    // used by the harness renderer.
    const float half = thickness * 0.5f;
    list_->AddRect(px(rect.x + half, rect.y + half),
                   px(rect.x + rect.width - half, rect.y + rect.height - half), pack(color),
                   std::max(0.0f, radius - half) * scale_, ImDrawFlags_None,
                   std::max(1.0f, thickness * scale_));
}

void ImGuiCanvas::line(ui::Point from, ui::Point to, ui::Color color, float thickness) {
    if (list_ == nullptr || color.alpha == 0) return;
    list_->AddLine(px(from.x, from.y), px(to.x, to.y), pack(color),
                   std::max(1.0f, thickness * scale_));
}

void ImGuiCanvas::draw_text(ui::Point origin, std::string_view value, const ui::TextStyle& style) {
    ImFont* font = font_for(style.weight);
    if (list_ == nullptr || font == nullptr || value.empty() || style.color.alpha == 0) return;
    const float wrap = style.wrap ? style.max_width * scale_ : 0.0f;
    list_->AddText(font, style.size * scale_, px(origin.x, origin.y), pack(style.color),
                   value.data(), value.data() + value.size(), wrap);
}

ui::TextMetrics ImGuiCanvas::measure_text(std::string_view value, const ui::TextStyle& style) {
    ImFont* font = font_for(style.weight);
    if (font == nullptr || value.empty()) return {0.0f, style.size, style.size * 0.8f};
    const float size = style.size * scale_;
    const float wrap = style.wrap ? style.max_width * scale_ : 0.0f;
    const ImVec2 extent = font->CalcTextSizeA(size, 100000.0f, wrap, value.data(),
                                               value.data() + value.size());
    const ImFontBaked* baked = font->GetFontBaked(size);
    const float ascent = baked != nullptr ? baked->Ascent : size * 0.8f;
    return {extent.x / scale_, extent.y / scale_, ascent / scale_};
}

bool ImGuiCanvas::draw_icon(ui::ResourceId id, ui::Rect rect, ui::Color color) {
    if (list_ == nullptr || icons_ == nullptr || color.alpha == 0) return false;
    return icons_->draw(*list_, id, px(rect.x, rect.y),
                        px(rect.x + rect.width, rect.y + rect.height), pack(color));
}

void ImGuiCanvas::draw_frost_backdrop(ui::Rect rect, float radius, float opacity) {
    if (list_ == nullptr || frost_texture_ == ImTextureID_Invalid ||
        !std::isfinite(opacity) || opacity <= 0.0f) return;
    const float alpha = std::clamp(opacity, 0.0f, 1.0f);
    const auto tint = IM_COL32(255, 255, 255, static_cast<int>(alpha * 255.0f));
    list_->AddImageRounded(ImTextureRef(frost_texture_), px(rect.x, rect.y),
        px(rect.x + rect.width, rect.y + rect.height), {0.0f, 0.0f}, {1.0f, 1.0f},
        tint, std::max(0.0f, radius * scale_));
}

void ImGuiCanvas::push_clip(ui::Rect rect) {
    if (list_ == nullptr) return;
    list_->PushClipRect(px(rect.x, rect.y), px(rect.x + rect.width, rect.y + rect.height), true);
}

void ImGuiCanvas::pop_clip() {
    if (list_ != nullptr) list_->PopClipRect();
}

} // namespace aqua::hook
