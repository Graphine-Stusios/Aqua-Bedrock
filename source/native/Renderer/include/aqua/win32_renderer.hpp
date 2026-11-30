#pragma once

#include "aqua/clickgui.hpp"
#include "aqua/resource_catalog.hpp"

#include <Windows.h>

#include <memory>
#include <string>
#include <string_view>

namespace aqua::ui {

class Win32Renderer final : public Canvas, public ResourceBackend {
public:
    Win32Renderer();
    ~Win32Renderer() override;

    Win32Renderer(const Win32Renderer&) = delete;
    Win32Renderer& operator=(const Win32Renderer&) = delete;

    bool initialize(HWND window, float dpi, std::string& error);
    bool resize(UINT width, UINT height, float dpi) noexcept;
    bool begin_frame(Color clear_color) noexcept;
    HRESULT end_frame() noexcept;
    void shutdown() noexcept;
    bool ready() const noexcept;

    ResourceLoadResult load(std::string_view resource_root,
                            const ResourceDescriptor& descriptor) override;
    void unload(ResourceId id) noexcept override;

    void fill_rounded_rect(Rect rect, Color color, float radius) override;
    void stroke_rounded_rect(Rect rect, Color color, float radius, float thickness) override;
    void line(Point from, Point to, Color color, float thickness) override;
    void draw_text(Point origin, std::string_view value, const TextStyle& style) override;
    bool draw_image(ResourceId id, Rect destination, ImageFit fit, float opacity) override;
    bool draw_icon(ResourceId id, Rect destination, Color tint) override;
    void push_clip(Rect rect) override;
    void pop_clip() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace aqua::ui
