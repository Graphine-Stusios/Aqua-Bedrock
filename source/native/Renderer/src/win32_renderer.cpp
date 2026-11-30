#include "aqua/win32_renderer.hpp"

#include <d2d1_3.h>
#include <d2d1helper.h>
#include <d3d11.h>
#include <dwrite.h>
#include <dxgi1_3.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace aqua::ui {
namespace {

using Microsoft::WRL::ComPtr;

constexpr std::size_t text_cache_limit = 512;
constexpr std::size_t brush_cache_limit = 512;

std::wstring widen_utf8(std::string_view text) {
    if (text.empty()) return {};
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0);
    if (count <= 0) return {};
    std::wstring result(static_cast<std::size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                        static_cast<int>(text.size()), result.data(), count);
    return result;
}

std::string hresult_message(HRESULT result, std::string_view operation) {
    return std::string(operation) + " failed (HRESULT " + std::to_string(
        static_cast<unsigned long>(result)) + ").";
}

D2D1_COLOR_F to_d2d(Color color) noexcept {
    constexpr float channel_scale = 1.0f / 255.0f;
    return D2D1::ColorF(color.red * channel_scale, color.green * channel_scale,
                        color.blue * channel_scale, color.alpha * channel_scale);
}

bool valid_rect(Rect rect) noexcept {
    return std::isfinite(rect.x) && std::isfinite(rect.y) &&
           std::isfinite(rect.width) && std::isfinite(rect.height) &&
           rect.width > 0.0f && rect.height > 0.0f;
}

bool valid_relative_path(const std::filesystem::path& path) {
    if (path.empty() || path.is_absolute() || path.has_root_name()) return false;
    for (const auto& part : path) {
        if (part == L"..") return false;
    }
    return true;
}

} // namespace

struct Win32Renderer::Impl {
    struct TextEntry {
        std::string text;
        std::wstring family;
        float size{};
        DWRITE_FONT_WEIGHT weight{};
        std::uint64_t last_used{};
        ComPtr<IDWriteTextLayout> layout;
    };

    HWND window{};
    float dpi{96.0f};
    UINT width{};
    UINT height{};
    bool drawing{};
    std::uint64_t frame_index{};
    std::size_t clip_depth{};
    std::array<D2D1_RECT_F, 24> clips{};

    ComPtr<ID3D11Device> d3d_device;
    ComPtr<ID3D11DeviceContext> d3d_context;
    ComPtr<IDXGIFactory2> dxgi_factory;
    ComPtr<IDXGISwapChain1> swap_chain;
    ComPtr<ID2D1Factory1> d2d_factory;
    ComPtr<ID2D1Device> d2d_device;
    ComPtr<ID2D1DeviceContext5> d2d_context;
    ComPtr<ID2D1Bitmap1> back_buffer;
    ComPtr<IDWriteFactory> write_factory;
    ComPtr<IWICImagingFactory> wic_factory;

    std::unordered_map<ResourceId, ComPtr<ID2D1Bitmap1>> bitmaps;
    std::unordered_map<ResourceId, ComPtr<ID2D1SvgDocument>> svg_documents;
    std::unordered_map<ResourceId, ComPtr<ID2D1BitmapBrush>> texture_brushes;
    std::unordered_map<std::uint32_t, ComPtr<ID2D1SolidColorBrush>> brushes;
    std::vector<TextEntry> text_layouts;

    HRESULT create_device_resources() {
        constexpr std::array<D3D_FEATURE_LEVEL, 3> feature_levels{
            D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0
        };
        D3D_FEATURE_LEVEL selected_level{};
        HRESULT result = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            feature_levels.data(), static_cast<UINT>(feature_levels.size()), D3D11_SDK_VERSION,
            &d3d_device, &selected_level, &d3d_context);
        if (FAILED(result)) {
            result = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                feature_levels.data(), static_cast<UINT>(feature_levels.size()), D3D11_SDK_VERSION,
                &d3d_device, &selected_level, &d3d_context);
        }
        if (FAILED(result)) return result;

        result = CreateDXGIFactory1(IID_PPV_ARGS(&dxgi_factory));
        if (FAILED(result)) return result;

        DXGI_SWAP_CHAIN_DESC1 swap_desc{};
        swap_desc.Width = std::max(width, 1U);
        swap_desc.Height = std::max(height, 1U);
        swap_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        swap_desc.SampleDesc.Count = 1;
        swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        swap_desc.BufferCount = 2;
        swap_desc.Scaling = DXGI_SCALING_STRETCH;
        swap_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        swap_desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        result = dxgi_factory->CreateSwapChainForHwnd(
            d3d_device.Get(), window, &swap_desc, nullptr, nullptr, &swap_chain);
        if (FAILED(result)) return result;
        dxgi_factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);

        D2D1_FACTORY_OPTIONS factory_options{};
#if defined(_DEBUG)
        factory_options.debugLevel = D2D1_DEBUG_LEVEL_INFORMATION;
#endif
        result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                   __uuidof(ID2D1Factory1), &factory_options,
                                   reinterpret_cast<void**>(d2d_factory.GetAddressOf()));
        if (FAILED(result)) return result;

        ComPtr<IDXGIDevice> dxgi_device;
        result = d3d_device.As(&dxgi_device);
        if (FAILED(result)) return result;
        result = d2d_factory->CreateDevice(dxgi_device.Get(), &d2d_device);
        if (FAILED(result)) return result;
        ComPtr<ID2D1DeviceContext> base_context;
        result = d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &base_context);
        if (FAILED(result)) return result;
        result = base_context.As(&d2d_context);
        if (FAILED(result)) return result;
        d2d_context->SetDpi(dpi, dpi);

        result = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(write_factory.GetAddressOf()));
        if (FAILED(result)) return result;

        result = CoCreateInstance(CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&wic_factory));
        if (FAILED(result)) {
            result = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&wic_factory));
        }
        if (FAILED(result)) return result;
        return create_back_buffer();
    }

    HRESULT create_back_buffer() {
        back_buffer.Reset();
        ComPtr<IDXGISurface> surface;
        HRESULT result = swap_chain->GetBuffer(0, IID_PPV_ARGS(&surface));
        if (FAILED(result)) return result;
        const auto properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            dpi, dpi);
        result = d2d_context->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &back_buffer);
        if (SUCCEEDED(result)) d2d_context->SetTarget(back_buffer.Get());
        return result;
    }

    ID2D1SolidColorBrush* brush(Color color) {
        color.alpha = static_cast<std::uint8_t>((color.alpha / 8U) * 8U);
        const std::uint32_t key = (static_cast<std::uint32_t>(color.red) << 24) |
                                  (static_cast<std::uint32_t>(color.green) << 16) |
                                  (static_cast<std::uint32_t>(color.blue) << 8) | color.alpha;
        const auto found = brushes.find(key);
        if (found != brushes.end()) return found->second.Get();
        if (brushes.size() >= brush_cache_limit) brushes.clear();
        ComPtr<ID2D1SolidColorBrush> result;
        if (FAILED(d2d_context->CreateSolidColorBrush(to_d2d(color), &result))) return nullptr;
        auto* raw = result.Get();
        brushes.emplace(key, std::move(result));
        return raw;
    }

    IDWriteTextLayout* text_layout(std::string_view text, const TextStyle& style) {
        const auto family_utf8 = style.family.empty() ? ui_font_family : style.family;
        const auto family = widen_utf8(family_utf8);
        const auto weight = style.weight == TextWeight::semibold
            ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
        for (auto& entry : text_layouts) {
            if (entry.size == style.size && entry.weight == weight && entry.family == family &&
                entry.text.size() == text.size() &&
                std::equal(entry.text.begin(), entry.text.end(), text.begin())) {
                entry.last_used = frame_index;
                return entry.layout.Get();
            }
        }
        if (text_layouts.size() >= text_cache_limit) {
            const auto oldest = std::min_element(text_layouts.begin(), text_layouts.end(),
                [](const TextEntry& left, const TextEntry& right) {
                    return left.last_used < right.last_used;
                });
            text_layouts.erase(oldest);
        }

        ComPtr<IDWriteTextFormat> format;
        HRESULT result = write_factory->CreateTextFormat(
            family.c_str(), nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            std::max(style.size, 1.0f), L"en-us", &format);
        if (FAILED(result) && family != L"Segoe UI") {
            result = write_factory->CreateTextFormat(
                L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                std::max(style.size, 1.0f), L"en-us", &format);
        }
        if (FAILED(result)) {
            result = write_factory->CreateTextFormat(
                L"Arial", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                std::max(style.size, 1.0f), L"en-us", &format);
        }
        if (FAILED(result)) return nullptr;
        format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

        const auto wide_text = widen_utf8(text);
        ComPtr<IDWriteTextLayout> layout;
        result = write_factory->CreateTextLayout(
            wide_text.data(), static_cast<UINT32>(wide_text.size()), format.Get(),
            4096.0f, std::max(style.size * 2.0f, 16.0f), &layout);
        if (FAILED(result)) return nullptr;
        text_layouts.push_back({std::string(text), family, style.size, weight, frame_index, std::move(layout)});
        return text_layouts.back().layout.Get();
    }
};

Win32Renderer::Win32Renderer() : impl_(std::make_unique<Impl>()) {}

Win32Renderer::~Win32Renderer() {
    shutdown();
}

bool Win32Renderer::initialize(HWND window, float dpi, std::string& error) {
    shutdown();
    impl_->window = window;
    impl_->dpi = std::isfinite(dpi) && dpi > 0.0f ? dpi : 96.0f;
    RECT rect{};
    if (!GetClientRect(window, &rect)) {
        error = "Unable to query the harness client area.";
        return false;
    }
    impl_->width = static_cast<UINT>(std::max<LONG>(rect.right - rect.left, 1));
    impl_->height = static_cast<UINT>(std::max<LONG>(rect.bottom - rect.top, 1));
    const HRESULT result = impl_->create_device_resources();
    if (FAILED(result)) {
        error = hresult_message(result, "Direct2D/Direct3D initialization");
        shutdown();
        return false;
    }
    return true;
}

bool Win32Renderer::resize(UINT width, UINT height, float dpi) noexcept {
    if (!ready() || width == 0 || height == 0) return false;
    impl_->width = width;
    impl_->height = height;
    impl_->dpi = std::isfinite(dpi) && dpi > 0.0f ? dpi : 96.0f;
    impl_->d2d_context->SetTarget(nullptr);
    impl_->back_buffer.Reset();
    impl_->texture_brushes.clear();
    HRESULT result = impl_->swap_chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(result)) return false;
    impl_->d2d_context->SetDpi(impl_->dpi, impl_->dpi);
    return SUCCEEDED(impl_->create_back_buffer());
}

bool Win32Renderer::begin_frame(Color clear_color) noexcept {
    if (!ready() || impl_->drawing) return false;
    impl_->d2d_context->BeginDraw();
    impl_->d2d_context->SetTransform(D2D1::Matrix3x2F::Identity());
    impl_->d2d_context->Clear(to_d2d(clear_color));
    impl_->clip_depth = 0;
    impl_->drawing = true;
    ++impl_->frame_index;
    return true;
}

HRESULT Win32Renderer::end_frame() noexcept {
    if (!impl_->drawing) return E_UNEXPECTED;
    while (impl_->clip_depth > 0) pop_clip();
    impl_->drawing = false;
    const HRESULT draw_result = impl_->d2d_context->EndDraw();
    if (FAILED(draw_result)) return draw_result;
    return impl_->swap_chain->Present(1, 0);
}

void Win32Renderer::shutdown() noexcept {
    if (!impl_) return;
    if (impl_->drawing) {
        while (impl_->clip_depth > 0) pop_clip();
        impl_->d2d_context->EndDraw();
        impl_->drawing = false;
    }
    impl_->texture_brushes.clear();
    impl_->svg_documents.clear();
    impl_->bitmaps.clear();
    impl_->brushes.clear();
    impl_->text_layouts.clear();
    if (impl_->d2d_context) impl_->d2d_context->SetTarget(nullptr);
    impl_->back_buffer.Reset();
    impl_->d2d_context.Reset();
    impl_->d2d_device.Reset();
    impl_->d2d_factory.Reset();
    impl_->swap_chain.Reset();
    impl_->dxgi_factory.Reset();
    impl_->d3d_context.Reset();
    impl_->d3d_device.Reset();
    impl_->write_factory.Reset();
    impl_->wic_factory.Reset();
    impl_->window = nullptr;
    impl_->width = 0;
    impl_->height = 0;
}

bool Win32Renderer::ready() const noexcept {
    return impl_ && impl_->window && impl_->d2d_context && impl_->swap_chain && impl_->back_buffer;
}

ResourceLoadResult Win32Renderer::load(std::string_view resource_root,
                                       const ResourceDescriptor& descriptor) {
    if (!ready()) return {false, "Renderer is not initialized."};
    const auto relative = std::filesystem::u8path(descriptor.relative_path);
    if (!valid_relative_path(relative)) return {false, "Resource path must stay inside its resource root."};
    const auto full_path = std::filesystem::u8path(resource_root) / relative;
    std::error_code file_error;
    if (!std::filesystem::is_regular_file(full_path, file_error)) {
        return {false, file_error ? file_error.message() : "Resource file does not exist."};
    }

    if (descriptor.kind == ResourceKind::raster_texture) {
        ComPtr<IWICBitmapDecoder> decoder;
        HRESULT result = impl_->wic_factory->CreateDecoderFromFilename(
            full_path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder);
        if (FAILED(result)) return {false, hresult_message(result, "PNG decode")};
        ComPtr<IWICBitmapFrameDecode> frame;
        result = decoder->GetFrame(0, &frame);
        if (FAILED(result)) return {false, hresult_message(result, "PNG frame retrieval")};
        ComPtr<IWICFormatConverter> converter;
        result = impl_->wic_factory->CreateFormatConverter(&converter);
        if (FAILED(result)) return {false, hresult_message(result, "WIC converter creation")};
        result = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                       WICBitmapDitherTypeNone, nullptr, 0.0,
                                       WICBitmapPaletteTypeCustom);
        if (FAILED(result)) return {false, hresult_message(result, "PNG format conversion")};
        ComPtr<ID2D1Bitmap1> bitmap;
        result = impl_->d2d_context->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &bitmap);
        if (FAILED(result)) return {false, hresult_message(result, "GPU texture upload")};
        impl_->bitmaps[descriptor.id] = std::move(bitmap);
        return {true, {}};
    }

    ComPtr<IStream> stream;
    HRESULT result = SHCreateStreamOnFileEx(full_path.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE,
                                            FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream);
    if (FAILED(result)) return {false, hresult_message(result, "SVG file open")};
    ComPtr<ID2D1SvgDocument> document;
    result = impl_->d2d_context->CreateSvgDocument(stream.Get(), D2D1::SizeF(24.0f, 24.0f), &document);
    if (FAILED(result)) return {false, hresult_message(result, "SVG parse")};
    impl_->svg_documents[descriptor.id] = std::move(document);
    return {true, {}};
}

void Win32Renderer::unload(ResourceId id) noexcept {
    impl_->texture_brushes.erase(id);
    impl_->svg_documents.erase(id);
    impl_->bitmaps.erase(id);
}

void Win32Renderer::fill_rounded_rect(Rect rect, Color color, float radius) {
    if (!ready() || !valid_rect(rect)) return;
    auto* fill = impl_->brush(color);
    if (fill == nullptr) return;
    const auto rounded = D2D1::RoundedRect(
        D2D1::RectF(rect.x, rect.y, rect.x + rect.width, rect.y + rect.height),
        std::max(radius, 0.0f), std::max(radius, 0.0f));
    impl_->d2d_context->FillRoundedRectangle(rounded, fill);
}

void Win32Renderer::stroke_rounded_rect(Rect rect, Color color, float radius, float thickness) {
    if (!ready() || !valid_rect(rect) || !std::isfinite(thickness) || thickness <= 0.0f) return;
    auto* stroke = impl_->brush(color);
    if (stroke == nullptr) return;
    const auto rounded = D2D1::RoundedRect(
        D2D1::RectF(rect.x, rect.y, rect.x + rect.width, rect.y + rect.height),
        std::max(radius, 0.0f), std::max(radius, 0.0f));
    impl_->d2d_context->DrawRoundedRectangle(rounded, stroke, thickness);
}

void Win32Renderer::line(Point from, Point to, Color color, float thickness) {
    if (!ready() || !std::isfinite(from.x) || !std::isfinite(from.y) ||
        !std::isfinite(to.x) || !std::isfinite(to.y) ||
        !std::isfinite(thickness) || thickness <= 0.0f) return;
    auto* stroke = impl_->brush(color);
    if (stroke == nullptr) return;
    impl_->d2d_context->DrawLine(D2D1::Point2F(from.x, from.y), D2D1::Point2F(to.x, to.y),
                                 stroke, thickness);
}

void Win32Renderer::draw_text(Point origin, std::string_view value, const TextStyle& style) {
    if (!ready() || value.empty() || !std::isfinite(origin.x) || !std::isfinite(origin.y) ||
        !std::isfinite(style.size) || style.size <= 0.0f) return;
    auto* layout = impl_->text_layout(value, style);
    auto* foreground = impl_->brush(style.color);
    if (layout && foreground) {
        impl_->d2d_context->DrawTextLayout(D2D1::Point2F(origin.x, origin.y), layout, foreground,
                                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

bool Win32Renderer::draw_image(ResourceId id, Rect destination, ImageFit fit, float opacity) {
    if (!ready() || !valid_rect(destination) || !std::isfinite(opacity)) return false;
    const auto found = impl_->bitmaps.find(id);
    if (found == impl_->bitmaps.end()) return false;
    const float alpha = std::clamp(opacity, 0.0f, 1.0f);
    auto* bitmap = found->second.Get();
    if (fit == ImageFit::contain) {
        const auto size = bitmap->GetSize();
        if (size.width <= 0.0f || size.height <= 0.0f) return false;
        const float scale = std::min(destination.width / size.width, destination.height / size.height);
        const float width = size.width * scale;
        const float height = size.height * scale;
        const auto fitted = D2D1::RectF(destination.x + (destination.width - width) * 0.5f,
                                       destination.y + (destination.height - height) * 0.5f,
                                       destination.x + (destination.width + width) * 0.5f,
                                       destination.y + (destination.height + height) * 0.5f);
        impl_->d2d_context->DrawBitmap(bitmap, fitted, alpha, D2D1_INTERPOLATION_MODE_LINEAR);
        return true;
    }

    auto brush = impl_->texture_brushes.find(id);
    if (brush == impl_->texture_brushes.end()) {
        const auto bitmap_properties = D2D1::BitmapBrushProperties(
            D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        const auto brush_properties = D2D1::BrushProperties(alpha);
        ComPtr<ID2D1BitmapBrush> created;
        if (FAILED(impl_->d2d_context->CreateBitmapBrush(
                bitmap, &bitmap_properties, &brush_properties, &created))) return false;
        brush = impl_->texture_brushes.emplace(id, std::move(created)).first;
    }
    brush->second->SetOpacity(alpha);
    impl_->d2d_context->FillRectangle(
        D2D1::RectF(destination.x, destination.y, destination.x + destination.width,
                    destination.y + destination.height), brush->second.Get());
    return true;
}

bool Win32Renderer::draw_icon(ResourceId id, Rect destination, Color) {
    if (!ready() || !valid_rect(destination)) return false;
    const auto found = impl_->svg_documents.find(id);
    if (found == impl_->svg_documents.end()) return false;
    found->second->SetViewportSize(D2D1::SizeF(destination.width, destination.height));
    D2D1_MATRIX_3X2_F previous{};
    impl_->d2d_context->GetTransform(&previous);
    impl_->d2d_context->SetTransform(D2D1::Matrix3x2F::Translation(destination.x, destination.y));
    impl_->d2d_context->DrawSvgDocument(found->second.Get());
    impl_->d2d_context->SetTransform(previous);
    return true;
}

void Win32Renderer::push_clip(Rect rect) {
    if (!ready() || !valid_rect(rect) || impl_->clip_depth >= impl_->clips.size()) return;
    const auto clip = D2D1::RectF(rect.x, rect.y, rect.x + rect.width, rect.y + rect.height);
    impl_->clips[impl_->clip_depth++] = clip;
    impl_->d2d_context->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
}

void Win32Renderer::pop_clip() {
    if (!ready() || impl_->clip_depth == 0) return;
    impl_->d2d_context->PopAxisAlignedClip();
    --impl_->clip_depth;
}

} // namespace aqua::ui
