#include "Desktop.h"
#include <dwmapi.h>
#include <shellapi.h>

namespace qj {
namespace {
struct ShellWindows { HWND icons{}, worker{}; };
BOOL CALLBACK FindShellWindows(HWND window, LPARAM data) {
    auto& result = *reinterpret_cast<ShellWindows*>(data);
    if (HWND view = FindWindowExW(window, nullptr, L"SHELLDLL_DefView", nullptr)) {
        result.icons = view;
        result.worker = FindWindowExW(nullptr, window, L"WorkerW", nullptr);
    }
    return TRUE;
}
bool CoversRectangle(const RECT& frame, const RECT& area) {
    return frame.left <= area.left + 2 && frame.top <= area.top + 2 &&
        frame.right >= area.right - 2 && frame.bottom >= area.bottom - 2;
}
bool IsCoverageCandidate(HWND window, DWORD ownProcess) {
    if (!window || !IsWindowVisible(window) || IsIconic(window)) return false;
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    if (pid == ownProcess) return false;
    const auto extendedStyle = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (extendedStyle & WS_EX_TRANSPARENT) return false;
    if (extendedStyle & WS_EX_LAYERED) {
        COLORREF color{}; BYTE alpha{255}; DWORD flags{};
        if (GetLayeredWindowAttributes(window, &color, &alpha, &flags) &&
            ((flags & LWA_COLORKEY) || ((flags & LWA_ALPHA) && alpha < 255))) return false;
    }
    const auto name = WindowClass(window);
    if (name == L"Progman" || name == L"WorkerW" || name == L"Shell_TrayWnd" || name == L"Shell_SecondaryTrayWnd")
        return false;
    BOOL cloaked{};
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return false;
    return true;
}
DesktopCoverage WindowCoverage(HWND window, DWORD ownProcess, const MONITORINFO& primary) {
    if (!IsCoverageCandidate(window, ownProcess)) return DesktopCoverage::None;
    RECT frame{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) &&
        !GetWindowRect(window, &frame)) return DesktopCoverage::None;
    if (CoversRectangle(frame, primary.rcMonitor)) return DesktopCoverage::Fullscreen;
    if (CoversRectangle(frame, primary.rcWork)) return DesktopCoverage::WorkArea;
    return DesktopCoverage::None;
}
}
DesktopTarget FindDesktop() {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (!progman) throw Failure(L"找不到 Windows 桌面，请等待资源管理器启动后重试", DesktopNotReady);
    ShellWindows shell;
    EnumWindows(FindShellWindows, reinterpret_cast<LPARAM>(&shell));
    const auto raised = [&]() {
        return GetParent(shell.icons) == progman &&
            (GetWindowLongPtrW(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) != 0;
    };
    if (!shell.icons || (!raised() && !shell.worker) ||
        (raised() && !FindWindowExW(progman, nullptr, L"WorkerW", nullptr))) {
        DWORD_PTR ignored{};
        SendMessageTimeoutW(progman, 0x052C, 0xD, 0, SMTO_ABORTIFHUNG, 1000, &ignored);
        SendMessageTimeoutW(progman, 0x052C, 0xD, 1, SMTO_ABORTIFHUNG, 1000, &ignored);
        shell = {};
        EnumWindows(FindShellWindows, reinterpret_cast<LPARAM>(&shell));
        if (!raised() && !shell.worker) {
            SendMessageTimeoutW(progman, 0x052C, 0, 0, SMTO_ABORTIFHUNG, 1000, &ignored);
            shell = {};
            EnumWindows(FindShellWindows, reinterpret_cast<LPARAM>(&shell));
        }
    }
    if (!shell.icons) throw Failure(L"桌面图标层尚未准备好，请稍后重试", DesktopNotReady);
    DesktopTarget target;
    target.icons = shell.icons;
    const auto style = static_cast<DWORD>(GetWindowLongPtrW(progman, GWL_EXSTYLE));
    // Windows 11's newer desktop hosts the layered DefView directly inside Progman.
    target.modern = GetParent(shell.icons) == progman && (style & WS_EX_NOREDIRECTIONBITMAP) != 0;
    if (target.modern) target.parent = progman;
    else target.parent = shell.worker;
    if (!target.parent) throw Failure(L"未找到可用的桌面背景层", DesktopNotReady);
    MONITORINFO monitor{sizeof(monitor)};
    CheckWin(GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor), L"读取主显示器失败");
    target.bounds = monitor.rcMonitor;
    return target;
}
void AttachToDesktop(HWND window, const DesktopTarget& target, HWND behind) {
    SetLastError(ERROR_SUCCESS);
    if (!SetParent(window, target.parent) && GetLastError() != ERROR_SUCCESS)
        throw Failure(L"嵌入桌面失败", HRESULT_FROM_WIN32(GetLastError()));
    SetWindowLongPtrW(window, GWL_STYLE, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN);
    RECT bounds = target.bounds;
    MapWindowPoints(nullptr, target.parent, reinterpret_cast<POINT*>(&bounds), 2);
    const HWND above = behind && GetParent(behind) == target.parent ? behind : target.modern ? target.icons : HWND_BOTTOM;
    CheckWin(SetWindowPos(window, above, bounds.left, bounds.top,
        bounds.right - bounds.left, bounds.bottom - bounds.top,
        SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED), L"调整壁纸位置失败");
    RedrawWindow(target.icons, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}
bool IsFullscreenOnPrimary(DWORD ownProcess) {
    return CoversPrimaryMonitor(GetForegroundWindow(), ownProcess);
}
bool CoversPrimaryMonitor(HWND foreground, DWORD ownProcess) {
    return GetWindowCoverage(foreground, ownProcess) == DesktopCoverage::Fullscreen;
}
DesktopCoverage GetWindowCoverage(HWND window, DWORD ownProcess) {
    MONITORINFO primary{sizeof(primary)};
    if (!GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &primary)) return DesktopCoverage::None;
    return WindowCoverage(window, ownProcess, primary);
}
DesktopCoverage GetDesktopCoverage(DWORD ownProcess) {
    struct Search {
        DWORD ownProcess;
        MONITORINFO primary{sizeof(MONITORINFO)};
        DesktopCoverage coverage{DesktopCoverage::None};
    } search{ownProcess};
    if (!GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &search.primary))
        return DesktopCoverage::None;
    const HWND foreground = GetForegroundWindow();
    search.coverage = WindowCoverage(foreground, ownProcess, search.primary);
    if (search.coverage != DesktopCoverage::None) return search.coverage;
    // Exclusive Direct3D can own the output while DWM still reports a windowed frame.
    const auto primaryMonitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (IsCoverageCandidate(foreground, ownProcess) &&
        MonitorFromWindow(foreground, MONITOR_DEFAULTTONULL) == primaryMonitor) {
        QUERY_USER_NOTIFICATION_STATE notification{};
        if (SUCCEEDED(SHQueryUserNotificationState(&notification)) && notification == QUNS_RUNNING_D3D_FULL_SCREEN)
            return DesktopCoverage::Fullscreen;
    }
    EnumWindows([](HWND window, LPARAM pointer) -> BOOL {
        auto& state = *reinterpret_cast<Search*>(pointer);
        state.coverage = WindowCoverage(window, state.ownProcess, state.primary);
        return state.coverage == DesktopCoverage::None;
    }, reinterpret_cast<LPARAM>(&search));
    return search.coverage;
}
}
