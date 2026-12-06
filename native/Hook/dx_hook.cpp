// In-process rendering for Aqua Bedrock.
//
// Technique (standard for Direct3D overlays): create a throw-away swap chain to read the
// DXGI/D3D12 vtables, then detour IDXGISwapChain::Present / Present1 / ResizeBuffers and
// ID3D12CommandQueue::ExecuteCommandLists with MinHook. Inside Present we draw Aqua's HUD and
// ClickGUI into the game's own back buffer using ImGui's DX11/DX12 backends.
#include "runtime.hpp"

#include <MinHook.h>

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_dx12.h>

#include <chrono>
#include <array>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

namespace aqua::hook {
namespace {

template <typename T>
void safe_release(T*& pointer) noexcept {
    if (pointer != nullptr) {
        pointer->Release();
        pointer = nullptr;
    }
}

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using ResizeFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using Resize1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT,
                                              const UINT*, IUnknown* const*);
using FullscreenFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, BOOL, IDXGIOutput*);
using ExecuteFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

PresentFn g_present_original{};
Present1Fn g_present1_original{};
ResizeFn g_resize_original{};
Resize1Fn g_resize1_original{};
FullscreenFn g_fullscreen_original{};
ExecuteFn g_execute_original{};

HMODULE g_module{};
std::filesystem::path g_module_directory;
thread_local int g_present_depth = 0;

enum class Backend { none, dx11, dx12 };

constexpr UINT srv_heap_size = 64;

struct Dx11State {
    ID3D11Device* device{};
    ID3D11DeviceContext* context{};
    std::vector<ID3D11RenderTargetView*> targets;
};

struct Dx12Frame {
    ID3D12CommandAllocator* allocator{};
    ID3D12Resource* frost_upload{};
    ID3D12Resource* frost_readback{};
    ID3D12Resource* buffer{};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    UINT64 fence_value{};
    UINT64 frost_readback_size{};
    UINT64 frost_footprint_offset{};
    UINT frost_row_pitch{};
    DXGI_FORMAT frost_source_format{DXGI_FORMAT_UNKNOWN};
    UINT frost_source_width{};
    UINT frost_source_height{};
    bool frost_readback_pending{};
};

struct Dx12State {
    ID3D12Device* device{};
    ID3D12DescriptorHeap* rtv_heap{};
    ID3D12DescriptorHeap* srv_heap{};
    ID3D12GraphicsCommandList* command_list{};
    ID3D12Fence* fence{};
    HANDLE fence_event{};
    UINT64 fence_value{};
    UINT rtv_increment{};
    UINT srv_increment{};
    DXGI_FORMAT format{DXGI_FORMAT_UNKNOWN};
    std::vector<Dx12Frame> frames;
    std::vector<bool> srv_used = std::vector<bool>(srv_heap_size, false);
    bool targets_valid{};
};

struct Dx11Readback {
    ID3D11Texture2D* texture{};
    ID3D11Query* query{};
    UINT source_width{};
    UINT source_height{};
    DXGI_FORMAT source_format{DXGI_FORMAT_UNKNOWN};
    bool pending{};
};

struct FrostState {
    UINT width{};
    UINT height{};
    UINT source_width{};
    UINT source_height{};
    std::vector<std::uint8_t> pixels;
    std::vector<std::uint8_t> scratch;
    std::vector<std::uint8_t> downsampled;
    std::array<Dx11Readback, 2> dx11_readbacks{};
    UINT dx11_next_readback{};
    ID3D11Texture2D* dx11_texture{};
    ID3D11ShaderResourceView* dx11_view{};
    ID3D12Resource* dx12_texture{};
    D3D12_CPU_DESCRIPTOR_HANDLE dx12_cpu{};
    D3D12_GPU_DESCRIPTOR_HANDLE dx12_gpu{};
    ImTextureID texture_id{ImTextureID_Invalid};
    UINT row_pitch{};
    bool captured{};
    bool updated{};
    bool pending_upload{};
    bool capture_requested{};
    std::chrono::steady_clock::time_point last_capture{};
    std::chrono::steady_clock::time_point last_request{};
};

struct HookState {
    Backend backend{Backend::none};
    bool imgui_ready{};
    ImFont* regular{};
    ImFont* semibold{};
    Dx11State dx11;
    Dx12State dx12;
    FrostState frost;
    ID3D12CommandQueue* queue{};
    ID3D12Device* queue_device{};
    std::chrono::steady_clock::time_point last_frame{};
    HWND window{};
} g;

// ---------------------------------------------------------------- ImGui / fonts

ImFont* load_font(ImGuiIO& io, const std::filesystem::path& candidate) {
    std::error_code error;
    if (!std::filesystem::exists(candidate, error)) return nullptr;
    ImFontConfig config;
    config.FontDataOwnedByAtlas = true;
    return io.Fonts->AddFontFromFileTTF(candidate.string().c_str(), 0.0f, &config);
}

void init_imgui_context() {
    if (g.imgui_ready) return;
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard;

    wchar_t windows_directory[MAX_PATH]{};
    GetWindowsDirectoryW(windows_directory, MAX_PATH);
    const std::filesystem::path fonts = std::filesystem::path(windows_directory) / L"Fonts";
    const auto bundled = g_module_directory / L"resources" / L"fonts";
    // Prefer the bundled Inter (the family the UI was designed in), then Segoe UI.
    g.regular = load_font(io, bundled / L"Inter-Regular.ttf");
    if (g.regular == nullptr) g.regular = load_font(io, fonts / L"segoeui.ttf");
    g.semibold = load_font(io, bundled / L"Inter-SemiBold.ttf");
    if (g.semibold == nullptr) g.semibold = load_font(io, fonts / L"seguisb.ttf");
    if (g.regular == nullptr) g.regular = io.Fonts->AddFontDefault();
    if (g.semibold == nullptr) g.semibold = g.regular;
    g.imgui_ready = true;
}

// ---------------------------------------------------------------- DX11

bool dx11_prepare(IDXGISwapChain* swap_chain, ID3D11Device* device) {
    if (g.backend != Backend::dx11) {
        g.dx11.device = device;
        device->AddRef();
        device->GetImmediateContext(&g.dx11.context);
        init_imgui_context();
        if (!ImGui_ImplDX11_Init(g.dx11.device, g.dx11.context)) return false;
        g.backend = Backend::dx11;
    }
    if (g.dx11.targets.empty()) {
        DXGI_SWAP_CHAIN_DESC desc{};
        if (FAILED(swap_chain->GetDesc(&desc)) || desc.BufferCount == 0 || desc.BufferCount > 16)
            return false;
        g.dx11.targets.resize(desc.BufferCount, nullptr);
        for (UINT i = 0; i < desc.BufferCount; ++i) {
            ID3D11Texture2D* back_buffer = nullptr;
            if (FAILED(swap_chain->GetBuffer(i, IID_PPV_ARGS(&back_buffer))) || back_buffer == nullptr)
                return false;
            const HRESULT created = g.dx11.device->CreateRenderTargetView(
                back_buffer, nullptr, &g.dx11.targets[i]);
            back_buffer->Release();
            if (FAILED(created)) return false;
        }
    }
    return true;
}

void frost_release() noexcept;

void dx11_release_targets() {
    for (auto*& target : g.dx11.targets) safe_release(target);
    g.dx11.targets.clear();
}

void dx11_shutdown() {
    if (g.backend != Backend::dx11) return;
    frost_release();
    ImGui_ImplDX11_Shutdown();
    dx11_release_targets();
    safe_release(g.dx11.context);
    safe_release(g.dx11.device);
    g.backend = Backend::none;
}

// ---------------------------------------------------------------- DX12

void srv_alloc(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    auto& state = g.dx12;
    for (UINT i = 0; i < srv_heap_size; ++i) {
        if (state.srv_used[i]) continue;
        state.srv_used[i] = true;
        *cpu = state.srv_heap->GetCPUDescriptorHandleForHeapStart();
        cpu->ptr += static_cast<SIZE_T>(i) * state.srv_increment;
        *gpu = state.srv_heap->GetGPUDescriptorHandleForHeapStart();
        gpu->ptr += static_cast<UINT64>(i) * state.srv_increment;
        return;
    }
    *cpu = {};
    *gpu = {};
}

void srv_free(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE) {
    auto& state = g.dx12;
    const SIZE_T start = state.srv_heap->GetCPUDescriptorHandleForHeapStart().ptr;
    if (cpu.ptr < start) return;
    const SIZE_T index = (cpu.ptr - start) / state.srv_increment;
    if (index < state.srv_used.size()) state.srv_used[index] = false;
}

void frost_release() noexcept {
    auto& frost = g.frost;
    safe_release(frost.dx11_view);
    safe_release(frost.dx11_texture);
    for (auto& readback : frost.dx11_readbacks) {
        safe_release(readback.query);
        safe_release(readback.texture);
        readback = {};
    }
    frost.dx11_next_readback = 0;
    if (frost.dx12_gpu.ptr != 0 && g.dx12.srv_heap != nullptr && g.dx12.srv_increment != 0) {
        const SIZE_T start = g.dx12.srv_heap->GetCPUDescriptorHandleForHeapStart().ptr;
        const SIZE_T index = (frost.dx12_cpu.ptr - start) / g.dx12.srv_increment;
        if (index < g.dx12.srv_used.size()) g.dx12.srv_used[index] = false;
    }
    frost.dx12_gpu = {};
    frost.dx12_cpu = {};
    safe_release(frost.dx12_texture);
    for (auto& frame : g.dx12.frames) {
        safe_release(frame.frost_upload);
        safe_release(frame.frost_readback);
        frame.frost_readback_pending = false;
        frame.frost_readback_size = 0;
    }
    frost.texture_id = ImTextureID_Invalid;
    frost.pending_upload = false;
    frost.captured = false;
    frost.updated = false;
    frost.capture_requested = false;
    frost.last_capture = {};
    frost.last_request = {};
    frost.width = 0;
    frost.height = 0;
    frost.source_width = 0;
    frost.source_height = 0;
    frost.row_pitch = 0;
    frost.pixels.clear();
    frost.scratch.clear();
    frost.downsampled.clear();
}

void dx12_wait_idle() {
    auto& state = g.dx12;
    if (g.queue == nullptr || state.fence == nullptr || state.fence_event == nullptr) return;
    const UINT64 value = ++state.fence_value;
    if (SUCCEEDED(g.queue->Signal(state.fence, value)) && state.fence->GetCompletedValue() < value) {
        state.fence->SetEventOnCompletion(value, state.fence_event);
        WaitForSingleObject(state.fence_event, 2000);
    }
}

void dx12_release_targets() {
    auto& state = g.dx12;
    for (auto& frame : state.frames) safe_release(frame.buffer);
    state.targets_valid = false;
}

void dx12_shutdown() {
    if (g.backend != Backend::dx12) return;
    auto& state = g.dx12;
    dx12_wait_idle();
    frost_release();
    ImGui_ImplDX12_Shutdown();
    dx12_release_targets();
    for (auto& frame : state.frames) {
        safe_release(frame.frost_upload);
        safe_release(frame.allocator);
    }
    state.frames.clear();
    safe_release(state.command_list);
    safe_release(state.rtv_heap);
    safe_release(state.srv_heap);
    safe_release(state.fence);
    if (state.fence_event != nullptr) CloseHandle(state.fence_event);
    state.fence_event = nullptr;
    safe_release(state.device);
    state.fence_value = 0;
    state.srv_used.assign(srv_heap_size, false);
    g.backend = Backend::none;
}

bool dx12_create_targets(IDXGISwapChain3* swap_chain) {
    auto& state = g.dx12;
    for (UINT i = 0; i < state.frames.size(); ++i) {
        ID3D12Resource* buffer = nullptr;
        if (FAILED(swap_chain->GetBuffer(i, IID_PPV_ARGS(&buffer))) || buffer == nullptr) return false;
        state.frames[i].buffer = buffer;
        state.device->CreateRenderTargetView(buffer, nullptr, state.frames[i].rtv);
    }
    state.targets_valid = true;
    return true;
}

bool dx12_prepare(IDXGISwapChain3* swap_chain, ID3D12Device* device) {
    auto& state = g.dx12;
    if (g.backend == Backend::dx12 && state.device != device) dx12_shutdown(); // device was recreated
    if (g.backend != Backend::dx12) {
        if (g.queue == nullptr || g.queue_device != device) return false; // wait for the game's queue
        DXGI_SWAP_CHAIN_DESC desc{};
        if (FAILED(swap_chain->GetDesc(&desc)) || desc.BufferCount == 0) return false;

        state.device = device;
        device->AddRef();
        state.format = desc.BufferDesc.Format;
        state.rtv_increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        state.srv_increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
        rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtv_desc.NumDescriptors = desc.BufferCount;
        D3D12_DESCRIPTOR_HEAP_DESC srv_desc{};
        srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        srv_desc.NumDescriptors = srv_heap_size;
        srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        bool ok = SUCCEEDED(device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&state.rtv_heap))) &&
                  SUCCEEDED(device->CreateDescriptorHeap(&srv_desc, IID_PPV_ARGS(&state.srv_heap))) &&
                  SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&state.fence)));
        state.fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        ok = ok && state.fence_event != nullptr;

        state.frames.assign(desc.BufferCount, {});
        D3D12_CPU_DESCRIPTOR_HANDLE handle = ok ? state.rtv_heap->GetCPUDescriptorHandleForHeapStart()
                                                : D3D12_CPU_DESCRIPTOR_HANDLE{};
        for (auto& frame : state.frames) {
            frame.rtv = handle;
            handle.ptr += state.rtv_increment;
            ok = ok && SUCCEEDED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                                IID_PPV_ARGS(&frame.allocator)));
        }
        ok = ok && SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                       state.frames[0].allocator, nullptr,
                                                       IID_PPV_ARGS(&state.command_list)));
        if (ok) state.command_list->Close();
        if (ok) {
            init_imgui_context();
            ImGui_ImplDX12_InitInfo info;
            info.Device = device;
            info.CommandQueue = g.queue;
            info.NumFramesInFlight = static_cast<int>(desc.BufferCount);
            info.RTVFormat = state.format;
            info.SrvDescriptorHeap = state.srv_heap;
            info.SrvDescriptorAllocFn = srv_alloc;
            info.SrvDescriptorFreeFn = srv_free;
            ok = ImGui_ImplDX12_Init(&info);
        }
        g.backend = Backend::dx12; // so shutdown cleans up partial state too
        if (!ok) {
            dx12_shutdown();
            return false;
        }
    }
    if (!state.targets_valid && !dx12_create_targets(swap_chain)) {
        dx12_release_targets();
        return false;
    }
    return true;
}

bool frost_prepare_capture_buffers(UINT source_width, UINT source_height) {
    auto& frost = g.frost;
    if (source_width < 32 || source_height < 32 || source_width > 16384 || source_height > 16384)
        return false;
    const UINT width = std::max(1U, source_width / 4U);
    const UINT height = std::max(1U, source_height / 4U);
    if (frost.width != width || frost.height != height) {
        frost_release();
        frost.width = width;
        frost.height = height;
        const auto byte_count = static_cast<std::size_t>(width) * height * 4U;
        frost.pixels.resize(byte_count);
        frost.scratch.resize(byte_count);
        frost.downsampled.resize(byte_count);
    }
    return true;
}

bool frost_process_capture(const std::uint8_t* source, UINT source_width, UINT source_height,
                           std::size_t source_pitch, DXGI_FORMAT format) {
    auto& frost = g.frost;
    const bool bgra = format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                      format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const bool rgba = format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                      format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    if (source == nullptr || (!bgra && !rgba) ||
        !frost_prepare_capture_buffers(source_width, source_height)) return false;

    for (UINT y = 0; y < frost.height; ++y) {
        const UINT sy = std::min(source_height - 1U,
            static_cast<UINT>((static_cast<std::uint64_t>(y) * source_height) / frost.height));
        const auto* input_row = source + static_cast<std::size_t>(sy) * source_pitch;
        for (UINT x = 0; x < frost.width; ++x) {
            const UINT sx = std::min(source_width - 1U,
                static_cast<UINT>((static_cast<std::uint64_t>(x) * source_width) / frost.width));
            const auto* pixel = input_row + static_cast<std::size_t>(sx) * 4U;
            auto* output = frost.downsampled.data() +
                (static_cast<std::size_t>(y) * frost.width + x) * 4U;
            if (bgra) std::memcpy(output, pixel, 4U);
            else {
                output[0] = pixel[2];
                output[1] = pixel[1];
                output[2] = pixel[0];
                output[3] = pixel[3];
            }
        }
    }

    const UINT radius = std::clamp(std::min(frost.width, frost.height) / 80U, 2U, 5U);
    for (UINT y = 0; y < frost.height; ++y) {
        const auto* input = frost.downsampled.data() + static_cast<std::size_t>(y) * frost.width * 4U;
        auto* output = frost.scratch.data() + static_cast<std::size_t>(y) * frost.width * 4U;
        unsigned sums[4]{};
        for (UINT i = 0; i <= std::min(radius, frost.width - 1U); ++i)
            for (UINT c = 0; c < 4; ++c) sums[c] += input[i * 4U + c];
        for (UINT x = 0; x < frost.width; ++x) {
            const UINT first = x > radius ? x - radius : 0;
            const UINT last = std::min(frost.width - 1U, x + radius);
            const unsigned count = last - first + 1U;
            for (UINT c = 0; c < 4; ++c)
                output[x * 4U + c] = static_cast<std::uint8_t>(sums[c] / count);
            if (x >= radius)
                for (UINT c = 0; c < 4; ++c) sums[c] -= input[(x - radius) * 4U + c];
            if (x + radius + 1U < frost.width)
                for (UINT c = 0; c < 4; ++c) sums[c] += input[(x + radius + 1U) * 4U + c];
        }
    }
    for (UINT x = 0; x < frost.width; ++x) {
        unsigned sums[4]{};
        for (UINT i = 0; i <= std::min(radius, frost.height - 1U); ++i) {
            const auto offset = (static_cast<std::size_t>(i) * frost.width + x) * 4U;
            for (UINT c = 0; c < 4; ++c) sums[c] += frost.scratch[offset + c];
        }
        for (UINT y = 0; y < frost.height; ++y) {
            const UINT first = y > radius ? y - radius : 0;
            const UINT last = std::min(frost.height - 1U, y + radius);
            const unsigned count = last - first + 1U;
            const auto output_offset = (static_cast<std::size_t>(y) * frost.width + x) * 4U;
            for (UINT c = 0; c < 4; ++c)
                frost.pixels[output_offset + c] = static_cast<std::uint8_t>(sums[c] / count);
            if (y >= radius) {
                const auto remove_offset = (static_cast<std::size_t>(y - radius) * frost.width + x) * 4U;
                for (UINT c = 0; c < 4; ++c) sums[c] -= frost.scratch[remove_offset + c];
            }
            if (y + radius + 1U < frost.height) {
                const auto add_offset = (static_cast<std::size_t>(y + radius + 1U) * frost.width + x) * 4U;
                for (UINT c = 0; c < 4; ++c) sums[c] += frost.scratch[add_offset + c];
            }
        }
    }

    std::uint64_t luminance_sum = 0;
    for (std::size_t index = 0; index < frost.pixels.size(); index += 4) {
        frost.pixels[index + 3] = 255;
        luminance_sum += static_cast<std::uint64_t>(frost.pixels[index]) +
                         frost.pixels[index + 1] + frost.pixels[index + 2];
    }
    if (luminance_sum < static_cast<std::uint64_t>(frost.width) * frost.height * 3U * 3U)
        return false;

    frost.source_width = source_width;
    frost.source_height = source_height;
    frost.captured = true;
    frost.updated = true;
    frost.last_capture = std::chrono::steady_clock::now();
    return true;
}

bool frost_capture_dx11(IDXGISwapChain* swap_chain, ID3D11DeviceContext* context,
                        UINT source_width, UINT source_height) {
    auto& frost = g.frost;
    frost.updated = false;
    if (swap_chain == nullptr || context == nullptr ||
        !frost_prepare_capture_buffers(source_width, source_height)) return false;

    for (auto& slot : frost.dx11_readbacks) {
        if (!slot.pending) continue;
        const HRESULT ready = context->GetData(slot.query, nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (ready != S_OK) continue;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(context->Map(slot.texture, 0, D3D11_MAP_READ,
                                   D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
            frost_process_capture(static_cast<const std::uint8_t*>(mapped.pData),
                                  slot.source_width, slot.source_height, mapped.RowPitch,
                                  slot.source_format);
            context->Unmap(slot.texture, 0);
            slot.pending = false;
        }
    }

    const auto now = std::chrono::steady_clock::now();
    if (frost.last_request == std::chrono::steady_clock::time_point{} ||
        now - frost.last_request >= std::chrono::milliseconds(50)) {
        Dx11Readback* slot = nullptr;
        for (UINT attempt = 0; attempt < frost.dx11_readbacks.size(); ++attempt) {
            const UINT index = (frost.dx11_next_readback + attempt) %
                               static_cast<UINT>(frost.dx11_readbacks.size());
            if (!frost.dx11_readbacks[index].pending) {
                slot = &frost.dx11_readbacks[index];
                frost.dx11_next_readback = (index + 1U) %
                    static_cast<UINT>(frost.dx11_readbacks.size());
                break;
            }
        }
        if (slot != nullptr) {
            IDXGISwapChain3* swap_chain3 = nullptr;
            UINT buffer_index = 0;
            if (SUCCEEDED(swap_chain->QueryInterface(IID_PPV_ARGS(&swap_chain3))) &&
                swap_chain3 != nullptr) {
                buffer_index = swap_chain3->GetCurrentBackBufferIndex();
                swap_chain3->Release();
            }
            ID3D11Texture2D* back_buffer = nullptr;
            if (SUCCEEDED(swap_chain->GetBuffer(buffer_index, IID_PPV_ARGS(&back_buffer))) &&
                back_buffer != nullptr) {
                D3D11_TEXTURE2D_DESC source_desc{};
                back_buffer->GetDesc(&source_desc);
                const bool format_supported =
                    source_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                    source_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
                    source_desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
                    source_desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
                if (format_supported && source_desc.SampleDesc.Count == 1) {
                    if (slot->texture == nullptr || slot->source_width != source_desc.Width ||
                        slot->source_height != source_desc.Height ||
                        slot->source_format != source_desc.Format) {
                        safe_release(slot->query);
                        safe_release(slot->texture);
                        D3D11_TEXTURE2D_DESC staging = source_desc;
                        staging.Usage = D3D11_USAGE_STAGING;
                        staging.BindFlags = 0;
                        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                        staging.MiscFlags = 0;
                        D3D11_QUERY_DESC query_desc{D3D11_QUERY_EVENT, 0};
                        if (FAILED(g.dx11.device->CreateTexture2D(&staging, nullptr, &slot->texture)) ||
                            FAILED(g.dx11.device->CreateQuery(&query_desc, &slot->query))) {
                            safe_release(slot->query);
                            safe_release(slot->texture);
                        } else {
                            slot->source_width = source_desc.Width;
                            slot->source_height = source_desc.Height;
                            slot->source_format = source_desc.Format;
                        }
                    }
                    if (slot->texture != nullptr && slot->query != nullptr) {
                        context->CopyResource(slot->texture, back_buffer);
                        context->End(slot->query);
                        slot->pending = true;
                        frost.last_request = now;
                    }
                }
                back_buffer->Release();
            }
        }
    }
    return frost.captured;
}
ImTextureID frost_update_dx11(ID3D11Device* device, ID3D11DeviceContext* context) {
    auto& frost = g.frost;
    if (!frost.captured || device == nullptr || context == nullptr) return ImTextureID_Invalid;
    if (frost.dx11_texture == nullptr) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = frost.width;
        desc.Height = frost.height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &frost.dx11_texture)) ||
            FAILED(device->CreateShaderResourceView(frost.dx11_texture, nullptr, &frost.dx11_view))) {
            safe_release(frost.dx11_view);
            safe_release(frost.dx11_texture);
            return ImTextureID_Invalid;
        }
    }
    context->UpdateSubresource(frost.dx11_texture, 0, nullptr, frost.pixels.data(), frost.width * 4U, 0);
    frost.texture_id = static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(frost.dx11_view));
    return frost.texture_id;
}

bool frost_ensure_dx12(ID3D12Device* device) {
    auto& frost = g.frost;
    auto& state = g.dx12;
    if (!frost.captured || device == nullptr || state.srv_heap == nullptr) return false;
    if (frost.dx12_texture != nullptr) return true;
    frost.row_pitch = (frost.width * 4U + 255U) & ~255U;
    D3D12_RESOURCE_DESC texture{};
    texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture.Width = frost.width;
    texture.Height = frost.height;
    texture.DepthOrArraySize = 1;
    texture.MipLevels = 1;
    texture.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    texture.SampleDesc.Count = 1;
    texture.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    D3D12_HEAP_PROPERTIES default_heap{};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &texture,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
            IID_PPV_ARGS(&frost.dx12_texture)))) return false;

    srv_alloc(nullptr, &frost.dx12_cpu, &frost.dx12_gpu);
    if (frost.dx12_gpu.ptr == 0) {
        safe_release(frost.dx12_texture);
        return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Format = texture.Format;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(frost.dx12_texture, &srv, frost.dx12_cpu);

    D3D12_HEAP_PROPERTIES upload_heap{};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC upload{};
    upload.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upload.Width = static_cast<UINT64>(frost.row_pitch) * frost.height;
    upload.Height = 1;
    upload.DepthOrArraySize = 1;
    upload.MipLevels = 1;
    upload.SampleDesc.Count = 1;
    upload.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    for (auto& frame : state.frames) {
        if (FAILED(device->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &upload,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&frame.frost_upload)))) {
            frost_release();
            return false;
        }
    }
    frost.texture_id = static_cast<ImTextureID>(frost.dx12_gpu.ptr);
    return true;
}

bool dx12_prepare_readback(ID3D12Device* device, Dx12Frame& frame, ID3D12Resource* source) {
    if (device == nullptr || source == nullptr) return false;
    D3D12_RESOURCE_DESC desc = source->GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 ||
        desc.Width == 0 || desc.Height == 0 || desc.Width > 16384 || desc.Height > 16384 ||
        (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
         desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
         desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
         desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)) return false;
    if (frame.frost_readback != nullptr && frame.frost_source_width == desc.Width &&
        frame.frost_source_height == desc.Height && frame.frost_source_format == desc.Format)
        return true;
    if (frame.frost_readback_pending) return false;
    safe_release(frame.frost_readback);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT rows = 0;
    UINT64 row_size = 0;
    UINT64 total_size = 0;
    device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, &rows, &row_size, &total_size);
    if (total_size == 0 || footprint.Footprint.RowPitch == 0) return false;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = total_size;
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&frame.frost_readback))))
        return false;
    frame.frost_readback_size = total_size;
    frame.frost_footprint_offset = footprint.Offset;
    frame.frost_row_pitch = footprint.Footprint.RowPitch;
    frame.frost_source_format = desc.Format;
    frame.frost_source_width = static_cast<UINT>(desc.Width);
    frame.frost_source_height = desc.Height;
    return true;
}

void dx12_poll_readbacks() {
    auto& state = g.dx12;
    if (state.fence == nullptr) return;
    for (auto& frame : state.frames) {
        if (!frame.frost_readback_pending || frame.frost_readback == nullptr ||
            state.fence->GetCompletedValue() < frame.fence_value) continue;
        void* mapped = nullptr;
        D3D12_RANGE range{0, static_cast<SIZE_T>(frame.frost_readback_size)};
        if (SUCCEEDED(frame.frost_readback->Map(0, &range, &mapped)) && mapped != nullptr) {
            frost_process_capture(static_cast<const std::uint8_t*>(mapped) + frame.frost_footprint_offset,
                frame.frost_source_width, frame.frost_source_height, frame.frost_row_pitch,
                frame.frost_source_format);
            D3D12_RANGE no_write{0, 0};
            frame.frost_readback->Unmap(0, &no_write);
        }
        frame.frost_readback_pending = false;
    }
}

void dx12_render(IDXGISwapChain3* swap_chain, ImDrawData* draw_data) {
    auto& state = g.dx12;
    const UINT index = swap_chain->GetCurrentBackBufferIndex();
    if (index >= state.frames.size() || state.frames[index].buffer == nullptr) return;
    Dx12Frame& frame = state.frames[index];

    // Never block Present waiting for the GPU. If this swap-chain buffer is still
    // in flight, skip one overlay frame and let the game continue normally.
    if (frame.fence_value != 0 && state.fence->GetCompletedValue() < frame.fence_value) return;
    if (FAILED(frame.allocator->Reset()) ||
        FAILED(state.command_list->Reset(frame.allocator, nullptr)))
        return;

    bool capture_recorded = false;
    if (Runtime::instance().gui_open() && !frame.frost_readback_pending &&
        (g.frost.last_request == std::chrono::steady_clock::time_point{} ||
         std::chrono::steady_clock::now() - g.frost.last_request >= std::chrono::milliseconds(50)) &&
        dx12_prepare_readback(state.device, frame, frame.buffer)) {
        D3D12_RESOURCE_BARRIER capture_barrier{};
        capture_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        capture_barrier.Transition.pResource = frame.buffer;
        capture_barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        capture_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        capture_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        state.command_list->ResourceBarrier(1, &capture_barrier);
        D3D12_TEXTURE_COPY_LOCATION source_location{};
        source_location.pResource = frame.buffer;
        source_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        source_location.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION readback_location{};
        readback_location.pResource = frame.frost_readback;
        readback_location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        readback_location.PlacedFootprint.Offset = frame.frost_footprint_offset;
        readback_location.PlacedFootprint.Footprint.Format = frame.frost_source_format;
        readback_location.PlacedFootprint.Footprint.Width = frame.frost_source_width;
        readback_location.PlacedFootprint.Footprint.Height = frame.frost_source_height;
        readback_location.PlacedFootprint.Footprint.Depth = 1;
        readback_location.PlacedFootprint.Footprint.RowPitch = frame.frost_row_pitch;
        state.command_list->CopyTextureRegion(&readback_location, 0, 0, 0, &source_location, nullptr);
        capture_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        capture_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        state.command_list->ResourceBarrier(1, &capture_barrier);
        capture_recorded = true;
    }

    if (g.frost.pending_upload && g.frost.dx12_texture != nullptr && frame.frost_upload != nullptr) {
        void* mapped = nullptr;
        D3D12_RANGE no_read{0, 0};
        if (SUCCEEDED(frame.frost_upload->Map(0, &no_read, &mapped)) && mapped != nullptr) {
            const auto* source = g.frost.pixels.data();
            for (UINT row = 0; row < g.frost.height; ++row)
                std::memcpy(static_cast<std::uint8_t*>(mapped) +
                                static_cast<std::size_t>(row) * g.frost.row_pitch,
                            source + static_cast<std::size_t>(row) * g.frost.width * 4U,
                            g.frost.width * 4U);
            D3D12_RANGE written{0, static_cast<SIZE_T>(g.frost.row_pitch) * g.frost.height};
            frame.frost_upload->Unmap(0, &written);

            D3D12_RESOURCE_BARRIER frost_barrier{};
            frost_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            frost_barrier.Transition.pResource = g.frost.dx12_texture;
            frost_barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            frost_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            frost_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            state.command_list->ResourceBarrier(1, &frost_barrier);

            D3D12_TEXTURE_COPY_LOCATION source_location{};
            source_location.pResource = frame.frost_upload;
            source_location.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            source_location.PlacedFootprint.Footprint.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            source_location.PlacedFootprint.Footprint.Width = g.frost.width;
            source_location.PlacedFootprint.Footprint.Height = g.frost.height;
            source_location.PlacedFootprint.Footprint.Depth = 1;
            source_location.PlacedFootprint.Footprint.RowPitch = g.frost.row_pitch;
            D3D12_TEXTURE_COPY_LOCATION destination_location{};
            destination_location.pResource = g.frost.dx12_texture;
            destination_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            destination_location.SubresourceIndex = 0;
            state.command_list->CopyTextureRegion(&destination_location, 0, 0, 0,
                                                   &source_location, nullptr);

            frost_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            frost_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            state.command_list->ResourceBarrier(1, &frost_barrier);
        }
        g.frost.pending_upload = false;
    }

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = frame.buffer;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    state.command_list->ResourceBarrier(1, &barrier);
    state.command_list->OMSetRenderTargets(1, &frame.rtv, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[] = {state.srv_heap};
    state.command_list->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(draw_data, state.command_list);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    state.command_list->ResourceBarrier(1, &barrier);
    if (FAILED(state.command_list->Close())) return;

    ID3D12CommandList* lists[] = {state.command_list};
    g_execute_original(g.queue, 1, lists); // original: don't re-enter our own detour
    frame.fence_value = ++state.fence_value;
    g.queue->Signal(state.fence, frame.fence_value);
    if (capture_recorded) {
        frame.frost_readback_pending = true;
        g.frost.last_request = std::chrono::steady_clock::now();
    }
}

// ---------------------------------------------------------------- per-frame

HWND window_for(IDXGISwapChain* swap_chain) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (SUCCEEDED(swap_chain->GetDesc(&desc)) && desc.OutputWindow != nullptr) return desc.OutputWindow;
    return nullptr;
}

UINT current_buffer_index(IDXGISwapChain* swap_chain) {
    IDXGISwapChain3* swap_chain3 = nullptr;
    if (swap_chain != nullptr &&
        SUCCEEDED(swap_chain->QueryInterface(IID_PPV_ARGS(&swap_chain3))) && swap_chain3 != nullptr) {
        const UINT index = swap_chain3->GetCurrentBackBufferIndex();
        swap_chain3->Release();
        return index;
    }
    return 0;
}

void draw_frame(IDXGISwapChain* swap_chain) {
    Runtime& runtime = Runtime::instance();
    if (!runtime.running()) return;

    HWND window = window_for(swap_chain);
    if (window == nullptr) return;
    if (g.window == nullptr) {
        g.window = window;
        runtime.attach_window(window);
    }
    // Minecraft may create additional swap chains for menus/video surfaces.
    // Keep the overlay and its FPS sample bound to the game's main window.
    if (window != g.window) return;

    ID3D12Device* device12 = nullptr;
    ID3D11Device* device11 = nullptr;
    IDXGISwapChain3* swap_chain3 = nullptr;
    const bool is_dx12 = SUCCEEDED(swap_chain->GetDevice(IID_PPV_ARGS(&device12))) && device12 != nullptr;
    bool ready = false;
    if (is_dx12) {
        if (SUCCEEDED(swap_chain->QueryInterface(IID_PPV_ARGS(&swap_chain3))) && swap_chain3 != nullptr)
            ready = dx12_prepare(swap_chain3, device12);
    } else if (SUCCEEDED(swap_chain->GetDevice(IID_PPV_ARGS(&device11))) && device11 != nullptr) {
        ready = dx11_prepare(swap_chain, device11);
    }

    if (ready) {
        RECT client{};
        GetClientRect(window, &client);
        DXGI_SWAP_CHAIN_DESC desc{};
        swap_chain->GetDesc(&desc);
        const float width = static_cast<float>(desc.BufferDesc.Width);
        const float height = static_cast<float>(desc.BufferDesc.Height);

        ImTextureID frost_texture = ImTextureID_Invalid;
        if (runtime.gui_open()) {
            if (g.backend == Backend::dx12) {
                dx12_poll_readbacks();
                g.frost.updated = false;
                if (frost_ensure_dx12(g.dx12.device)) {
                    if (g.frost.updated) g.frost.pending_upload = true;
                    frost_texture = g.frost.texture_id;
                }
            } else if (frost_capture_dx11(swap_chain, g.dx11.context,
                                          desc.BufferDesc.Width, desc.BufferDesc.Height)) {
                if (g.frost.updated)
                    frost_texture = frost_update_dx11(g.dx11.device, g.dx11.context);
                else
                    frost_texture = g.frost.texture_id;
            }
        } else {
            g.frost.texture_id = ImTextureID_Invalid;
            g.frost.captured = false;
            g.frost.updated = false;
            g.frost.pending_upload = false;
            g.frost.capture_requested = false;
        }

        const auto now = std::chrono::steady_clock::now();
        const float delta = g.last_frame == std::chrono::steady_clock::time_point{}
            ? 1.0f / 60.0f : std::chrono::duration<float>(now - g.last_frame).count();
        g.last_frame = now;

        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = {width, height};
        io.DeltaTime = delta > 0.0f ? delta : 1.0f / 60.0f;
        if (g.backend == Backend::dx12) ImGui_ImplDX12_NewFrame(); else ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        runtime.render(*ImGui::GetBackgroundDrawList(), g.regular, g.semibold, width, height,
                       frost_texture);
        ImGui::Render();
        ImDrawData* draw_data = ImGui::GetDrawData();
        if (g.backend == Backend::dx12) {
            dx12_render(swap_chain3, draw_data);
        } else {
            const UINT index = current_buffer_index(swap_chain);
            if (index < g.dx11.targets.size() && g.dx11.targets[index] != nullptr) {
                g.dx11.context->OMSetRenderTargets(1, &g.dx11.targets[index], nullptr);
                ImGui_ImplDX11_RenderDrawData(draw_data);
            }
        }
    }
    safe_release(swap_chain3);
    safe_release(device12);
    safe_release(device11);
}

void present_hook_body(IDXGISwapChain* swap_chain, UINT flags) {
    if ((flags & DXGI_PRESENT_TEST) != 0) return;
    const HWND window = window_for(swap_chain);
    if (window == nullptr) return;
    if (g.window == nullptr) {
        g.window = window;
        Runtime::instance().attach_window(window);
    }
    if (window != g.window) return;
#if defined(_MSC_VER)
    // Never let an overlay fault take the game down (MSVC structured exceptions).
    __try {
        Runtime::instance().on_present();
        draw_frame(swap_chain);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        OutputDebugStringA("Aqua: exception while drawing a frame; skipped.\n");
    }
#else
    try {
        Runtime::instance().on_present();
        draw_frame(swap_chain);
    } catch (...) {
        OutputDebugStringA("Aqua: exception while drawing a frame; skipped.\n");
    }
#endif
}

HRESULT STDMETHODCALLTYPE present_hook(IDXGISwapChain* swap_chain, UINT sync, UINT flags) {
    if (g_present_depth++ == 0) present_hook_body(swap_chain, flags);
    const UINT effective_sync = (flags & DXGI_PRESENT_TEST) != 0 ? sync
        : Runtime::instance().present_sync_interval(sync);
    const HRESULT result = g_present_original(swap_chain, effective_sync, flags);
    --g_present_depth;
    return result;
}

HRESULT STDMETHODCALLTYPE present1_hook(IDXGISwapChain1* swap_chain, UINT sync, UINT flags,
                                        const DXGI_PRESENT_PARAMETERS* parameters) {
    if (g_present_depth++ == 0) present_hook_body(swap_chain, flags);
    const UINT effective_sync = (flags & DXGI_PRESENT_TEST) != 0 ? sync
        : Runtime::instance().present_sync_interval(sync);
    const HRESULT result = g_present1_original(swap_chain, effective_sync, flags, parameters);
    --g_present_depth;
    return result;
}

void shutdown_backend_for_transition();

HRESULT STDMETHODCALLTYPE resize_hook(IDXGISwapChain* swap_chain, UINT count, UINT width, UINT height,
                                      DXGI_FORMAT format, UINT flags) {
    // Tear down the overlay backend before DXGI releases/recreates its buffers.
    // Reinitializing on the next Present also refreshes DX12 frame count/RTVs,
    // which can change during fullscreen and resolution transitions.
    if (window_for(swap_chain) == g.window) shutdown_backend_for_transition();
    return g_resize_original(swap_chain, count, width, height, format, flags);
}

void shutdown_backend_for_transition() {
    if (g.backend == Backend::dx12) dx12_shutdown();
    else if (g.backend == Backend::dx11) dx11_shutdown();
}

HRESULT STDMETHODCALLTYPE resize1_hook(IDXGISwapChain3* swap_chain, UINT count, UINT width,
                                        UINT height, DXGI_FORMAT format, UINT flags,
                                        const UINT* node_masks, IUnknown* const* queues) {
    if (window_for(swap_chain) == g.window) shutdown_backend_for_transition();
    return g_resize1_original(swap_chain, count, width, height, format, flags, node_masks, queues);
}

HRESULT STDMETHODCALLTYPE fullscreen_hook(IDXGISwapChain* swap_chain, BOOL fullscreen,
                                           IDXGIOutput* target) {
    if (window_for(swap_chain) == g.window) shutdown_backend_for_transition();
    return g_fullscreen_original(swap_chain, fullscreen, target);
}

void STDMETHODCALLTYPE execute_hook(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) {
    if (g.queue == nullptr && queue != nullptr) {
        const D3D12_COMMAND_QUEUE_DESC desc = queue->GetDesc();
        if (desc.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            ID3D12Device* device = nullptr;
            if (SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&device)))) {
                g.queue = queue;
                queue->AddRef();
                g.queue_device = device; // reference kept for identity comparison only
                device->Release();
            }
        }
    }
    g_execute_original(queue, count, lists);
}

// ---------------------------------------------------------------- vtable discovery

struct Vtables {
    void* present{};
    void* present1{};
    void* resize{};
    void* resize1{};
    void* fullscreen{};
    void* execute{};
};

LRESULT CALLBACK dummy_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    return DefWindowProcW(window, message, wparam, lparam);
}

bool discover_vtables(Vtables& out) {
    WNDCLASSEXW window_class{};
    window_class.cbSize = sizeof(window_class);
    window_class.lpfnWndProc = dummy_proc;
    window_class.hInstance = g_module;
    window_class.lpszClassName = L"AquaBedrockHookProbe";
    RegisterClassExW(&window_class);
    HWND window = CreateWindowExW(0, window_class.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 64, 64,
                                  nullptr, nullptr, g_module, nullptr);
    if (window == nullptr) return false;

    bool found = false;
    IDXGIFactory2* factory = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = 64;
        desc.Height = 64;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

        ID3D12Device* device12 = nullptr;
        ID3D12CommandQueue* queue = nullptr;
        IDXGISwapChain1* swap_chain = nullptr;
        if (SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device12)))) {
            D3D12_COMMAND_QUEUE_DESC queue_desc{};
            queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            if (SUCCEEDED(device12->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue))) &&
                SUCCEEDED(factory->CreateSwapChainForHwnd(queue, window, &desc, nullptr, nullptr, &swap_chain))) {
                out.execute = (*reinterpret_cast<void***>(queue))[10];
                found = true;
            }
        }
        if (!found) { // no D3D12: probe through a D3D11 device instead
            ID3D11Device* device11 = nullptr;
            ID3D11DeviceContext* context = nullptr;
            if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                            D3D11_SDK_VERSION, &device11, nullptr, &context)) &&
                SUCCEEDED(factory->CreateSwapChainForHwnd(device11, window, &desc, nullptr, nullptr,
                                                          &swap_chain)))
                found = true;
            safe_release(context);
            safe_release(device11);
        }
        if (found && swap_chain != nullptr) {
            void** vtable = *reinterpret_cast<void***>(swap_chain);
            out.present = vtable[8];
            out.resize = vtable[13];
            out.fullscreen = vtable[10];
            out.present1 = vtable[22]; // IDXGISwapChain1::Present1
            IDXGISwapChain3* swap_chain3 = nullptr;
            if (SUCCEEDED(swap_chain->QueryInterface(IID_PPV_ARGS(&swap_chain3))) && swap_chain3 != nullptr) {
                out.resize1 = (*reinterpret_cast<void***>(swap_chain3))[39];
                swap_chain3->Release();
            }
        }
        safe_release(swap_chain);
        safe_release(queue);
        safe_release(device12);
        safe_release(factory);
    }
    DestroyWindow(window);
    UnregisterClassW(window_class.lpszClassName, g_module);
    return found && out.present != nullptr;
}

bool install_hooks() {
    Vtables tables;
    if (!discover_vtables(tables)) return false;
    if (MH_Initialize() != MH_OK) return false;
    bool ok = MH_CreateHook(tables.present, reinterpret_cast<void*>(&present_hook),
                            reinterpret_cast<void**>(&g_present_original)) == MH_OK;
    ok = ok && MH_CreateHook(tables.resize, reinterpret_cast<void*>(&resize_hook),
                             reinterpret_cast<void**>(&g_resize_original)) == MH_OK;
    if (ok && tables.resize1 != nullptr)
        MH_CreateHook(tables.resize1, reinterpret_cast<void*>(&resize1_hook),
                      reinterpret_cast<void**>(&g_resize1_original));
    if (ok && tables.fullscreen != nullptr)
        MH_CreateHook(tables.fullscreen, reinterpret_cast<void*>(&fullscreen_hook),
                      reinterpret_cast<void**>(&g_fullscreen_original));
    if (ok && tables.present1 != nullptr)
        MH_CreateHook(tables.present1, reinterpret_cast<void*>(&present1_hook),
                      reinterpret_cast<void**>(&g_present1_original));
    if (ok && tables.execute != nullptr)
        MH_CreateHook(tables.execute, reinterpret_cast<void*>(&execute_hook),
                      reinterpret_cast<void**>(&g_execute_original));
    if (!ok) return false;
    return MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
}

DWORD WINAPI initialize_thread(LPVOID) {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(g_module, path, MAX_PATH);
    g_module_directory = std::filesystem::path(path).parent_path();
    if (!Runtime::instance().start(g_module_directory)) {
        OutputDebugStringA("Aqua: runtime failed to start.\n");
        return 1;
    }
    if (!install_hooks()) {
        OutputDebugStringA("Aqua: graphics hooks could not be installed.\n");
        Runtime::instance().stop();
        return 1;
    }
    OutputDebugStringA("Aqua: in-game client ready.\n");
    return 0;
}

} // namespace
} // namespace aqua::hook

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        aqua::hook::g_module = module;
        DisableThreadLibraryCalls(module);
        // Never do real work under the loader lock: start on a worker thread.
        HANDLE thread = CreateThread(nullptr, 0, aqua::hook::initialize_thread, nullptr, 0, nullptr);
        if (thread != nullptr) CloseHandle(thread);
    }
    return TRUE;
}
