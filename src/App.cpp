#include "App.h"
#include "SmokeTest.h"
#include <wtsapi32.h>
#include <powrprof.h>
#include <dbt.h>
#include <strsafe.h>

namespace qj {
namespace {
constexpr UINT_PTR PolicyTimer = 1, TestTimer = 2;
HICON MakeIcon() {
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    HBITMAP color = CreateCompatibleBitmap(screen, 32, 32), mask = CreateBitmap(32, 32, 1, 1, nullptr);
    const auto previous = SelectObject(dc, color);
    RECT rectangle{0, 0, 32, 32};
    HBRUSH brush = CreateSolidBrush(RGB(0, 113, 111));
    FillRect(dc, &rectangle, brush); DeleteObject(brush);
    HBRUSH light = CreateSolidBrush(RGB(237, 255, 250));
    const auto oldBrush = SelectObject(dc, light), oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    POINT mountain[] = {{4, 25}, {14, 8}, {21, 19}, {25, 13}, {30, 25}};
    Polygon(dc, mountain, ARRAYSIZE(mountain)); Ellipse(dc, 23, 5, 28, 10);
    SelectObject(dc, oldPen); SelectObject(dc, oldBrush); DeleteObject(light);
    SelectObject(dc, mask); PatBlt(dc, 0, 0, 32, 32, BLACKNESS); SelectObject(dc, previous);
    ICONINFO info{TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&info);
    DeleteObject(mask); DeleteObject(color); DeleteDC(dc); ReleaseDC(nullptr, screen);
    return icon;
}

}
App::App(Options options) : options_(std::move(options)) {
    dataDirectory_ = options_.smoke ? options_.reportDirectory / L"data" :
        options_.dataDirectory.empty() ? DefaultDataDirectory() : options_.dataDirectory;
    settings_ = options_.smoke ? Settings{} : Settings::Load(dataDirectory_);
    policy_.manual = settings_.manualPaused;
    policy_.pauseFullscreen = settings_.pauseFullscreen;
    icon_ = MakeIcon();
}
App::~App() {
    Stop(false);
    if (tray_.hWnd) Shell_NotifyIconW(NIM_DELETE, &tray_);
    if (sessionPowerNotify_) UnregisterPowerSettingNotification(sessionPowerNotify_);
    if (controller_) { WTSUnRegisterSessionNotification(controller_); DestroyWindow(controller_); }
    if (icon_) DestroyIcon(icon_);
}
void App::RegisterClasses() {
    WNDCLASSEXW cls{sizeof(cls)};
    cls.hInstance = GetModuleHandleW(nullptr); cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = icon_; cls.hIconSm = icon_; cls.lpfnWndProc = ControllerProc;
    cls.lpszClassName = options_.smoke ? L"Wallpaper.Controller.Smoke" : options_.testSession ? L"Wallpaper.Controller.UITest" : ControllerClass;
    CheckWin(RegisterClassExW(&cls), L"注册控制窗口失败");
    cls.lpfnWndProc = WallpaperProc; cls.lpszClassName = WallpaperClass;
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    CheckWin(RegisterClassExW(&cls), L"注册壁纸窗口失败");
}
int App::Run() {
    RegisterClasses();
    const auto controllerClass = options_.smoke ? L"Wallpaper.Controller.Smoke" : options_.testSession ? L"Wallpaper.Controller.UITest" : ControllerClass;
    controller_ = CreateWindowExW(WS_EX_TOOLWINDOW, controllerClass, AppName, WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    CheckWin(controller_ != nullptr, L"创建控制窗口失败");
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    if (!options_.smoke && !options_.testSession) AddTray();
    WTSRegisterSessionNotification(controller_, NOTIFY_FOR_THIS_SESSION);
    sessionPowerNotify_ = RegisterPowerSettingNotification(controller_, &GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);
    SetTimer(controller_, PolicyTimer, 1000, nullptr);
    if (options_.smoke) {
        smoke_ = std::make_unique<SmokeTest>(*this, options_.reportDirectory);
        SetTimer(controller_, TestTimer, 200, nullptr);
        try { Import({options_.video}); } catch (const Failure& error) { ShowFailure(error, false); }
    } else {
        if (!settings_.active.empty()) {
            try { Apply(settings_.active); } catch (const Failure& error) { ShowFailure(error); }
        }
        if (!options_.background && (!options_.tray || settings_.videos.empty())) ShowLibrary();
    }
    MSG message{};
    int result{};
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    if (result == -1) throw Failure(L"消息循环失败", HRESULT_FROM_WIN32(GetLastError()));
    return smoke_ ? smoke_->ExitCode() : static_cast<int>(message.wParam);
}
HWND App::Library() const {
    return options_.smoke || options_.testSession ? nullptr : FindWindowW(L"WinUIDesktopWin32WindowClass", AppName);
}
void App::ShowLibrary() {
    if (HWND window = Library()) {
        ShowWindow(window, IsIconic(window) ? SW_RESTORE : SW_SHOW); SetForegroundWindow(window); return;
    }
    const auto executable = ExePath().parent_path() / L"WinWallpaper.exe";
    if (!IsFile(executable)) throw Failure(L"未找到 WinUI 管理界面，请将新版便携包完整解压", HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    auto command = L"\"" + executable.wstring() + L"\"";
    STARTUPINFOW startup{sizeof(startup)}; PROCESS_INFORMATION process{};
    CheckWin(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
        executable.parent_path().c_str(), &startup, &process), L"打开管理界面失败");
    AllowSetForegroundWindow(process.dwProcessId);
    CloseHandle(process.hProcess); CloseHandle(process.hThread);
}
std::wstring App::Status() const {
    if (!lastError_.empty()) return lastError_;
    if (autoUnloaded_) {
        if (policy_.manual) return L"已手动暂停 · 视频资源已释放";
        if (policy_.locked) return L"已释放视频资源 · Windows 已锁定";
        if (policy_.displayOff) return L"已释放视频资源 · 显示器已关闭";
        if (policy_.suspended) return L"已释放视频资源 · 系统正在休眠";
        return L"已停止并释放资源 · 主屏被窗口覆盖";
    }
    if (!wallpaper_) return L"尚未应用视频壁纸";
    if (!player_.IsReady()) return L"正在加载视频…";
    switch (currentReason_) {
    case PauseReason::Manual: return L"已手动暂停";
    case PauseReason::Locked: return L"已暂停 · Windows 已锁定";
    case PauseReason::DisplayOff: return L"已暂停 · 显示器已关闭";
    case PauseReason::Suspended: return L"已暂停 · 系统正在休眠";
    case PauseReason::Fullscreen: return L"已自动暂停 · 主屏有全屏应用";
    case PauseReason::WindowCovered: return L"已自动暂停 · 主屏被窗口覆盖";
    default: return L"正在播放 · " + std::to_wstring(player_.Width()) + L" × " + std::to_wstring(player_.Height()) +
        (settings_.mute ? L" · 静音循环" : L" · 循环播放");
    }
}
void App::UpdateUi() { UpdateTray(); }
void App::Import(const std::vector<fs::path>& paths) {
    fs::path first;
    auto videos = settings_.videos;
    for (const auto& path : paths) {
        fs::path absolute;
        try { absolute = NormalizeVideoPath(path); } catch (const Failure&) { continue; }
        if (!IsFile(absolute)) continue;
        if (first.empty()) first = absolute;
        const auto found = std::find_if(videos.begin(), videos.end(), [&](const fs::path& video) { return SameVideoPath(video, absolute); });
        if (found == videos.end()) {
            if (videos.size() >= MaxVideos) throw Failure(L"视频列表最多保存 100 项，请先移除不需要的记录", E_BOUNDS);
            videos.push_back(absolute);
        }
    }
    if (first.empty()) throw Failure(L"请选择本地视频文件，例如 MP4（H.264 编码）", E_INVALIDARG);
    settings_.videos = std::move(videos); Save(); Apply(first);
}
void App::Apply(const fs::path& path) {
    const auto requested = NormalizeVideoPath(path);
    if (!IsFile(requested)) throw Failure(L"找不到原视频，请重新导入：" + requested.wstring(), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    Stop(false); lastError_.clear(); lastCommandError_.clear(); recoveryAttempts_ = 0;
    settings_.active = requested;
    RefreshPolicy();
    if (!autoUnloaded_) OpenWallpaper();
    Save(); UpdateUi();
}
void App::OpenWallpaper() {
    if (!IsFile(settings_.active)) throw Failure(L"找不到原视频，请重新导入：" + settings_.active.wstring(), HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
    const auto target = FindDesktop();
    wallpaper_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT,
        WallpaperClass, L"WinWallpaper · 视频背景", WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        target.bounds.left, target.bounds.top, target.bounds.right - target.bounds.left, target.bounds.bottom - target.bounds.top,
        nullptr, nullptr, GetModuleHandleW(nullptr), this);
    CheckWin(wallpaper_ != nullptr, L"创建壁纸窗口失败");
    try {
        AttachToDesktop(wallpaper_, target); ++generation_;
        player_.Open(wallpaper_, controller_, generation_, settings_.active, settings_.mute, settings_.fit);
        player_.SetPaused(currentReason_ != PauseReason::None);
    } catch (...) { Stop(false); throw; }
}
void App::Stop(bool clearActive) {
    stopping_ = true; ++generation_; player_.Close();
    if (wallpaper_ && IsWindow(wallpaper_)) DestroyWindow(wallpaper_);
    wallpaper_ = nullptr; stopping_ = false; recovering_ = false; autoUnloaded_ = false;
    if (clearActive) {
        settings_.active.clear(); lastError_.clear(); lastCommandError_.clear(); settings_.manualPaused = false; policy_.manual = false;
        Save(); UpdateUi();
    }
}
void App::Save() { settings_.Save(dataDirectory_); }
void App::RefreshPolicy() {
    policy_.pauseFullscreen = settings_.pauseFullscreen;
    const auto coverage = settings_.pauseFullscreen ? GetDesktopCoverage(GetCurrentProcessId()) : DesktopCoverage::None;
    policy_.fullscreen = coverage == DesktopCoverage::Fullscreen;
    policy_.windowCovered = coverage == DesktopCoverage::WorkArea;
    const auto reason = EvaluatePolicy(policy_);
    const bool changed = reason != currentReason_;
    currentReason_ = reason;
    if (settings_.releaseOnCover && settings_.pauseFullscreen &&
        (policy_.fullscreen || policy_.windowCovered) && !settings_.active.empty()) {
        if (!autoUnloaded_) { Stop(false); autoUnloaded_ = true; UpdateUi(); }
    } else if (autoUnloaded_) {
        if (!policy_.manual && !policy_.locked && !policy_.displayOff && !policy_.suspended) {
            autoUnloaded_ = false;
            try { OpenWallpaper(); }
            catch (const Failure& error) { Stop(false); ShowFailure(error); }
            UpdateUi();
        }
    } else player_.SetPaused(reason != PauseReason::None);
    if (changed) UpdateUi();
}
void App::ShowFailure(const Failure& error, bool notify) {
    lastError_ = error.message + L"（" + Hex(error.code) + L"）";
    if (notify && !options_.smoke && !options_.testSession) Balloon(lastError_, true);
    UpdateUi();
}
void App::HandleFailure(const Failure& error, bool command) {
    if (command) lastCommandError_ = error.message + L"（" + Hex(error.code) + L"）";
    else ShowFailure(error);
}
void App::Command(UINT id) {
    switch (id) {
    case IdPause: policy_.manual = !policy_.manual; settings_.manualPaused = policy_.manual; RefreshPolicy(); Save(); UpdateUi(); break;
    case IdStop: Stop(); break;
    case IdLibrary: ShowLibrary(); break;
    case IdExit: exiting_ = true; Stop(false); PostQuitMessage(0); break;
    default: break;
    }
}
void App::AddTray() {
    tray_ = {}; tray_.cbSize = sizeof(tray_); tray_.hWnd = controller_; tray_.uID = 1;
    tray_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP; tray_.uCallbackMessage = MsgTray; tray_.hIcon = icon_;
    StringCchCopyW(tray_.szTip, ARRAYSIZE(tray_.szTip), AppName); Shell_NotifyIconW(NIM_ADD, &tray_);
    tray_.uVersion = NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION, &tray_);
}
void App::UpdateTray() {
    if (!tray_.hWnd) return;
    const auto text = std::wstring(AppName) + L" · " + (autoUnloaded_ ? L"资源已释放" :
        wallpaper_ ? currentReason_ == PauseReason::None ? L"正在播放" : L"已暂停" : L"未运行");
    if (std::wstring(tray_.szTip) == text) return;
    StringCchCopyW(tray_.szTip, ARRAYSIZE(tray_.szTip), text.c_str()); tray_.uFlags = NIF_TIP; Shell_NotifyIconW(NIM_MODIFY, &tray_);
}
void App::Balloon(const std::wstring& message, bool error) {
    if (!tray_.hWnd) return;
    tray_.uFlags = NIF_INFO; StringCchCopyW(tray_.szInfoTitle, ARRAYSIZE(tray_.szInfoTitle), AppName);
    StringCchCopyNW(tray_.szInfo, ARRAYSIZE(tray_.szInfo), message.c_str(), ARRAYSIZE(tray_.szInfo) - 1);
    tray_.dwInfoFlags = error ? NIIF_WARNING : NIIF_INFO; Shell_NotifyIconW(NIM_MODIFY, &tray_);
}
void App::TrayMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, IdLibrary, L"打开 WinWallpaper");
    AppendMenuW(menu, MF_STRING | (wallpaper_ || autoUnloaded_ ? 0 : MF_GRAYED), IdPause, policy_.manual ? L"恢复播放" : L"暂停播放");
    AppendMenuW(menu, MF_STRING | (wallpaper_ || autoUnloaded_ ? 0 : MF_GRAYED), IdStop, L"停止壁纸");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); AppendMenuW(menu, MF_STRING, IdExit, L"退出");
    SetMenuDefaultItem(menu, IdLibrary, FALSE);
    POINT point{}; GetCursorPos(&point); SetForegroundWindow(controller_);
    const UINT command = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, controller_, nullptr));
    DestroyMenu(menu); PostMessageW(controller_, WM_NULL, 0, 0); if (command) Command(command);
}
void App::RecoverDesktop() {
    if (!recovering_ || autoUnloaded_ || settings_.active.empty() || GetTickCount64() < recoveryAt_) return;
    if (recoveryAttempts_ >= 3) { recovering_ = false; ShowFailure(Failure(L"桌面恢复失败，请重新应用壁纸", E_FAIL)); return; }
    const auto path = settings_.active; const UINT attempts = recoveryAttempts_ + 1;
    try { Apply(path); } catch (const Failure& error) {
        ShowFailure(error, false); recovering_ = true; recoveryAttempts_ = attempts; recoveryAt_ = GetTickCount64() + 3000;
    }
}
LRESULT CALLBACK App::ControllerProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
    auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) return DefWindowProcW(window, message, wparam, lparam);
    try { return self->OnController(window, message, wparam, lparam); }
    catch (const Failure& error) { self->HandleFailure(error, message == WM_COPYDATA); }
    catch (const std::exception&) { self->HandleFailure(Failure(L"操作失败，请重试", E_FAIL), message == WM_COPYDATA); }
    return 0;
}
LRESULT App::OnController(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (taskbarCreated_ && message == taskbarCreated_) {
        if (!options_.smoke && !options_.testSession) AddTray();
        if (!autoUnloaded_ && !settings_.active.empty()) { Stop(false); recovering_ = true; recoveryAttempts_ = 0; recoveryAt_ = GetTickCount64() + 1500; }
        return 0;
    }
    switch (message) {
    case MsgSnapshot: PublishStatus(); return 1;
    case WM_COPYDATA: {
        ReceiveCommand(ReadCommandPacket(reinterpret_cast<const COPYDATASTRUCT*>(lparam))); return 1;
    }
    case WM_TIMER:
        if (wparam == TestTimer && smoke_) { try { smoke_->Tick(); } catch (const Failure& error) { smoke_->Fail(error); } }
        if (wparam == PolicyTimer) { RefreshPolicy(); RecoverDesktop(); } return 0;
    case MsgMedia: {
        if (wparam != generation_) return 0;
        const auto packed = static_cast<UINT64>(lparam); const DWORD code = static_cast<DWORD>(packed);
        const HRESULT error = static_cast<HRESULT>(packed >> 32);
        if (code == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA) {
            try { player_.Ready(); lastError_.clear(); RefreshPolicy(); UpdateUi(); } catch (...) { Stop(false); throw; }
        } else if (code == MF_MEDIA_ENGINE_EVENT_ERROR || code == MF_MEDIA_ENGINE_EVENT_STREAMRENDERINGERROR) {
            Stop(); ShowFailure(Failure(L"视频无法播放，请尝试 H.264 编码的 MP4 文件", FAILED(error) ? error : E_FAIL));
        } else if (code == MF_MEDIA_ENGINE_EVENT_RESOURCELOST) {
            Stop(false); recovering_ = true; recoveryAt_ = GetTickCount64() + 1500; recoveryAttempts_ = 0;
        } else UpdateUi();
        return 0;
    }
    case MsgTray:
        if (LOWORD(lparam) == WM_CONTEXTMENU || LOWORD(lparam) == WM_RBUTTONUP) TrayMenu();
        else if (LOWORD(lparam) == NIN_SELECT || LOWORD(lparam) == NIN_KEYSELECT) ShowLibrary(); return 0;
    case MsgWallpaperLost:
        if (wparam == generation_ && !stopping_ && !exiting_ && !autoUnloaded_ && !settings_.active.empty()) { Stop(false); recovering_ = true; recoveryAt_ = GetTickCount64() + 2000; recoveryAttempts_ = 0; } return 0;
    case MsgShow: ShowLibrary(); return 0;
    case MsgPause: if (!policy_.manual) Command(IdPause); return 0;
    case MsgResume: if (policy_.manual) Command(IdPause); return 0;
    case MsgQuit: Command(IdExit); return 0;
    case WM_COMMAND: Command(LOWORD(wparam)); return 0;
    case WM_WTSSESSION_CHANGE:
        if (wparam == WTS_SESSION_LOCK) policy_.locked = true;
        if (wparam == WTS_SESSION_UNLOCK) policy_.locked = false;
        RefreshPolicy(); return 0;
    case WM_POWERBROADCAST:
        if (wparam == PBT_POWERSETTINGCHANGE) {
            const auto* setting = reinterpret_cast<POWERBROADCAST_SETTING*>(lparam);
            if (setting && setting->DataLength >= sizeof(DWORD) && setting->PowerSetting == GUID_SESSION_DISPLAY_STATUS) {
                DWORD state{}; memcpy(&state, setting->Data, sizeof(state)); policy_.displayOff = state == 0;
            }
        } else if (wparam == PBT_APMSUSPEND) policy_.suspended = true;
        else if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND) policy_.suspended = false;
        RefreshPolicy(); return TRUE;
    case WM_DISPLAYCHANGE: if (wallpaper_) { AttachToDesktop(wallpaper_, FindDesktop()); player_.Resize(); } return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if (wparam) Command(IdExit); return 0;
    default: return DefWindowProcW(window, message, wparam, lparam);
    }
}
LRESULT CALLBACK App::WallpaperProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
    auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_DESTROY && self && !self->stopping_ && !self->exiting_) PostMessageW(self->controller_, MsgWallpaperLost, self->generation_, 0);
    return DefWindowProcW(window, message, wparam, lparam);
}
}
