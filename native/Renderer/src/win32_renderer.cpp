#include "aqua/win32_renderer.hpp"

#include <d2d1_3.h>
#include <d2d1helper.h>
#include <dcomp.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwrite.h>
#include <dxgi1_3.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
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
        std::string family;
        float size{};
        DWRITE_FONT_WEIGHT weight{};
        float max_width{};
        float max_height{};
        bool wrap{};
        std::uint64_t last_used{};
        TextMetrics metrics;
        ComPtr<IDWriteTextLayout> layout;
    };

    HWND window{};
    float dpi{96.0f};
    UINT width{};
    UINT height{};
    bool composition_mode{};
    bool offscreen_mode{};
    bool drawing{};
    std::uint64_t frame_index{};
    std::size_t clip_depth{};
    TextMetrics last_text_metrics;
    std::array<D2D1_RECT_F, 24> clips{};

    ComPtr<ID3D11Device> d3d_device;
    ComPtr<ID3D11DeviceContext> d3d_context;
    ComPtr<IDXGIFactory2> dxgi_factory;
    ComPtr<IDXGISwapChain1> swap_chain;
    ComPtr<IDCompositionDevice> composition_device;
    ComPtr<IDCompositionTarget> composition_target;
    ComPtr<IDCompositionVisual> composition_visual;
    ComPtr<ID2D1Factory1> d2d_factory;
    ComPtr<ID2D1Device> d2d_device;
    ComPtr<ID2D1DeviceContext5> d2d_context;
    ComPtr<ID2D1Bitmap1> back_buffer;
    ComPtr<ID2D1Bitmap1> readback_bitmap;
    ComPtr<IDWriteFactory> write_factory;
    ComPtr<IWICImagingFactory> wic_factory;

    std::unordered_map<ResourceId, ComPtr<ID2D1Bitmap1>> bitmaps;
    std::unordered_map<std::filesystem::path, ComPtr<ID2D1Bitmap1>> file_bitmaps;
    std::unordered_set<std::filesystem::path> failed_file_bitmaps;
    std::unordered_map<ResourceId, ComPtr<ID2D1SvgDocument>> svg_documents;
    std::unordered_map<ResourceId, ComPtr<ID2D1BitmapBrush>> texture_brushes;
    std::unordered_map<std::uint32_t, ComPtr<ID2D1SolidColorBrush>> brushes;
    std::vector<TextEntry> text_layouts;

    // Dual-Kawase Frost + SDF Rounded-Rect GPU resources (lazy-initialized when Frost is enabled)
    struct FrostResources {
        bool attempted{};
        bool ready{};
        UINT cap_w{};
        UINT cap_h{};
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader> down_ps;
        ComPtr<ID3D11PixelShader> up_ps;
        ComPtr<ID3D11PixelShader> sdf_ps;
        ComPtr<ID3D11SamplerState> sampler;
        ComPtr<ID3D11Buffer> cb;
        ComPtr<ID3D11BlendState> blend;
        ComPtr<ID3D11Texture2D> capture_tex;
        ComPtr<ID3D11ShaderResourceView> capture_srv;
        std::array<ComPtr<ID3D11Texture2D>, 4> pyramid_tex{};
        std::array<ComPtr<ID3D11ShaderResourceView>, 4> pyramid_srv{};
        std::array<ComPtr<ID3D11RenderTargetView>, 4> pyramid_rtv{};
        HDC mem_dc{};
        HBITMAP dib_bitmap{};
        void* dib_bits{};
    } frost;

    void release_frost_targets() noexcept {
        frost.capture_tex.Reset();
        frost.capture_srv.Reset();
        for (std::size_t i = 0; i < frost.pyramid_tex.size(); ++i) {
            frost.pyramid_tex[i].Reset();
            frost.pyramid_srv[i].Reset();
            frost.pyramid_rtv[i].Reset();
        }
        if (frost.dib_bitmap != nullptr) {
            DeleteObject(frost.dib_bitmap);
            frost.dib_bitmap = nullptr;
            frost.dib_bits = nullptr;
        }
        if (frost.mem_dc != nullptr) {
            DeleteDC(frost.mem_dc);
            frost.mem_dc = nullptr;
        }
        frost.cap_w = 0;
        frost.cap_h = 0;
    }

    void release_frost_all() noexcept {
        release_frost_targets();
        frost.vs.Reset();
        frost.down_ps.Reset();
        frost.up_ps.Reset();
        frost.sdf_ps.Reset();
        frost.sampler.Reset();
        frost.cb.Reset();
        frost.blend.Reset();
        frost.attempted = false;
        frost.ready = false;
    }

    bool ensure_frost_shaders() {
        if (frost.ready) return true;
        if (frost.attempted || !d3d_device) return false;
        frost.attempted = true;

        static constexpr char vs_src[] = R"(
            struct VSOut {
                float4 pos : SV_POSITION;
                float2 uv  : TEXCOORD0;
            };
            VSOut main(uint id : SV_VertexID) {
                VSOut o;
                o.uv = float2((id << 1) & 2, id & 2);
                o.pos = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
                return o;
            }
        )";
        static constexpr char down_src[] = R"(
            Texture2D tex : register(t0);
            SamplerState smp : register(s0);
            cbuffer CB : register(b0) {
                float4 texel_and_offset; // xy = 1/size, z = offset
                float4 rect_px;
                float4 params;
            };
            float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
                float2 hp = texel_and_offset.xy * texel_and_offset.z;
                float4 sum = tex.Sample(smp, uv) * 4.0;
                sum += tex.Sample(smp, uv - hp);
                sum += tex.Sample(smp, uv + hp);
                sum += tex.Sample(smp, uv + float2(hp.x, -hp.y));
                sum += tex.Sample(smp, uv - float2(hp.x, -hp.y));
                return sum / 8.0;
            }
        )";
        static constexpr char up_src[] = R"(
            Texture2D tex : register(t0);
            SamplerState smp : register(s0);
            cbuffer CB : register(b0) {
                float4 texel_and_offset;
                float4 rect_px;
                float4 params;
            };
            float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
                float2 hp = texel_and_offset.xy * texel_and_offset.z;
                float4 sum = 0.0;
                sum += tex.Sample(smp, uv + float2(-hp.x * 2.0, 0.0));
                sum += tex.Sample(smp, uv + float2(-hp.x, hp.y)) * 2.0;
                sum += tex.Sample(smp, uv + float2(0.0, hp.y * 2.0));
                sum += tex.Sample(smp, uv + float2(hp.x, hp.y)) * 2.0;
                sum += tex.Sample(smp, uv + float2(hp.x * 2.0, 0.0));
                sum += tex.Sample(smp, uv + float2(hp.x, -hp.y)) * 2.0;
                sum += tex.Sample(smp, uv + float2(0.0, -hp.y * 2.0));
                sum += tex.Sample(smp, uv + float2(-hp.x, -hp.y)) * 2.0;
                return sum / 12.0;
            }
        )";
        static constexpr char sdf_src[] = R"(
            Texture2D tex : register(t0);
            SamplerState smp : register(s0);
            cbuffer CB : register(b0) {
                float4 texel_and_offset; // xy = 1/viewport_px
                float4 rect_px;          // x, y, w, h in pixels
                float4 params;           // x = radius_px, y = opacity
            };
            float sdRoundedBox(float2 p, float2 b, float r) {
                float2 q = abs(p) - b + r;
                return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
            }
            float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
                float2 p = pos.xy - (rect_px.xy + rect_px.zw * 0.5);
                float d = sdRoundedBox(p, rect_px.zw * 0.5, params.x);
                float mask = saturate(0.5 - d) * params.y;
                if (mask <= 0.001) discard;
                float2 local_uv = (pos.xy - rect_px.xy) / max(rect_px.zw, float2(1.0, 1.0));
                float3 col = tex.Sample(smp, saturate(local_uv)).rgb * 0.55;
                return float4(col * mask, mask);
            }
        )";

        const auto compile = [](const char* src, const char* target, ComPtr<ID3DBlob>& blob) {
            return SUCCEEDED(D3DCompile(src, std::strlen(src), nullptr, nullptr, nullptr,
                                        "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, nullptr));
        };
        ComPtr<ID3DBlob> vsb, dpb, upb, sfb;
        if (!compile(vs_src, "vs_5_0", vsb) ||
            !compile(down_src, "ps_5_0", dpb) ||
            !compile(up_src, "ps_5_0", upb) ||
            !compile(sdf_src, "ps_5_0", sfb)) {
            return false;
        }
        if (FAILED(d3d_device->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &frost.vs)) ||
            FAILED(d3d_device->CreatePixelShader(dpb->GetBufferPointer(), dpb->GetBufferSize(), nullptr, &frost.down_ps)) ||
            FAILED(d3d_device->CreatePixelShader(upb->GetBufferPointer(), upb->GetBufferSize(), nullptr, &frost.up_ps)) ||
            FAILED(d3d_device->CreatePixelShader(sfb->GetBufferPointer(), sfb->GetBufferSize(), nullptr, &frost.sdf_ps))) {
            return false;
        }

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(d3d_device->CreateSamplerState(&sd, &frost.sampler))) return false;

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = 48; // 3 x float4
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(d3d_device->CreateBuffer(&cbd, nullptr, &frost.cb))) return false;

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(d3d_device->CreateBlendState(&bd, &frost.blend))) return false;

        frost.ready = true;
        return true;
    }

    bool ensure_frost_targets(UINT w, UINT h) {
        if (w < 16 || h < 16) return false;
        if (frost.cap_w == w && frost.cap_h == h && frost.capture_tex) return true;
        release_frost_targets();

        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3d_device->CreateTexture2D(&td, nullptr, &frost.capture_tex)) ||
            FAILED(d3d_device->CreateShaderResourceView(frost.capture_tex.Get(), nullptr, &frost.capture_srv))) {
            release_frost_targets();
            return false;
        }

        for (std::size_t i = 0; i < frost.pyramid_tex.size(); ++i) {
            const UINT lw = std::max(1U, w >> (i + 1));
            const UINT lh = std::max(1U, h >> (i + 1));
            D3D11_TEXTURE2D_DESC ld = td;
            ld.Width = lw;
            ld.Height = lh;
            ld.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            if (FAILED(d3d_device->CreateTexture2D(&ld, nullptr, &frost.pyramid_tex[i])) ||
                FAILED(d3d_device->CreateShaderResourceView(frost.pyramid_tex[i].Get(), nullptr, &frost.pyramid_srv[i])) ||
                FAILED(d3d_device->CreateRenderTargetView(frost.pyramid_tex[i].Get(), nullptr, &frost.pyramid_rtv[i]))) {
                release_frost_targets();
                return false;
            }
        }

        HDC screen_dc = GetDC(nullptr);
        frost.mem_dc = CreateCompatibleDC(screen_dc);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = static_cast<LONG>(w);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(h);
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        frost.dib_bitmap = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &frost.dib_bits, nullptr, 0);
        ReleaseDC(nullptr, screen_dc);
        if (frost.mem_dc == nullptr || frost.dib_bitmap == nullptr || frost.dib_bits == nullptr) {
            release_frost_targets();
            return false;
        }
        frost.cap_w = w;
        frost.cap_h = h;
        return true;
    }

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

        ComPtr<IDXGIDevice> dxgi_device;
        result = d3d_device.As(&dxgi_device);
        if (FAILED(result)) return result;

        if (!offscreen_mode) {
            DXGI_SWAP_CHAIN_DESC1 swap_desc{};
            swap_desc.Width = std::max(width, 1U);
            swap_desc.Height = std::max(height, 1U);
            swap_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            swap_desc.SampleDesc.Count = 1;
            swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            swap_desc.BufferCount = 2;
            swap_desc.Scaling = DXGI_SCALING_STRETCH;
            swap_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            swap_desc.AlphaMode = composition_mode
                ? DXGI_ALPHA_MODE_PREMULTIPLIED : DXGI_ALPHA_MODE_IGNORE;
            if (composition_mode) {
                result = dxgi_factory->CreateSwapChainForComposition(
                    d3d_device.Get(), &swap_desc, nullptr, &swap_chain);
                if (FAILED(result)) return result;
                result = DCompositionCreateDevice(
                    dxgi_device.Get(), IID_PPV_ARGS(&composition_device));
                if (FAILED(result)) return result;
                result = composition_device->CreateTargetForHwnd(
                    window, TRUE, &composition_target);
                if (FAILED(result)) return result;
                result = composition_device->CreateVisual(&composition_visual);
                if (FAILED(result)) return result;
                result = composition_visual->SetContent(swap_chain.Get());
                if (FAILED(result)) return result;
                result = composition_target->SetRoot(composition_visual.Get());
                if (FAILED(result)) return result;
                result = composition_device->Commit();
                if (FAILED(result)) return result;
            } else {
                result = dxgi_factory->CreateSwapChainForHwnd(
                    d3d_device.Get(), window, &swap_desc, nullptr, nullptr, &swap_chain);
            }
            if (FAILED(result)) return result;
            dxgi_factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
        }

        D2D1_FACTORY_OPTIONS factory_options{};
#if defined(_DEBUG)
        factory_options.debugLevel = D2D1_DEBUG_LEVEL_INFORMATION;
#endif
        result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                                   __uuidof(ID2D1Factory1), &factory_options,
                                   reinterpret_cast<void**>(d2d_factory.GetAddressOf()));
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
        return offscreen_mode ? create_offscreen_bitmap() : create_back_buffer();
    }

    HRESULT create_offscreen_bitmap() {
        back_buffer.Reset();
        readback_bitmap.Reset();
        const auto size = D2D1::SizeU(std::max(width, 1U), std::max(height, 1U));
        const auto pixel_format =
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
        const auto target_properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET, pixel_format, dpi, dpi);
        HRESULT result = d2d_context->CreateBitmap(size, nullptr, 0,
                                                   &target_properties, &back_buffer);
        if (FAILED(result)) return result;
        const auto readback_properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            pixel_format, dpi, dpi);
        result = d2d_context->CreateBitmap(size, nullptr, 0,
                                           &readback_properties, &readback_bitmap);
        if (FAILED(result)) return result;
        d2d_context->SetTarget(back_buffer.Get());
        return S_OK;
    }

    HRESULT create_back_buffer() {
        back_buffer.Reset();
        ComPtr<IDXGISurface> surface;
        HRESULT result = swap_chain->GetBuffer(0, IID_PPV_ARGS(&surface));
        if (FAILED(result)) return result;
        const auto properties = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(
                DXGI_FORMAT_B8G8R8A8_UNORM,
                composition_mode ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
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
        const auto family = style.family.empty() ? ui_font_family : style.family;
        const float font_size = style.size * 1.08f;
        const float max_width = std::max(style.max_width, 1.0f);
        const float max_height = std::max(style.max_height, 1.0f);
        const auto weight = style.weight == TextWeight::semibold
            ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
        for (auto& entry : text_layouts) {
            if (entry.size == font_size && entry.weight == weight && entry.family == family &&
                entry.max_width == max_width && entry.max_height == max_height &&
                entry.wrap == style.wrap &&
                entry.text.size() == text.size() &&
                std::equal(entry.text.begin(), entry.text.end(), text.begin())) {
                entry.last_used = frame_index;
                last_text_metrics = entry.metrics;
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

        const auto wide_family = widen_utf8(family);
        if (wide_family.empty()) return nullptr;
        ComPtr<IDWriteTextFormat> format;
        HRESULT result = write_factory->CreateTextFormat(
            wide_family.c_str(), nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            std::max(font_size, 1.0f), L"en-us", &format);
        if (FAILED(result) && wide_family != L"Segoe UI") {
            result = write_factory->CreateTextFormat(
                L"Segoe UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                std::max(font_size, 1.0f), L"en-us", &format);
        }
        if (FAILED(result)) {
            result = write_factory->CreateTextFormat(
                L"Arial", nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                std::max(font_size, 1.0f), L"en-us", &format);
        }
        if (FAILED(result)) return nullptr;
        format->SetWordWrapping(style.wrap ? DWRITE_WORD_WRAPPING_CHARACTER
                                           : DWRITE_WORD_WRAPPING_NO_WRAP);

        const auto wide_text = widen_utf8(text);
        ComPtr<IDWriteTextLayout> layout;
        result = write_factory->CreateTextLayout(
            wide_text.data(), static_cast<UINT32>(wide_text.size()), format.Get(),
            max_width, max_height, &layout);
        if (FAILED(result)) return nullptr;
        DWRITE_TEXT_METRICS dwrite_metrics{};
        result = layout->GetMetrics(&dwrite_metrics);
        if (FAILED(result)) return nullptr;

        TextMetrics metrics{
            style.wrap
                ? std::min(dwrite_metrics.widthIncludingTrailingWhitespace, max_width)
                : dwrite_metrics.widthIncludingTrailingWhitespace,
            dwrite_metrics.height,
            0.0f
        };
        UINT32 line_count{};
        const HRESULT line_query = layout->GetLineMetrics(nullptr, 0, &line_count);
        if ((line_query == E_NOT_SUFFICIENT_BUFFER || SUCCEEDED(line_query)) && line_count > 0) {
            std::vector<DWRITE_LINE_METRICS> lines(line_count);
            if (SUCCEEDED(layout->GetLineMetrics(lines.data(), line_count, &line_count)) && !lines.empty()) {
                metrics.baseline = lines.front().baseline;
            }
        }
        text_layouts.push_back({std::string(text), std::string(family), font_size, weight,
                                max_width, max_height, style.wrap, frame_index, metrics,
                                std::move(layout)});
        last_text_metrics = metrics;
        return text_layouts.back().layout.Get();
    }

    TextMetrics measure_text(std::string_view text, const TextStyle& style) {
        auto* layout = text_layout(text, style);
        return layout == nullptr ? TextMetrics{} : last_text_metrics;
    }
};

Win32Renderer::Win32Renderer() : impl_(std::make_unique<Impl>()) {}

Win32Renderer::~Win32Renderer() {
    shutdown();
}

bool Win32Renderer::initialize(HWND window, float dpi, std::string& error) {
    shutdown();
    impl_->window = window;
    impl_->composition_mode = false;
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

bool Win32Renderer::initialize_composition(HWND window, float dpi, std::string& error) {
    shutdown();
    impl_->window = window;
    impl_->composition_mode = true;
    impl_->dpi = std::isfinite(dpi) && dpi > 0.0f ? dpi : 96.0f;
    RECT rect{};
    if (!GetClientRect(window, &rect)) {
        error = "Unable to query the overlay client area.";
        return false;
    }
    impl_->width = static_cast<UINT>(std::max<LONG>(rect.right - rect.left, 1));
    impl_->height = static_cast<UINT>(std::max<LONG>(rect.bottom - rect.top, 1));
    const HRESULT result = impl_->create_device_resources();
    if (FAILED(result)) {
        error = hresult_message(result, "DirectComposition overlay initialization");
        shutdown();
        return false;
    }
    return true;
}

bool Win32Renderer::initialize_offscreen(UINT width, UINT height, float dpi, std::string& error) {
    shutdown();
    if (width == 0 || height == 0) {
        error = "Offscreen render size must be positive.";
        return false;
    }
    impl_->offscreen_mode = true;
    impl_->width = width;
    impl_->height = height;
    impl_->dpi = std::isfinite(dpi) && dpi > 0.0f ? dpi : 96.0f;
    const HRESULT result = impl_->create_device_resources();
    if (FAILED(result)) {
        error = hresult_message(result, "Offscreen Direct2D initialization");
        shutdown();
        return false;
    }
    return true;
}

bool Win32Renderer::save_to_png(const std::filesystem::path& path, std::string& error) const noexcept {
    if (!ready() || !impl_->offscreen_mode || !impl_->readback_bitmap || impl_->drawing) return false;
    HRESULT result = impl_->readback_bitmap->CopyFromBitmap(
        nullptr, impl_->back_buffer.Get(), nullptr);
    if (FAILED(result)) {
        error = hresult_message(result, "Offscreen bitmap copy");
        return false;
    }
    D2D1_MAPPED_RECT mapped{};
    result = impl_->readback_bitmap->Map(D2D1_MAP_OPTIONS_READ, &mapped);
    if (FAILED(result)) {
        error = hresult_message(result, "Offscreen bitmap read");
        return false;
    }

    std::error_code directory_error;
    std::filesystem::create_directories(path.parent_path(), directory_error);
    ComPtr<IWICStream> stream;
    result = directory_error ? E_FAIL : impl_->wic_factory->CreateStream(&stream);
    if (SUCCEEDED(result)) result = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    ComPtr<IWICBitmapEncoder> encoder;
    if (SUCCEEDED(result)) {
        result = impl_->wic_factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    }
    if (SUCCEEDED(result)) result = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> frame;
    if (SUCCEEDED(result)) result = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(result)) result = frame->Initialize(nullptr);
    if (SUCCEEDED(result)) result = frame->SetSize(impl_->width, impl_->height);
    GUID pixel_format = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(result)) result = frame->SetPixelFormat(&pixel_format);
    if (SUCCEEDED(result)) {
        result = frame->WritePixels(
            impl_->height, mapped.pitch,
            static_cast<UINT>(static_cast<std::size_t>(mapped.pitch) * impl_->height),
            mapped.bits);
    }
    impl_->readback_bitmap->Unmap();
    if (FAILED(result)) {
        error = directory_error ? "Unable to create the render output directory: " + directory_error.message()
                                : hresult_message(result, "PNG encoding");
        return false;
    }
    if (FAILED(frame->Commit())) {
        error = hresult_message(frame->Commit(), "PNG frame commit");
        return false;
    }
    if (FAILED(encoder->Commit())) {
        error = hresult_message(encoder->Commit(), "PNG encoder commit");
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
    impl_->readback_bitmap.Reset();
    impl_->texture_brushes.clear();
    if (impl_->offscreen_mode) {
        impl_->d2d_context->SetDpi(impl_->dpi, impl_->dpi);
        return SUCCEEDED(impl_->create_offscreen_bitmap());
    }
    HRESULT result = impl_->swap_chain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(result)) return false;
    impl_->d2d_context->SetDpi(impl_->dpi, impl_->dpi);
    result = impl_->create_back_buffer();
    if (SUCCEEDED(result) && impl_->composition_device) {
        return SUCCEEDED(impl_->composition_device->Commit());
    }
    return SUCCEEDED(result);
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

HRESULT Win32Renderer::end_frame(bool vsync) noexcept {
    if (!impl_->drawing) return E_UNEXPECTED;
    while (impl_->clip_depth > 0) pop_clip();
    impl_->drawing = false;
    const HRESULT draw_result = impl_->d2d_context->EndDraw();
    if (FAILED(draw_result)) return draw_result;
    if (impl_->offscreen_mode) return S_OK;
    return impl_->swap_chain->Present(vsync ? 1U : 0U, 0);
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
    impl_->file_bitmaps.clear();
    impl_->failed_file_bitmaps.clear();
    impl_->brushes.clear();
    impl_->text_layouts.clear();
    impl_->release_frost_all();
    if (impl_->d2d_context) impl_->d2d_context->SetTarget(nullptr);
    impl_->back_buffer.Reset();
    impl_->readback_bitmap.Reset();
    impl_->d2d_context.Reset();
    impl_->d2d_device.Reset();
    impl_->d2d_factory.Reset();
    if (impl_->composition_target) impl_->composition_target->SetRoot(nullptr);
    if (impl_->composition_visual) impl_->composition_visual->SetContent(nullptr);
    if (impl_->composition_device) impl_->composition_device->Commit();
    impl_->composition_target.Reset();
    impl_->composition_visual.Reset();
    impl_->composition_device.Reset();
    impl_->swap_chain.Reset();
    impl_->dxgi_factory.Reset();
    impl_->d3d_context.Reset();
    impl_->d3d_device.Reset();
    impl_->write_factory.Reset();
    impl_->wic_factory.Reset();
    impl_->window = nullptr;
    impl_->width = 0;
    impl_->height = 0;
    impl_->composition_mode = false;
    impl_->offscreen_mode = false;
}

bool Win32Renderer::ready() const noexcept {
    return impl_ && impl_->d2d_context && impl_->back_buffer &&
           ((impl_->window && impl_->swap_chain) ||
            (impl_->offscreen_mode && impl_->readback_bitmap));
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
        !std::isfinite(style.size) || style.size <= 0.0f ||
        !std::isfinite(style.max_width) || style.max_width <= 0.0f ||
        !std::isfinite(style.max_height) || style.max_height <= 0.0f) return;
    auto* layout = impl_->text_layout(value, style);
    auto* foreground = impl_->brush(style.color);
    if (layout && foreground) {
        impl_->d2d_context->DrawTextLayout(D2D1::Point2F(origin.x, origin.y), layout, foreground,
                                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

TextMetrics Win32Renderer::measure_text(std::string_view value, const TextStyle& style) {
    if (!ready() || value.empty() || !std::isfinite(style.size) || style.size <= 0.0f ||
        !std::isfinite(style.max_width) || style.max_width <= 0.0f ||
        !std::isfinite(style.max_height) || style.max_height <= 0.0f) {
        return {};
    }
    return impl_->measure_text(value, style);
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

bool Win32Renderer::draw_image_file(const std::filesystem::path& path, Rect destination,
                                    ImageFit fit, float opacity) {
    if (!ready() || !valid_rect(destination) || !std::isfinite(opacity) ||
        fit != ImageFit::contain || path.empty()) return false;
    auto found = impl_->file_bitmaps.find(path);
    if (found == impl_->file_bitmaps.end()) {
        if (impl_->failed_file_bitmaps.contains(path)) return false;
        const auto failed = [this, &path]() {
            impl_->failed_file_bitmaps.insert(path);
            return false;
        };
        std::error_code file_error;
        if (!std::filesystem::is_regular_file(path, file_error) || file_error) return failed();
        ComPtr<IWICBitmapDecoder> decoder;
        HRESULT result = impl_->wic_factory->CreateDecoderFromFilename(
            path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder);
        if (FAILED(result)) return failed();
        ComPtr<IWICBitmapFrameDecode> frame;
        result = decoder->GetFrame(0, &frame);
        if (FAILED(result)) return failed();
        ComPtr<IWICFormatConverter> converter;
        result = impl_->wic_factory->CreateFormatConverter(&converter);
        if (FAILED(result)) return failed();
        result = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                       WICBitmapDitherTypeNone, nullptr, 0.0,
                                       WICBitmapPaletteTypeCustom);
        if (FAILED(result)) return failed();
        ComPtr<ID2D1Bitmap1> bitmap;
        result = impl_->d2d_context->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &bitmap);
        if (FAILED(result)) return failed();
        found = impl_->file_bitmaps.emplace(path, std::move(bitmap)).first;
    }

    auto* bitmap = found->second.Get();
    const auto size = bitmap->GetSize();
    if (size.width <= 0.0f || size.height <= 0.0f) return false;
    const float scale = std::min(destination.width / size.width, destination.height / size.height);
    const float width = size.width * scale;
    const float height = size.height * scale;
    const auto fitted = D2D1::RectF(destination.x + (destination.width - width) * 0.5f,
                                   destination.y + (destination.height - height) * 0.5f,
                                   destination.x + (destination.width + width) * 0.5f,
                                   destination.y + (destination.height + height) * 0.5f);
    impl_->d2d_context->DrawBitmap(bitmap, fitted, std::clamp(opacity, 0.0f, 1.0f),
                                   D2D1_INTERPOLATION_MODE_LINEAR);
    return true;
}

bool Win32Renderer::draw_icon(ResourceId id, Rect destination, Color tint) {
    if (!ready() || !valid_rect(destination)) return false;
    const auto found = impl_->svg_documents.find(id);
    if (found == impl_->svg_documents.end()) return false;
    const float opacity = static_cast<float>(tint.alpha) / 255.0f;
    if (opacity <= 0.0f) return true;

    ComPtr<ID2D1SvgElement> root;
    found->second->GetRoot(&root);
    if (!root) return false;
    ComPtr<ID2D1SvgPaint> stroke;
    if (FAILED(root->GetAttributeValue(L"stroke", &stroke)) || !stroke ||
        FAILED(stroke->SetColor(to_d2d({tint.red, tint.green, tint.blue, 255}))) ||
        FAILED(root->SetAttributeValue(L"opacity", opacity)) ||
        FAILED(found->second->SetViewportSize(D2D1::SizeF(destination.width, destination.height)))) {
        return false;
    }

    D2D1_MATRIX_3X2_F previous{};
    impl_->d2d_context->GetTransform(&previous);
    impl_->d2d_context->SetTransform(D2D1::Matrix3x2F::Translation(destination.x, destination.y));
    impl_->d2d_context->DrawSvgDocument(found->second.Get());
    impl_->d2d_context->SetTransform(previous);
    return SUCCEEDED(root->SetAttributeValue(L"opacity", 1.0f));
}

void Win32Renderer::draw_frost_backdrop(Rect rect, float radius, float opacity) {
    if (!ready() || !impl_->drawing || !valid_rect(rect) ||
        !std::isfinite(opacity) || opacity <= 0.01f) {
        return;
    }
    if (!impl_->ensure_frost_shaders()) return;

    const float scale = impl_->dpi / 96.0f;
    const int px = static_cast<int>(std::floor(rect.x * scale));
    const int py = static_cast<int>(std::floor(rect.y * scale));
    const UINT pw = static_cast<UINT>(std::max(16.0f, std::ceil(rect.width * scale)));
    const UINT ph = static_cast<UINT>(std::max(16.0f, std::ceil(rect.height * scale)));
    if (!impl_->ensure_frost_targets(pw, ph)) return;

    POINT screen_pt{px, py};
    ClientToScreen(impl_->window, &screen_pt);
    HDC screen_dc = GetDC(nullptr);
    if (screen_dc == nullptr) return;
    HGDIOBJ old_bmp = SelectObject(impl_->frost.mem_dc, impl_->frost.dib_bitmap);
    BitBlt(impl_->frost.mem_dc, 0, 0, static_cast<int>(pw), static_cast<int>(ph),
           screen_dc, screen_pt.x, screen_pt.y, SRCCOPY);
    SelectObject(impl_->frost.mem_dc, old_bmp);
    ReleaseDC(nullptr, screen_dc);

    impl_->d3d_context->UpdateSubresource(
        impl_->frost.capture_tex.Get(), 0, nullptr, impl_->frost.dib_bits, pw * 4U, 0);

    // Flush D2D before running D3D11 Dual-Kawase + SDF composite
    impl_->d2d_context->EndDraw();
    impl_->drawing = false;

    auto* ctx = impl_->d3d_context.Get();
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(impl_->frost.vs.Get(), nullptr, 0);
    ctx->PSSetSamplers(0, 1, impl_->frost.sampler.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, impl_->frost.cb.GetAddressOf());

    struct FrostCB {
        float texel_and_offset[4];
        float rect_px[4];
        float params[4];
    };
    const auto update_cb = [&](const FrostCB& data) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(impl_->frost.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, &data, sizeof(data));
            ctx->Unmap(impl_->frost.cb.Get(), 0);
        }
    };

    // Downsample passes (capture -> level 0 -> 1 -> 2)
    ctx->PSSetShader(impl_->frost.down_ps.Get(), nullptr, 0);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFU);
    ID3D11ShaderResourceView* src_srv = impl_->frost.capture_srv.Get();
    UINT src_w = pw;
    UINT src_h = ph;
    for (std::size_t i = 0; i < 3; ++i) {
        const UINT dst_w = std::max(1U, pw >> (i + 1));
        const UINT dst_h = std::max(1U, ph >> (i + 1));
        D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dst_w), static_cast<float>(dst_h), 0.0f, 1.0f};
        ctx->RSSetViewports(1, &vp);
        ID3D11RenderTargetView* rtv = impl_->frost.pyramid_rtv[i].Get();
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        update_cb({{1.0f / static_cast<float>(src_w), 1.0f / static_cast<float>(src_h), 1.5f, 0.0f},
                   {}, {}});
        ctx->PSSetShaderResources(0, 1, &src_srv);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* null_srv = nullptr;
        ctx->PSSetShaderResources(0, 1, &null_srv);
        src_srv = impl_->frost.pyramid_srv[i].Get();
        src_w = dst_w;
        src_h = dst_h;
    }

    // Upsample passes (level 2 -> 1 -> 0)
    ctx->PSSetShader(impl_->frost.up_ps.Get(), nullptr, 0);
    for (int i = 1; i >= 0; --i) {
        const UINT dst_w = std::max(1U, pw >> (i + 1));
        const UINT dst_h = std::max(1U, ph >> (i + 1));
        D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dst_w), static_cast<float>(dst_h), 0.0f, 1.0f};
        ctx->RSSetViewports(1, &vp);
        ID3D11RenderTargetView* rtv = impl_->frost.pyramid_rtv[static_cast<std::size_t>(i)].Get();
        ctx->OMSetRenderTargets(1, &rtv, nullptr);
        update_cb({{1.0f / static_cast<float>(src_w), 1.0f / static_cast<float>(src_h), 1.5f, 0.0f},
                   {}, {}});
        ctx->PSSetShaderResources(0, 1, &src_srv);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView* null_srv = nullptr;
        ctx->PSSetShaderResources(0, 1, &null_srv);
        src_srv = impl_->frost.pyramid_srv[static_cast<std::size_t>(i)].Get();
        src_w = dst_w;
        src_h = dst_h;
    }

    // Composite onto swapchain backbuffer using SDF rounded-rect mask
    ComPtr<ID3D11Texture2D> back_tex;
    if (SUCCEEDED(impl_->swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_tex)))) {
        ComPtr<ID3D11RenderTargetView> back_rtv;
        if (SUCCEEDED(impl_->d3d_device->CreateRenderTargetView(back_tex.Get(), nullptr, &back_rtv))) {
            D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(impl_->width),
                              static_cast<float>(impl_->height), 0.0f, 1.0f};
            ctx->RSSetViewports(1, &vp);
            ID3D11RenderTargetView* rtv = back_rtv.Get();
            ctx->OMSetRenderTargets(1, &rtv, nullptr);
            ctx->OMSetBlendState(impl_->frost.blend.Get(), nullptr, 0xFFFFFFFFU);
            ctx->PSSetShader(impl_->frost.sdf_ps.Get(), nullptr, 0);
            update_cb({{1.0f / static_cast<float>(std::max(1U, impl_->width)),
                        1.0f / static_cast<float>(std::max(1U, impl_->height)), 0.0f, 0.0f},
                       {rect.x * scale, rect.y * scale, rect.width * scale, rect.height * scale},
                       {radius * scale, std::clamp(opacity, 0.0f, 1.0f), 0.0f, 0.0f}});
            ctx->PSSetShaderResources(0, 1, &src_srv);
            ctx->Draw(3, 0);
            ID3D11ShaderResourceView* null_srv = nullptr;
            ctx->PSSetShaderResources(0, 1, &null_srv);
        }
    }

    ID3D11RenderTargetView* null_rtv = nullptr;
    ctx->OMSetRenderTargets(1, &null_rtv, nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFU);

    impl_->d2d_context->BeginDraw();
    impl_->drawing = true;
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
