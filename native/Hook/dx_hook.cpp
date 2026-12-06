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
#include <cstdio>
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
using ExecuteFn = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

PresentFn g_present_original{};
Present1Fn g_present1_original{};
ResizeFn g_resize_original{};
ExecuteFn g_execute_original{};

HMODULE g_module{};
std::filesystem::path g_module_directory;
thread_local int g_present_depth = 0;

enum class Backend { none, dx11, dx12 };

constexpr UINT srv_heap_size = 64;

struct Dx11State {
    ID3D11Device* device{};
    ID3D11DeviceContext* context{};
    ID3D11RenderTargetView* target{};
};

struct Dx12Frame {
    ID3D12CommandAllocator* allocator{};
    ID3D12Resource* buffer{};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    UINT64 fence_value{};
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

struct HookState {
    Backend backend{Backend::none};
    bool imgui_ready{};
    ImFont* regular{};
    ImFont* semibold{};
    Dx11State dx11;
    Dx12State dx12;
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
    if (g.dx11.target == nullptr) {
        ID3D11Texture2D* back_buffer = nullptr;
        if (FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))) || back_buffer == nullptr)
            return false;
        const HRESULT created = g.dx11.device->CreateRenderTargetView(back_buffer, nullptr, &g.dx11.target);
        back_buffer->Release();
        if (FAILED(created)) return false;
    }
    return true;
}

void dx11_release_targets() { safe_release(g.dx11.target); }

void dx11_shutdown() {
    if (g.backend != Backend::dx11) return;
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
    ImGui_ImplDX12_Shutdown();
    dx12_release_targets();
    for (auto& frame : state.frames) safe_release(frame.allocator);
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

void dx12_render(IDXGISwapChain3* swap_chain, ImDrawData* draw_data) {
    auto& state = g.dx12;
    const UINT index = swap_chain->GetCurrentBackBufferIndex();
    if (index >= state.frames.size() || state.frames[index].buffer == nullptr) return;
    Dx12Frame& frame = state.frames[index];

    if (frame.fence_value != 0 && state.fence->GetCompletedValue() < frame.fence_value) {
        state.fence->SetEventOnCompletion(frame.fence_value, state.fence_event);
        WaitForSingleObject(state.fence_event, 2000);
    }
    if (FAILED(frame.allocator->Reset()) ||
        FAILED(state.command_list->Reset(frame.allocator, nullptr)))
        return;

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
}

// ---------------------------------------------------------------- per-frame

HWND window_for(IDXGISwapChain* swap_chain) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (SUCCEEDED(swap_chain->GetDesc(&desc)) && desc.OutputWindow != nullptr) return desc.OutputWindow;
    return nullptr;
}

void draw_frame(IDXGISwapChain* swap_chain) {
    Runtime& runtime = Runtime::instance();
    if (!runtime.running()) return;

    HWND window = window_for(swap_chain);
    if (window == nullptr) return;
    if (window != g.window) {
        g.window = window;
        runtime.attach_window(window);
    }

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

        const auto now = std::chrono::steady_clock::now();
        const float delta = g.last_frame == std::chrono::steady_clock::time_point{}
            ? 1.0f / 60.0f : std::chrono::duration<float>(now - g.last_frame).count();
        g.last_frame = now;

        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = {width, height};
        io.DeltaTime = delta > 0.0f ? delta : 1.0f / 60.0f;
        if (g.backend == Backend::dx12) ImGui_ImplDX12_NewFrame(); else ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        runtime.render(*ImGui::GetBackgroundDrawList(), g.regular, g.semibold, width, height);
        ImGui::Render();
        ImDrawData* draw_data = ImGui::GetDrawData();
        if (g.backend == Backend::dx12) {
            dx12_render(swap_chain3, draw_data);
        } else {
            g.dx11.context->OMSetRenderTargets(1, &g.dx11.target, nullptr);
            ImGui_ImplDX11_RenderDrawData(draw_data);
        }
    }
    safe_release(swap_chain3);
    safe_release(device12);
    safe_release(device11);
}

void present_hook_body(IDXGISwapChain* swap_chain, UINT flags) {
    if ((flags & DXGI_PRESENT_TEST) != 0) return;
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
    const HRESULT result = g_present_original(swap_chain, sync, flags);
    --g_present_depth;
    return result;
}

HRESULT STDMETHODCALLTYPE present1_hook(IDXGISwapChain1* swap_chain, UINT sync, UINT flags,
                                        const DXGI_PRESENT_PARAMETERS* parameters) {
    if (g_present_depth++ == 0) present_hook_body(swap_chain, flags);
    const HRESULT result = g_present1_original(swap_chain, sync, flags, parameters);
    --g_present_depth;
    return result;
}

HRESULT STDMETHODCALLTYPE resize_hook(IDXGISwapChain* swap_chain, UINT count, UINT width, UINT height,
                                      DXGI_FORMAT format, UINT flags) {
    // Back buffer references must be gone before DXGI will resize.
    if (g.backend == Backend::dx12) {
        dx12_wait_idle();
        dx12_release_targets();
    } else if (g.backend == Backend::dx11) {
        dx11_release_targets();
    }
    return g_resize_original(swap_chain, count, width, height, format, flags);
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
            out.present1 = vtable[22]; // IDXGISwapChain1::Present1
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
