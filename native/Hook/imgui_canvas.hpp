#pragma once

#include "aqua/clickgui.hpp"

#include <imgui.h>

#include <array>
#include <filesystem>

struct NSVGimage;

namespace aqua::hook {

// Texture-free SVG icon renderer. Aqua's icons are stroke-only vector shapes,
// so they are drawn straight into the ImGui draw list (works on DX11 and DX12
// without any texture upload path).
class IconStore {
public:
    IconStore() = default;
    IconStore(const IconStore&) = delete;
    IconStore& operator=(const IconStore&) = delete;
    ~IconStore();

    void load_all(const std::filesystem::path& resource_root);
    void clear() noexcept;
    bool draw(ImDrawList& list, ui::ResourceId id, ImVec2 min, ImVec2 max, ImU32 color) const;

private:
    std::array<NSVGimage*, static_cast<std::size_t>(ui::ResourceId::count)> images_{};
};

// aqua::ui::Canvas implemented on an ImGui draw list. All coordinates coming
// from the ClickGUI are in logical units and are multiplied by `scale`.
class ImGuiCanvas final : public ui::Canvas {
public:
    void begin(ImDrawList* list, float scale, ImFont* regular, ImFont* semibold,
               const IconStore* icons, ImTextureID frost_texture = ImTextureID_Invalid) noexcept;

    void fill_rounded_rect(ui::Rect rect, ui::Color color, float radius) override;
    void stroke_rounded_rect(ui::Rect rect, ui::Color color, float radius, float thickness) override;
    void line(ui::Point from, ui::Point to, ui::Color color, float thickness) override;
    void draw_text(ui::Point origin, std::string_view value, const ui::TextStyle& style) override;
    ui::TextMetrics measure_text(std::string_view value, const ui::TextStyle& style) override;
    bool draw_icon(ui::ResourceId id, ui::Rect rect, ui::Color color) override;
    void draw_frost_backdrop(ui::Rect rect, float radius, float opacity) override;
    void push_clip(ui::Rect rect) override;
    void pop_clip() override;

private:
    ImFont* font_for(ui::TextWeight weight) const noexcept;
    static ImU32 pack(ui::Color color) noexcept;
    ImVec2 px(float x, float y) const noexcept { return {x * scale_, y * scale_}; }

    ImDrawList* list_{};
    float scale_{1.0f};
    ImFont* regular_{};
    ImFont* semibold_{};
    const IconStore* icons_{};
    ImTextureID frost_texture_{ImTextureID_Invalid};
};

} // namespace aqua::hook
