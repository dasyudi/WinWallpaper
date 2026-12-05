#include "CoverageProbe.h"
#include <d3d11.h>
#include <dxgi.h>

namespace qj {
const wchar_t* CoverageProbeName(CoverageProbeMode mode) {
    switch (mode) {
    case CoverageProbeMode::Windowed: return L"windowed-fullscreen";
    case CoverageProbeMode::Borderless: return L"borderless-fullscreen";
    case CoverageProbeMode::Fullscreen: return L"application-fullscreen";
    case CoverageProbeMode::Exclusive: return L"dxgi-exclusive-fullscreen";
    case CoverageProbeMode::WorkArea: return L"borderless-work-area";
    default: return L"invalid";
    }
}
namespace {
struct Probe {
    CoverageProbeMode mode{};
    HWND window{};
    MONITORINFO primary{sizeof(primary)};
    bool entered{}, presented{};
    HRESULT error{S_OK};
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain> swapchain;
    ComPtr<ID3D11RenderTargetView> target;

    void CloseRenderer() {
        KillTimer(window, 1);
        if (swapchain) swapchain->SetFullscreenState(FALSE, nullptr);
        if (context) { context->ClearState(); context->Flush(); }
        target.Reset(); swapchain.Reset(); context.Reset(); device.Reset();
        entered = presented = false;
    }
    void Present() {
        if (!target || !swapchain) return;
        const float color[] = {0.04f, 0.14f, 0.18f, 1.0f};
        context->ClearRenderTargetView(target.Get(), color);
        const HRESULT result = swapchain->Present(1, 0);
        if (FAILED(result)) { error = result; CloseRenderer(); }
        else if (result == S_OK) presented = true;
    }
    void Enter() {
        if (entered || FAILED(error)) return;
        try {
            if (mode != CoverageProbeMode::Exclusive) {
                const auto style = mode == CoverageProbeMode::Windowed ? WS_OVERLAPPEDWINDOW : WS_POPUP;
                RECT bounds = mode == CoverageProbeMode::WorkArea ? primary.rcWork : primary.rcMonitor;
                if (mode == CoverageProbeMode::Windowed)
                    CheckWin(AdjustWindowRectEx(&bounds, style, FALSE, 0), L"计算窗口化全屏边界失败");
                SetWindowLongPtrW(window, GWL_STYLE, style);
                CheckWin(SetWindowPos(window, HWND_TOP, bounds.left, bounds.top,
                    bounds.right - bounds.left, bounds.bottom - bounds.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW), L"设置全屏探针失败");
            }
            RECT client{}; GetClientRect(window, &client);
            DXGI_SWAP_CHAIN_DESC description{};
            description.BufferDesc.Width = static_cast<UINT>(client.right);
            description.BufferDesc.Height = static_cast<UINT>(client.bottom);
            description.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            description.SampleDesc.Count = 1;
            description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            description.BufferCount = 2;
            description.OutputWindow = window;
            description.Windowed = TRUE;
            description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            // Keep the desktop resolution and refresh rate; only request output ownership.
            description.Flags = 0;
            const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
            Check(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &description, &swapchain, &device, nullptr, &context), L"创建全屏测试交换链失败");
            if (mode == CoverageProbeMode::Exclusive) {
                ComPtr<IDXGIOutput> output;
                Check(swapchain->GetContainingOutput(&output), L"读取测试输出失败");
                Check(swapchain->SetFullscreenState(TRUE, output.Get()), L"进入 DXGI 独占全屏失败");
                Check(swapchain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, description.Flags), L"调整独占全屏缓冲失败");
            }
            ComPtr<ID3D11Texture2D> buffer;
            Check(swapchain->GetBuffer(0, IID_PPV_ARGS(&buffer)), L"读取测试画面失败");
            Check(device->CreateRenderTargetView(buffer.Get(), nullptr, &target), L"创建测试画面失败");
            entered = true;
            Present(); SetTimer(window, 1, 33, nullptr);
        } catch (const Failure& failure) { error = failure.code; CloseRenderer(); }
    }
    LRESULT State() const {
        if (FAILED(error)) return ProbeFailed;
        if (!entered || !swapchain) return 0;
        BOOL fullscreen{};
        ComPtr<IDXGIOutput> output;
        if (FAILED(swapchain->GetFullscreenState(&fullscreen, &output))) return ProbeFailed;
        if (fullscreen) {
            DXGI_OUTPUT_DESC description{};
            if (!output || FAILED(output->GetDesc(&description)) ||
                description.Monitor != MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY)) return ProbeFailed;
        }
        return ProbeReady | (fullscreen ? ProbeExclusive : ProbeWindowed) | (presented ? ProbePresented : 0);
    }
    void Leave() {
        CloseRenderer();
        SetWindowLongPtrW(window, GWL_STYLE, WS_OVERLAPPEDWINDOW);
        SetWindowPos(window, HWND_NOTOPMOST, primary.rcMonitor.left + 80, primary.rcMonitor.top + 80,
            800, 500, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
};
LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) {
        auto* probe = static_cast<Probe*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
        probe->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(probe));
    }
    auto* probe = reinterpret_cast<Probe*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!probe) return DefWindowProcW(window, message, wparam, lparam);
    switch (message) {
    case MsgProbeEnter: probe->Enter(); return SUCCEEDED(probe->error);
    case MsgProbeState: return probe->State();
    case MsgProbeLeave: probe->Leave(); return 1;
    case WM_TIMER:
        if (wparam == 1) probe->Present();
        else if (wparam == 2) SendMessageW(window, WM_CLOSE, 0, 0);
        return 0;
    case WM_KEYDOWN: if (wparam == VK_ESCAPE) { DestroyWindow(window); return 0; } break;
    case WM_CLOSE: DestroyWindow(window); return 0;
    case WM_DESTROY: probe->CloseRenderer(); PostQuitMessage(0); return 0;
    default: break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
}
int RunCoverageProbe(CoverageProbeMode mode) {
    Probe probe;
    probe.mode = mode;
    if (!GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &probe.primary)) return 1;
    const auto className = std::wstring(L"Wallpaper.Test.Coverage.") + CoverageProbeName(mode);
    WNDCLASSW cls{};
    cls.lpfnWndProc = WindowProc; cls.lpszClassName = className.c_str(); cls.hInstance = GetModuleHandleW(nullptr);
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    if (!RegisterClassW(&cls)) return 1;
    const HWND window = CreateWindowExW(0, cls.lpszClassName, L"WinWallpaper · 全屏模式验证", WS_OVERLAPPEDWINDOW,
        probe.primary.rcMonitor.left + 80, probe.primary.rcMonitor.top + 80, 800, 500,
        nullptr, nullptr, cls.hInstance, &probe);
    if (!window) return 1;
    ShowWindow(window, SW_SHOW); SetTimer(window, 2, 20000, nullptr);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    probe.CloseRenderer();
    return FAILED(probe.error) ? 1 : 0;
}
}
