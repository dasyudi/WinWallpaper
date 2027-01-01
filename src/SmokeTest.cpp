#include "SmokeTest.h"
#include "App.h"
#include <psapi.h>
#include <wincodec.h>
#include <wtsapi32.h>
#include <cmath>
#include <shldisp.h>
#include <commctrl.h>
#include <functional>
#include <thread>
#include <dxgi1_4.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>

namespace qj {
namespace {
void ToggleDesktop() {
    ComPtr<IShellDispatch4> shell;
    Check(CoCreateInstance(CLSID_Shell, nullptr, CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&shell)), L"打开桌面失败");
    Check(shell->ToggleDesktop(), L"显示桌面失败");
}
void DisplayNotification(HWND controller, DWORD state) {
    struct Notification { GUID guid; DWORD length; DWORD value; } notification{
        GUID_SESSION_DISPLAY_STATUS, sizeof(DWORD), state};
    SendMessageW(controller, WM_POWERBROADCAST, PBT_POWERSETTINGCHANGE, reinterpret_cast<LPARAM>(&notification));
}
ULONGLONG ProcessCpu() {
    FILETIME creation{}, exit{}, kernel{}, user{};
    CheckWin(GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user), L"读取进程时间失败");
    ULARGE_INTEGER k{}, u{};
    k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime; u.HighPart = user.dwHighDateTime;
    return k.QuadPart + u.QuadPart;
}
void Capture(HWND window, const fs::path& path, bool actualScreen = false) {
    RECT rectangle{};
    if (window) GetWindowRect(window, &rectangle);
    else {
        rectangle.right = GetSystemMetrics(SM_CXSCREEN);
        rectangle.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    const int width = rectangle.right - rectangle.left, height = rectangle.bottom - rectangle.top;
    HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, width, height);
    HGDIOBJ old = SelectObject(memory, bitmap);
    if (window && actualScreen) BitBlt(memory, 0, 0, width, height, screen, rectangle.left, rectangle.top, SRCCOPY | CAPTUREBLT);
    else if (window) PrintWindow(window, memory, PW_RENDERFULLCONTENT);
    else BitBlt(memory, 0, 0, width, height, screen, 0, 0, SRCCOPY | CAPTUREBLT);
    SelectObject(memory, old);
    DeleteDC(memory); ReleaseDC(nullptr, screen);
    try {
        ComPtr<IWICImagingFactory> factory;
        Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), L"创建截图编码器失败");
        ComPtr<IWICBitmap> image;
        Check(factory->CreateBitmapFromHBITMAP(bitmap, nullptr, WICBitmapIgnoreAlpha, &image), L"读取截图失败");
        ComPtr<IWICStream> stream;
        Check(factory->CreateStream(&stream), L"创建截图文件失败");
        Check(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), L"打开截图文件失败");
        ComPtr<IWICBitmapEncoder> encoder;
        Check(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), L"创建 PNG 编码器失败");
        Check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), L"初始化 PNG 失败");
        ComPtr<IWICBitmapFrameEncode> frame;
        Check(encoder->CreateNewFrame(&frame, nullptr), L"创建截图帧失败");
        Check(frame->Initialize(nullptr), L"初始化截图帧失败");
        Check(frame->WriteSource(image.Get(), nullptr), L"写入截图失败");
        Check(frame->Commit(), L"保存截图帧失败");
        Check(encoder->Commit(), L"保存截图失败");
    } catch (...) { DeleteObject(bitmap); throw; }
    DeleteObject(bitmap);
}
std::string Utf8(const std::wstring& value) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), result.data(), length, nullptr, nullptr);
    return result;
}
LRESULT CALLBACK ProbeProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_TIMER || message == WM_CLOSE) { DestroyWindow(window); return 0; }
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(window, message, wparam, lparam);
}
}
namespace {
int RunWindowProbe(bool maximized) {
    WNDCLASSW cls{};
    cls.lpfnWndProc = ProbeProc;
    cls.lpszClassName = maximized ? L"Wallpaper.Test.Maximized" : L"Wallpaper.Test.Fullscreen";
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    if (!RegisterClassW(&cls)) return 1;
    MONITORINFO primary{sizeof(primary)};
    if (!GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &primary)) return 1;
    HWND window = CreateWindowExW(0, cls.lpszClassName,
        maximized ? L"WinWallpaper · 最大化暂停测试" : L"WinWallpaper · 全屏暂停测试",
        maximized ? WS_OVERLAPPEDWINDOW : WS_POPUP,
        primary.rcMonitor.left + (maximized ? 80 : 0), primary.rcMonitor.top + (maximized ? 80 : 0),
        maximized ? 800 : primary.rcMonitor.right - primary.rcMonitor.left,
        maximized ? 500 : primary.rcMonitor.bottom - primary.rcMonitor.top,
        nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) return 1;
    ShowWindow(window, maximized ? SW_SHOWMAXIMIZED : SW_SHOW);
    SetForegroundWindow(window); SetTimer(window, 1, 30000, nullptr);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    return 0;
}
}
int RunFullscreenProbe() { return RunWindowProbe(false); }
int RunMaximizedProbe() { return RunWindowProbe(true); }
int CaptureWindowForTest(DWORD process, const fs::path& path) {
    struct Search { DWORD process; HWND window; LONGLONG area{}; } search{process, nullptr};
    EnumWindows([](HWND window, LPARAM pointer) -> BOOL {
        auto& result = *reinterpret_cast<Search*>(pointer);
        DWORD pid{}; GetWindowThreadProcessId(window, &pid);
        if (pid == result.process && IsWindowVisible(window) && GetWindowTextLengthW(window) > 0) {
            RECT bounds{};
            if (GetWindowRect(window, &bounds)) {
                const auto area = static_cast<LONGLONG>(bounds.right - bounds.left) * (bounds.bottom - bounds.top);
                if (area > result.area) { result.window = window; result.area = area; }
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    if (!search.window) return 1;
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED);
    INPUT wake{}; wake.type = INPUT_MOUSE; wake.mi.dwFlags = MOUSEEVENTF_MOVE; SendInput(1, &wake, sizeof(wake));
    if (IsIconic(search.window)) ShowWindow(search.window, SW_RESTORE);
    DWORD foregroundProcess{};
    GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
    if (foregroundProcess != process) {
        RECT rectangle{}; GetWindowRect(search.window, &rectangle);
        POINT cursor{}; GetCursorPos(&cursor);
        SetWindowPos(search.window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetCursorPos(rectangle.left + 150, rectangle.top + 20);
        INPUT click[2]{}; click[0].type = click[1].type = INPUT_MOUSE;
        click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN; click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(2, click, sizeof(INPUT));
        SetWindowPos(search.window, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetCursorPos(cursor.x, cursor.y);
    }
    Sleep(500);
    fs::create_directories(path.parent_path()); Capture(search.window, path, true);
    SetThreadExecutionState(ES_CONTINUOUS); return 0;
}
SmokeTest::SmokeTest(App& app, fs::path directory) : app_(app), directory_(std::move(directory)) {
    fs::create_directories(directory_);
    report_.open(directory_ / L"smoke-test.txt", std::ios::trunc);
    report_ << "WinWallpaper " << Utf8(Version) << " native integration test\n";
    originalForeground_ = GetForegroundWindow();
    GetCursorPos(&originalCursor_);
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    INPUT wake{}; wake.type = INPUT_MOUSE; wake.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &wake, sizeof(wake));
    started_ = stageTime_ = GetTickCount64();
    app_.settings_.pauseFullscreen = false;
    app_.policy_.pauseFullscreen = false;
    Expect(EvaluatePolicy({}) == PauseReason::None, "idle policy allows playback");
    PolicyState policy;
    policy.manual = true; policy.locked = true; policy.fullscreen = true;
    Expect(EvaluatePolicy(policy) == PauseReason::Manual, "manual pause survives system conditions");
    policy.manual = false;
    Expect(EvaluatePolicy(policy) == PauseReason::Locked, "lock pauses regardless of fullscreen preference");
    policy.locked = false; policy.pauseFullscreen = false;
    Expect(EvaluatePolicy(policy) == PauseReason::None, "fullscreen pause can be disabled");
    policy.fullscreen = false; policy.windowCovered = true; policy.pauseFullscreen = true;
    Expect(EvaluatePolicy(policy) == PauseReason::WindowCovered, "maximized window coverage pauses playback");
    policy.manual = true;
    Expect(EvaluatePolicy(policy) == PauseReason::Manual, "manual pause takes priority over window coverage");
    policy.manual = false; policy.pauseFullscreen = false;
    Expect(EvaluatePolicy(policy) == PauseReason::None, "window coverage pause shares the automatic pause preference");
    const auto wide = FillCrop(1920, 1080, 1024, 768);
    Expect(wide.left > 0 && wide.right < 1 && wide.top == 0, "fill crops horizontal excess");
    const auto tall = FillCrop(1080, 1920, 1920, 1080);
    Expect(tall.top > 0 && tall.bottom < 1 && tall.left == 0, "fill crops vertical excess");
    const auto roundtrip = directory_ / L"roundtrip";
    Settings original;
    original.videos = {directory_ / L"中文 视频 #1 %25.mp4"};
    original.active = original.videos[0]; original.mute = false; original.pauseFullscreen = false;
    original.fit = FitMode::Fit; original.manualPaused = true; original.releaseOnCover = true;
    original.Save(roundtrip);
    const auto restored = Settings::Load(roundtrip);
    Expect(restored.videos == original.videos && restored.active == original.active && !restored.mute &&
        !restored.pauseFullscreen && restored.fit == FitMode::Fit && restored.manualPaused && restored.releaseOnCover,
        "settings persist Unicode paths and playback preferences");
    CheckWin(WritePrivateProfileStringW(L"General", L"ReleaseOnCover", nullptr, (roundtrip / L"settings.ini").c_str()), L"准备旧版设置测试失败");
    Expect(!Settings::Load(roundtrip).releaseOnCover, "existing settings keep pause behavior until resource release is selected");
    auto upper = original.active.wstring();
    std::transform(upper.begin(), upper.end(), upper.begin(), towupper);
    original.videos.push_back(upper);
    original.videos.push_back(original.active.parent_path() / L"." / original.active.filename());
    original.active = upper;
    original.Save(roundtrip);
    const auto normalized = Settings::Load(roundtrip);
    Expect(normalized.videos.size() == 1 && normalized.active == normalized.videos.front(),
        "persisted duplicate, case and dot-segment paths resolve to one library item");
    original.videos.push_back(fs::path(L"C:\\bad\n[General]\nMute=0.mp4"));
    bool invalidPathRejected{};
    try { original.Save(roundtrip); } catch (const Failure&) { invalidPathRejected = true; }
    Expect(invalidPathRejected && Settings::Load(roundtrip).videos == normalized.videos,
        "invalid paths cannot inject INI fields or replace valid saved settings");
    TestStartupRegistration();
    const auto commandResult = [&](std::wstring text, DWORD bytes = 0) {
        COPYDATASTRUCT packet{CopyDataTag, bytes ? bytes : static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)), text.data()};
        return SendMessageW(app_.controller_, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&packet));
    };
    const auto generation = app_.generation_;
    Expect(commandResult(L"stop\nextra") == 0 && app_.generation_ == generation,
        "unexpected stop arguments are rejected without changing playback");
    auto embeddedNull = std::wstring(L"stop"); embeddedNull.push_back(L'\0'); embeddedNull += L"hidden";
    Expect(commandResult(embeddedNull) == 0 && app_.generation_ == generation,
        "embedded NUL command data is rejected before dispatch");
    Expect(commandResult(L"stop", 3) == 0 && commandResult(L"stop", 8) == 0 &&
        commandResult(L"stop", MaxCommandBytes + 2) == 0 && app_.generation_ == generation,
        "odd, unterminated and oversized IPC packets are rejected");
    Expect(commandResult(L"mute\n2") == 0 && app_.settings_.mute &&
        commandResult(L"coverage\n3") == 0 && !app_.settings_.pauseFullscreen,
        "out-of-range preferences do not alter playback settings");
    std::wstring tooMany = L"import";
    for (size_t i = 0; i <= MaxVideos; ++i) tooMany += L"\nC:\\video.mp4";
    Expect(commandResult(tooMany) == 0 && app_.settings_.videos.empty(),
        "oversized import batches are rejected before filesystem operations");
    Expect(commandResult(L"mute\n1") == 1 && app_.lastCommandError_.empty(),
        "a valid command succeeds and clears the previous command error");
}
namespace {
void CheckStartupRegistration(const std::function<void(bool, const char*)>& Expect) {
    // Exercise real registry reads/writes under a unique non-startup key.
    struct TestRegistry {
        std::wstring path;
        HKEY key{};
        ~TestRegistry() {
            if (key) RegCloseKey(key);
            RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
        }
    } registry{L"Software\\DynamicWallpaper.Tests\\Startup-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64())};
    Check(HRESULT_FROM_WIN32(RegCreateKeyExW(HKEY_CURRENT_USER, registry.path.c_str(), 0, nullptr, 0,
        KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &registry.key, nullptr)), L"创建启动项测试目录失败");
    const auto write = [&](const std::wstring& command) {
        Check(HRESULT_FROM_WIN32(RegSetValueExW(registry.key, L"DynamicWallpaper", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(command.c_str()), static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)))),
            L"写入启动项测试值失败");
    };
    const auto state = [&]() { return ReadStartupState(registry.path.c_str()); };
    Expect(state() == StartupState::Disabled, "missing startup registration is disabled");
    const std::wstring old = L"\"C:\\旧版本 软件\\WinWallpaper-0.1.1\\WinWallpaper.Core.exe\" --tray";
    write(old);
    Expect(state() == StartupState::NeedsUpdate, "startup pointing to another directory remains registered and needs update");
    std::wstring unchanged(32768, L'\0');
    DWORD bytes = static_cast<DWORD>(unchanged.size() * sizeof(wchar_t));
    Check(HRESULT_FROM_WIN32(RegGetValueW(registry.key, nullptr, L"DynamicWallpaper", RRF_RT_REG_SZ,
        nullptr, unchanged.data(), &bytes)), L"读取启动项测试值失败");
    unchanged.resize(wcslen(unchanged.c_str()));
    Expect(unchanged == old, "reading an outdated startup registration does not rewrite it");
    SetStartupEnabled(true, registry.path.c_str());
    Expect(state() == StartupState::Current, "explicit update replaces the old startup target with the current executable");
    auto uppercase = ExePath().wstring();
    std::transform(uppercase.begin(), uppercase.end(), uppercase.begin(), towupper);
    write(L"\"" + uppercase + L"\" --tray");
    Expect(state() == StartupState::Current, "startup executable matching follows Windows case-insensitive paths");
    write(L"\"" + (ExePath().parent_path() / L"." / ExePath().filename()).wstring() + L"\" --tray");
    Expect(state() == StartupState::Current, "startup executable matching normalizes dot segments");
    write(L"\"" + ExePath().wstring() + L"\" --quit");
    Expect(state() == StartupState::NeedsUpdate, "startup with an incorrect action requires update");
    write(L"\"" + ExePath().wstring() + L"\" --tray extra");
    Expect(state() == StartupState::NeedsUpdate, "startup with extra arguments requires update");
    write(L"");
    Expect(state() == StartupState::NeedsUpdate, "empty registered startup command can be repaired or removed");
    const DWORD malformed = 1;
    Check(HRESULT_FROM_WIN32(RegSetValueExW(registry.key, L"DynamicWallpaper", 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&malformed), sizeof(malformed))), L"写入异常启动项测试值失败");
    Expect(state() == StartupState::NeedsUpdate, "unsupported startup value type is visible as needing repair");
    SetStartupEnabled(false, registry.path.c_str());
    SetStartupEnabled(false, registry.path.c_str());
    Expect(state() == StartupState::Disabled, "disabling also removes an outdated or malformed startup entry");
}
}
void SmokeTest::TestStartupRegistration() {
    CheckStartupRegistration([this](bool condition, const char* name) { Expect(condition, name); });
}
int RunStartupTest(const fs::path& directory) {
    std::ofstream report;
    bool failed{};
    try {
        fs::create_directories(directory);
        report.open(directory / L"startup-test.txt", std::ios::trunc);
        if (!report) return 1;
        report << "WinWallpaper " << Utf8(Version) << " background startup test\n";
        CheckStartupRegistration([&](bool condition, const char* name) {
            report << (condition ? "PASS " : "FAIL ") << name << '\n';
            if (!condition) failed = true;
        });
    } catch (const Failure& error) {
        report << "FAIL " << Utf8(error.message + L" " + Hex(error.code)) << '\n';
        failed = true;
    } catch (const std::exception&) {
        report << "FAIL startup verification could not complete\n";
        failed = true;
    }
    report << (failed ? "RESULT FAIL\n" : "RESULT PASS\n");
    report.flush();
    return failed || !report ? 1 : 0;
}
int RunPausedSwitchTest(const fs::path& video, const fs::path& directory) {
    fs::create_directories(directory);
    std::ofstream report(directory / L"paused-switch-test.txt", std::ios::trunc);
    if (!report) return 1;
    try {
        struct MediaSession {
            bool com{}, media{};
            ~MediaSession() { if (media) MFShutdown(); if (com) CoUninitialize(); }
        } session;
        Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), L"初始化暂停测试失败");
        session.com = true;
        Check(MFStartup(MF_VERSION), L"启动暂停测试媒体引擎失败");
        session.media = true;
        struct HiddenWindow {
            HWND handle = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"",
                WS_POPUP, 0, 0, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            ~HiddenWindow() { if (handle) DestroyWindow(handle); }
        } window;
        CheckWin(window.handle != nullptr, L"创建后台测试画面失败");
        const auto data = fs::absolute(directory / (L"paused-switch-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(GetTickCount64())));
        App app(Options{.testSession = true, .dataDirectory = data});
        const auto candidate = fs::absolute(video);
        app.settings_.videos = {candidate};
        app.settings_.pauseFullscreen = false;
        bool firstFrameStepped{}, resumeDuringFrameStep{}, deferredSurfaceOnReady{};
        const auto selectPausedVideo = [&] {
            firstFrameStepped = false;
            deferredSurfaceOnReady = false;
            app.settings_.manualPaused = app.policy_.manual = true;
            app.currentReason_ = PauseReason::Manual;
            app.pendingVideo_ = candidate;
            app.player_->Open(window.handle, window.handle, app.generation_, candidate, true, FitMode::Fill);
            app.player_->SetPaused(true);
            app.playbackReadyBy_ = GetTickCount64() + 5000;
        };
        const auto waitFor = [&](const std::function<bool()>& done, ULONGLONG deadline) {
            while (!done() && app.LastError().empty() && GetTickCount64() < deadline) {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    if (message.hwnd == window.handle && message.message == MsgMedia) {
                        const auto event = static_cast<DWORD>(message.lParam);
                        if (event == MF_MEDIA_ENGINE_EVENT_FRAMESTEPCOMPLETED) firstFrameStepped = true;
                        app.OnController(window.handle, message.message, message.wParam, message.lParam);
                        if (event == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA) {
                            if (app.player_->IsReady() && !app.player_->HasSurfacePresented())
                                deferredSurfaceOnReady = true;
                            if (resumeDuringFrameStep) {
                                resumeDuringFrameStep = false;
                                app.ReceiveCommand(L"resume");
                            }
                        }
                    } else {
                        TranslateMessage(&message);
                        DispatchMessageW(&message);
                    }
                }
            }
            return done();
        };
        const auto committed = [&] { return SameVideoPath(app.settings_.active, candidate) && app.pendingVideo_.empty(); };
        selectPausedVideo();
        const bool switched = waitFor(committed, app.playbackReadyBy_);
        const auto saved = Settings::Load(data);
        if (!switched || !firstFrameStepped || !deferredSurfaceOnReady || !app.player_->HasSurfacePresented() ||
            !app.LastError().empty() || !app.player_->IsReady() ||
            !app.player_->IsPaused() || !saved.manualPaused || !SameVideoPath(saved.active, candidate))
            throw Failure(L"暂停时没有完成新壁纸的首帧显示和保存", E_FAIL);
        report << "PASS selecting a video while paused defers surface commit until the first frame step completes\n";
        const auto pausedAt = app.player_->Time();
        waitFor([] { return false; }, GetTickCount64() + 500);
        if (pausedAt <= 0 || !app.player_->IsPaused() || std::abs(app.player_->Time() - pausedAt) > 0.05 ||
            IsWindowVisible(window.handle))
            throw Failure(L"切换后的视频未保持静止，或测试窗口被显示", E_FAIL);
        app.ReceiveCommand(L"resume");
        if (!waitFor([&] { return !app.player_->IsPaused() && app.player_->Time() > pausedAt + 0.1; }, GetTickCount64() + 5000))
            throw Failure(L"恢复时未播放新壁纸", E_FAIL);
        report << "PASS the selected video holds its position and resumes without showing a window\n";
        app.Stop();
        selectPausedVideo();
        resumeDuringFrameStep = true;
        if (!waitFor([&] { return committed() && !app.player_->IsPaused() && app.player_->Time() > 0.1; },
                app.playbackReadyBy_) || !firstFrameStepped || app.policy_.manual)
            throw Failure(L"首帧加载期间恢复播放未生效", E_FAIL);
        report << "PASS resuming during the first frame step starts the new video after the step completes\n";

        app.Stop();
        app.RegisterClasses();
        app.controller_ = CreateWindowExW(WS_EX_TOOLWINDOW, L"Wallpaper.Controller.UITest", L"", WS_POPUP,
            0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), &app);
        CheckWin(app.controller_ != nullptr, L"创建后台切换测试控制窗口失败");
        const DesktopTarget desktop{window.handle, window.handle, RECT{0, 0, 320, 180}, false};
        const auto first = data / L"first.mp4";
        const auto invalid = data / L"invalid.mp4";
        fs::copy_file(candidate, first);
        std::ofstream(invalid) << "Invalid video";
        app.settings_.videos = {first, candidate, invalid};
        app.settings_.SetPreferences(candidate, {false, 100, FitMode::Fit});
        if (!app.ApplyWallpaper(first, &desktop) ||
            !waitFor([&] { return SameVideoPath(app.settings_.active, first); }, GetTickCount64() + 5000))
            throw Failure(L"切换测试未能开始播放原壁纸", E_FAIL);
        const auto oldWindow = app.wallpaper_;
        const auto oldGeneration = app.generation_;
        app.ApplyWallpaper(invalid, &desktop);
        waitFor([&] { return !app.LastError().empty(); }, GetTickCount64() + 5000);
        if (app.LastError().empty() || app.wallpaper_ != oldWindow || app.generation_ != oldGeneration ||
            !app.pendingVideo_.empty() || !SameVideoPath(Settings::Load(data).active, first))
            throw Failure(L"加载损坏壁纸时没有保留原窗口和原选择", E_FAIL);
        report << "PASS a damaged video leaves the original wallpaper window and saved selection intact\n";

        const auto startSwitch = [&] {
            if (!app.ApplyWallpaper(candidate, &desktop) || !IsWindow(oldWindow) || app.retained_.window != oldWindow ||
                app.wallpaper_ == oldWindow || GetWindow(oldWindow, GW_HWNDNEXT) != app.wallpaper_ ||
                !app.player_->IsMuted() || !SameVideoPath(Settings::Load(data).active, first))
                throw Failure(L"新画面准备期间没有把原画面保留在它前面", E_FAIL);
        };
        startSwitch();
        const auto canceledWindow = app.wallpaper_;
        if (!app.ApplyWallpaper(first, &desktop) || IsWindow(canceledWindow) || app.wallpaper_ != oldWindow ||
            app.HasRetainedWallpaper() || !app.pendingVideo_.empty())
            throw Failure(L"取消切换时没有恢复原画面和释放候选窗口", E_FAIL);
        report << "PASS switching back to the original cancels the candidate without recreating the original\n";

        app.ReceiveCommand(L"pause");
        startSwitch();
        if (!waitFor(committed, GetTickCount64() + 5000) || IsWindow(oldWindow) || app.HasRetainedWallpaper() ||
            !app.player_->HasVideoFrame() || app.player_->IsMuted() || !app.player_->IsPaused() ||
            IsWindowVisible(window.handle))
            throw Failure(L"新壁纸出帧后未正确替换原画面及恢复声音设置", E_FAIL);
        report << "PASS a paused switch keeps the original in front until the new frame is ready and preserves pause\n";

        app.ReceiveCommand(L"resume");
        if (!waitFor([&] { return !app.player_->IsPaused() && app.player_->Time() > 0.1; }, GetTickCount64() + 5000))
            throw Failure(L"切换测试恢复播放失败", E_FAIL);
        if (!app.ApplyWallpaper(first, &desktop) ||
            !waitFor([&] { return SameVideoPath(app.settings_.active, first) && app.pendingVideo_.empty() &&
                !app.HasRetainedWallpaper() && !app.player_->IsPaused(); }, GetTickCount64() + 5000))
            throw Failure(L"播放中从有声视频切换到静音视频未完成提交", E_FAIL);
        if (!app.ApplyWallpaper(candidate, &desktop) ||
            !waitFor([&] { return committed() && !app.HasRetainedWallpaper() && !app.player_->IsPaused(); }, GetTickCount64() + 5000))
            throw Failure(L"播放中从静音视频切换到有声视频未完成提交", E_FAIL);
        report << "PASS live switches between muted and audio-enabled videos commit cleanly without stalling\nRESULT PASS\n";
        return 0;
    } catch (const Failure& error) {
        report << "FAIL " << Utf8(error.message) << ' ' << Utf8(Hex(error.code)) << "\nRESULT FAIL\n";
    } catch (const std::exception& error) {
        report << "FAIL " << error.what() << "\nRESULT FAIL\n";
    }
    return 1;
}
int RunDesktopSwitchTest(const fs::path& first, const fs::path& second, const fs::path& directory) {
    fs::create_directories(directory);
    std::ofstream report(directory / L"desktop-switch-test.txt", std::ios::trunc);
    if (!report) return 1;
    try {
        struct Session {
            bool com{}, media{}, desktopToggled{};
            ~Session() {
                if (desktopToggled) { try { ToggleDesktop(); } catch (...) {} }
                if (media) MFShutdown();
                if (com) CoUninitialize();
            }
        } session;
        Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), L"初始化桌面切换测试失败");
        session.com = true;
        Check(MFStartup(MF_VERSION), L"启动桌面切换测试媒体引擎失败");
        session.media = true;
        const auto foreground = GetForegroundWindow();
        wchar_t foregroundClass[64]{};
        GetClassNameW(foreground, foregroundClass, ARRAYSIZE(foregroundClass));
        if (wcscmp(foregroundClass, L"Progman") != 0 && wcscmp(foregroundClass, L"WorkerW") != 0) {
            ToggleDesktop();
            session.desktopToggled = true;
        }

        const auto data = fs::absolute(directory / (L"desktop-switch-" + std::to_wstring(GetTickCount64())));
        App app(Options{.testSession = true, .dataDirectory = data});
        const auto red = fs::absolute(first), blue = fs::absolute(second);
        app.settings_.videos = {red, blue};
        app.settings_.pauseFullscreen = false;
        app.RegisterClasses();
        app.controller_ = CreateWindowExW(WS_EX_TOOLWINDOW, L"Wallpaper.Controller.UITest", L"", WS_POPUP,
            0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), &app);
        CheckWin(app.controller_ != nullptr, L"创建桌面切换测试控制窗口失败");
        MONITORINFO primary{sizeof(primary)};
        CheckWin(GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &primary),
            L"无法获取主屏范围");
        const auto centerX = (primary.rcWork.left + primary.rcWork.right) / 2;
        const auto centerY = (primary.rcWork.top + primary.rcWork.bottom) / 2;
        const auto sample = [&] {
            const HDC screen = GetDC(nullptr);
            if (!screen) return 0;
            const COLORREF color = GetPixel(screen, centerX, centerY);
            ReleaseDC(nullptr, screen);
            if (color == CLR_INVALID) return 0;
            if (GetRValue(color) > 140 && GetGValue(color) < 100 && GetBValue(color) < 100) return 1;
            if (GetBValue(color) > 140 && GetGValue(color) < 100 && GetRValue(color) < 100) return 2;
            return 0;
        };
        const auto wait = [&](const std::function<bool()>& done, DWORD timeout) {
            const auto deadline = GetTickCount64() + timeout;
            do {
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
                if (done()) return true;
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 8, QS_ALLINPUT);
            } while (GetTickCount64() < deadline);
            return false;
        };
        const auto committed = [&](const fs::path& path) {
            return SameVideoPath(app.settings_.active, path) && app.pendingVideo_.empty() &&
                app.player_->HasVideoFrame() && !app.HasRetainedWallpaper();
        };
        const auto require = [&](bool passed, const wchar_t* failure) {
            if (!passed) throw Failure(failure + (app.LastError().empty() ? std::wstring{} : L" " + app.LastError()), E_FAIL);
        };
        require(app.Apply(red) && wait([&] { return committed(red) && sample() == 1 && app.player_->Time() > 0.2; }, 6000),
            L"主屏没有显示红色测试壁纸");
        require(app.player_->Width() == 3840 && app.player_->Height() == 2160, L"测试视频未按 4K 解码");

        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIAdapter3> memory;
        Check(app.player_->device_.As(&dxgi), L"获取显存测量设备失败");
        Check(dxgi->GetAdapter(&adapter), L"获取显存测量适配器失败");
        Check(adapter.As(&memory), L"适配器不支持显存测量");
        dxgi.Reset();
        const auto readUsage = [&](DXGI_QUERY_VIDEO_MEMORY_INFO& info) {
            return memory->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info);
        };
        const auto displaySwitch = [&](const fs::path& target, int oldColor, int newColor, bool paused) {
            unsigned colorSamples{}, otherFrames{}, reversions{};
            std::jthread screenSampler([&](std::stop_token stop) {
                bool sawNewColor = false;
                while (!stop.stop_requested()) {
                    const auto color = sample();
                    ++colorSamples;
                    if (color == newColor) sawNewColor = true;
                    else if (color != oldColor) ++otherFrames;
                    else if (sawNewColor) ++reversions;
                    Sleep(4);
                }
            });
            const auto oldWindow = app.wallpaper_;
            require(app.Apply(target) && oldWindow == app.retained_.window, L"加载期间未保留旧壁纸");
            require(wait([&] { return committed(target) && sample() == newColor; }, 6000), L"主屏没有显示新壁纸");
            screenSampler.request_stop();
            screenSampler.join();
            report << "desktop samples=" << colorSamples << " outside A/B=" << otherFrames << " reversions=" << reversions << '\n';
            require(colorSamples > 0 && otherFrames == 0 && reversions == 0 && app.player_->IsPaused() == paused,
                L"切换采样检测到闪屏或暂停状态错误");
            require(SameVideoPath(Settings::Load(data).active, target), L"没有保存新壁纸选择");
        };
        DXGI_QUERY_VIDEO_MEMORY_INFO baseline{};
        Check(readUsage(baseline), L"读取显存基线失败");
        UINT64 peak = baseline.CurrentUsage;
        unsigned samples{};
        std::jthread sampler([&](std::stop_token stop) {
            while (!stop.stop_requested()) {
                DXGI_QUERY_VIDEO_MEMORY_INFO info{};
                if (SUCCEEDED(readUsage(info))) {
                    peak = std::max(peak, info.CurrentUsage);
                    ++samples;
                }
                Sleep(4);
            }
        });
        displaySwitch(blue, 1, 2, false);
        sampler.request_stop();
        sampler.join();
        wait([] { return false; }, 800);
        DXGI_QUERY_VIDEO_MEMORY_INFO settled{};
        Check(readUsage(settled), L"读取切换后的显存失败");
        report << "PASS normal playback switches from red to blue on the desktop\n"
            << "adapter=" << Utf8(app.player_->AdapterName())
            << " local bytes before=" << baseline.CurrentUsage << " peak=" << peak
            << " after=" << settled.CurrentUsage << " budget=" << baseline.Budget << " samples=" << samples << '\n';
        app.ReceiveCommand(L"pause");
        displaySwitch(red, 2, 1, true);
        const auto pausedTime = app.player_->Time();
        wait([] { return false; }, 300);
        require(std::abs(app.player_->Time() - pausedTime) < 0.05 && sample() == 1, L"暂停后未保持新壁纸首帧");
        app.ReceiveCommand(L"resume");
        report << "PASS manual pause switches from blue to red and holds the new frame\n";

        struct Probe {
            HANDLE process{};
            HWND window{};
            ~Probe() { Close(); }
            void Close() {
                if (window) PostMessageW(window, WM_CLOSE, 0, 0);
                if (process) {
                    if (WaitForSingleObject(process, 1500) == WAIT_TIMEOUT) {
                        TerminateProcess(process, 1);
                        WaitForSingleObject(process, 1500);
                    }
                    CloseHandle(process);
                }
                process = nullptr;
                window = nullptr;
            }
        } probe;
        const auto cover = [&] {
            STARTUPINFOW startup{sizeof(startup)};
            PROCESS_INFORMATION process{};
            auto command = L"\"" + ExePath().wstring() + L"\" --maximized-probe";
            CheckWin(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process),
                L"启动桌面覆盖测试窗口失败");
            probe.process = process.hProcess;
            CloseHandle(process.hThread);
            require(wait([&] {
                auto window = FindWindowW(L"Wallpaper.Test.Maximized", nullptr);
                DWORD owner{};
                if (window) GetWindowThreadProcessId(window, &owner);
                if (owner != process.dwProcessId) return false;
                probe.window = window;
                app.RefreshPolicy();
                return app.policy_.windowCovered;
            }, 3000), L"未检测到测试窗口覆盖主屏");
        };
        app.ReceiveCommand(L"coverage\n1");
        cover();
        require(app.Apply(blue) && wait([&] { return committed(blue) && app.player_->IsPaused(); }, 6000),
            L"被覆盖时没有完成新壁纸的暂停切换");
        probe.Close();
        require(wait([&] { return sample() == 2; }, 1500), L"取消覆盖后，主屏未立即显示新壁纸");
        app.RefreshPolicy();
        require(!app.player_->IsPaused(), L"取消覆盖后未恢复播放");
        report << "PASS coverage pause changes the frame before the window is removed and resumes the new wallpaper\n";

        app.ReceiveCommand(L"coverage\n2");
        cover();
        require(app.autoUnloaded_ && app.Apply(red) && SameVideoPath(app.pendingVideo_, red) && !app.wallpaper_,
            L"释放资源期间未记录待应用壁纸");
        probe.Close();
        app.RefreshPolicy();
        require(wait([&] { return committed(red) && sample() == 1 && !app.player_->IsPaused(); }, 6000),
            L"取消覆盖后未重新加载所选壁纸");
        report << "PASS coverage resource release defers the switch until the desktop is uncovered\nRESULT PASS\n";
        return report ? 0 : 1;
    } catch (const Failure& error) {
        report << "FAIL " << Utf8(error.message + L" " + Hex(error.code)) << '\n';
    } catch (const std::exception& error) {
        report << "FAIL " << error.what() << '\n';
    }
    report << "RESULT FAIL\n";
    return 1;
}
int RunSettingsTest(const fs::path& directory) {
    fs::create_directories(directory);
    std::ofstream report(directory / L"wallpaper-settings-test.txt", std::ios::trunc);
    if (!report) return 1;
    bool failed{};
    const auto Expect = [&](bool condition, const char* name) {
        report << (condition ? "PASS " : "FAIL ") << name << '\n';
        report.flush();
        if (!condition) failed = true;
    };
    try {
        const auto data = fs::absolute(directory / (L"settings-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())));
        const auto first = data / L"中文 壁纸 A.mp4", second = data / L"壁纸 B.mp4";
        Settings value;
        value.videos = {first, second}; value.active = first;
        value.mute = false; value.fit = FitMode::Fit;
        value.pauseFullscreen = false; value.releaseOnCover = true; value.manualPaused = true;
        value.Save(data);
        for (const auto* section : {L"Wallpaper0", L"Wallpaper1"})
            CheckWin(WritePrivateProfileStringW(section, nullptr, nullptr, (data / L"settings.ini").c_str()), L"准备旧版壁纸设置失败");
        value = Settings::Load(data);
        Expect(!value.PreferencesFor(first).mute && value.PreferencesFor(first).fit == FitMode::Fit &&
            !value.PreferencesFor(second).mute && value.PreferencesFor(second).fit == FitMode::Fit, "legacy global fit and mute migrate to each existing wallpaper");
        value.SetPreferences(first, {false, 100, FitMode::Stretch});
        value.SetPreferences(second, {true, 100, FitMode::Fill});
        value.Save(data);
        auto loaded = Settings::Load(data);
        Expect(loaded.PreferencesFor(first).fit == FitMode::Stretch && !loaded.PreferencesFor(first).mute &&
            loaded.PreferencesFor(first).volume == 100 &&
            loaded.PreferencesFor(second).fit == FitMode::Fill && loaded.PreferencesFor(second).mute &&
            loaded.PreferencesFor(second).volume == 100, "different wallpaper preferences survive a save and reload");
        Expect(!loaded.pauseFullscreen && loaded.releaseOnCover && loaded.manualPaused, "wallpaper preferences leave global behavior unchanged");
        auto upper = first.wstring(); std::transform(upper.begin(), upper.end(), upper.begin(), towupper);
        Expect(loaded.PreferencesFor(upper).fit == FitMode::Stretch, "wallpaper preference lookup follows Windows case-insensitive paths");
        CheckWin(WritePrivateProfileStringW(L"Wallpaper0", L"Volume", nullptr, (data / L"settings.ini").c_str()), L"准备旧版音量迁移测试失败");
        CheckWin(WritePrivateProfileStringW(L"Wallpaper1", L"Fit", L"99", (data / L"settings.ini").c_str()), L"准备损坏适配设置失败");
        CheckWin(WritePrivateProfileStringW(L"Wallpaper1", L"Mute", L"invalid", (data / L"settings.ini").c_str()), L"准备损坏静音设置失败");
        CheckWin(WritePrivateProfileStringW(L"Wallpaper1", L"Volume", L"150", (data / L"settings.ini").c_str()), L"准备损坏音量设置失败");
        const auto invalid = Settings::Load(data);
        Expect(invalid.PreferencesFor(second).fit == FitMode::Fit && !invalid.PreferencesFor(second).mute &&
            invalid.PreferencesFor(second).volume == 100 && invalid.PreferencesFor(first).volume == 100 &&
            invalid.PreferencesFor(first).fit == FitMode::Stretch, "invalid individual values fall back without changing neighboring wallpapers");
        value.Save(data);
        App app(Options{.testSession = true, .dataDirectory = data});
        app.ReceiveCommand(L"video-fit\n" + second.wstring() + L"\n2");
        Expect(app.settings_.PreferencesFor(second).fit == FitMode::Stretch && app.settings_.PreferencesFor(second).mute &&
            app.settings_.PreferencesFor(first).fit == FitMode::Stretch && !app.settings_.PreferencesFor(first).mute,
            "editing inactive wallpaper fit preserves its mute and the current wallpaper");
        app.ReceiveCommand(L"video-mute\n" + second.wstring() + L"\n0");
        app.ReceiveCommand(L"video-volume\n" + second.wstring() + L"\n45");
        app.ReceiveCommand(L"video-speed\n" + second.wstring() + L"\n125");
        Expect(!app.settings_.PreferencesFor(second).mute && app.settings_.PreferencesFor(second).volume == 45 &&
            app.settings_.PreferencesFor(second).speed == 125 &&
            app.settings_.PreferencesFor(second).fit == FitMode::Stretch && app.settings_.PreferencesFor(first).volume == 100 &&
            app.settings_.PreferencesFor(first).speed == 100,
            "separate mute, volume and speed commands preserve the latest fit selection and other wallpapers");
        app.ReceiveCommand(L"video-fit\n" + first.wstring() + L"\n1");
        app.ReceiveCommand(L"video-mute\n" + first.wstring() + L"\n1");
        Expect(app.settings_.PreferencesFor(first).mute && app.settings_.PreferencesFor(first).fit == FitMode::Fit &&
            !app.settings_.PreferencesFor(second).mute && app.settings_.PreferencesFor(second).volume == 45 &&
            app.settings_.PreferencesFor(second).speed == 125, "editing the current wallpaper does not modify another wallpaper");
        app.settings_.active = second; app.PublishStatus();
        fs::copy_file(data / L"status.json", directory / L"settings-status.json", fs::copy_options::overwrite_existing);
        Expect(!app.settings_.PreferencesFor(app.PlaybackPath()).mute && app.settings_.PreferencesFor(app.PlaybackPath()).volume == 45 &&
            app.settings_.PreferencesFor(app.PlaybackPath()).speed == 125 &&
            app.settings_.PreferencesFor(app.PlaybackPath()).fit == FitMode::Stretch,
            "switching wallpaper selection restores that wallpaper's preferences");
        app.settings_.active = first;
        const auto Rejected = [&](const std::wstring& command) {
            try { app.ReceiveCommand(command); } catch (const Failure&) { return true; }
            return false;
        };
        Expect(Rejected(L"video-fit\n" + second.wstring() + L"\n3") && Rejected(L"video-mute\n" + second.wstring() + L"\n2") &&
            Rejected(L"video-volume\n" + second.wstring() + L"\n-1") &&
            Rejected(L"video-volume\n" + second.wstring() + L"\n101") &&
            Rejected(L"video-volume\n" + second.wstring() + L"\n01") &&
            Rejected(L"video-volume\n" + second.wstring() + L"\nabc") &&
            Rejected(L"video-speed\n" + second.wstring() + L"\n49") &&
            Rejected(L"video-speed\n" + second.wstring() + L"\n201") &&
            Rejected(L"video-audio\n" + second.wstring() + L"\n2\n50") &&
            Rejected(L"video-audio\n" + second.wstring() + L"\n0\n101") &&
            Rejected(L"mute-other-audio\n2") &&
            Rejected(L"video-fit\n" + second.wstring() + L"\n0\nextra"), "invalid per-wallpaper command values and extra arguments are rejected");
        app.ReceiveCommand(L"video-audio\n" + second.wstring() + L"\n0\n45");
        Expect(!app.settings_.PreferencesFor(second).mute && app.settings_.PreferencesFor(second).volume == 45,
            "combined video-audio command updates mute and volume atomically");
        app.ReceiveCommand(L"mute-other-audio\n0");
        Expect(!app.settings_.muteOnOtherAudio && !Settings::Load(data).muteOnOtherAudio,
            "mute-other-audio global preference persists when disabled");
        app.ReceiveCommand(L"mute-other-audio\n1");
        Expect(app.settings_.muteOnOtherAudio && Settings::Load(data).muteOnOtherAudio,
            "mute-other-audio global preference persists when enabled");
        Expect(Rejected(L"video-mute\n" + (data / L"unknown.mp4").wstring() + L"\n1"), "wallpapers outside the library cannot acquire settings");
        fs::create_directory(data / L"settings.pending.ini");
        const bool saveRejected = Rejected(L"video-fit\n" + first.wstring() + L"\n0");
        fs::remove(data / L"settings.pending.ini");
        Expect(saveRejected && app.settings_.PreferencesFor(first).fit == FitMode::Fit &&
            Settings::Load(data).PreferencesFor(first).fit == FitMode::Fit, "failed persistence leaves memory and saved wallpaper preferences unchanged");
        const auto imported = data / L"新导入.mp4", relocated = data / L"重新定位.mp4";
        { std::ofstream file(imported, std::ios::binary); }
        { std::ofstream file(relocated, std::ios::binary); }
        app.Import({imported});
        Expect(app.settings_.PreferencesFor(imported).mute && app.settings_.PreferencesFor(imported).fit == FitMode::Fill,
            "new wallpapers start muted and filled independently of legacy defaults");
        app.Relocate(second, relocated);
        Expect(!app.settings_.PreferencesFor(relocated).mute && app.settings_.PreferencesFor(relocated).fit == FitMode::Stretch &&
            std::none_of(app.settings_.wallpaperOptions.begin(), app.settings_.wallpaperOptions.end(), [&](const WallpaperOptions& entry) { return SameVideoPath(entry.path, second); }),
            "relocating a missing wallpaper transfers and cleans its settings");
        fs::remove(relocated);
        app.Relocate(relocated, imported);
        Expect(app.settings_.PreferencesFor(imported).mute && app.settings_.PreferencesFor(imported).fit == FitMode::Fill,
            "relocating to an existing library item keeps the destination preferences");
        app.ReceiveCommand(L"remove\n" + imported.wstring());
        loaded = Settings::Load(data);
        Expect(loaded.videos.size() == 1 && loaded.wallpaperOptions.size() == 1 && loaded.PreferencesFor(first).fit == FitMode::Fit,
            "removal cleans preferences and preserves remaining settings after index changes");
        const auto newRoot = data / L"moved";
        fs::create_directories(newRoot);
        const auto missingVideoA = data / L"移动视频1.mkv", missingVideoB = data / L"移动视频2.mp4";
        const auto movedVideoA = newRoot / missingVideoA.filename(), movedVideoB = newRoot / missingVideoB.filename();
        app.settings_.videos.insert(app.settings_.videos.end(), {missingVideoA, missingVideoB});
        app.SetWallpaperPreferences(missingVideoA, {true, 100, FitMode::Fit});
        app.SetWallpaperPreferences(missingVideoB, {false, 65, FitMode::Stretch});
        { std::ofstream file(movedVideoA, std::ios::binary); }
        const auto repair = L"relocate-batch\n" + missingVideoA.wstring() + L"\n" + movedVideoA.wstring() +
            L"\n" + missingVideoB.wstring() + L"\n" + movedVideoB.wstring();
        const auto previousLibrary = app.settings_.videos;
        Expect(Rejected(repair) && Rejected(repair + L"\n" + missingVideoA.wstring()) &&
            app.settings_.videos == previousLibrary && Settings::Load(data).videos == previousLibrary,
            "batch relocation validates all pairs before changing either the live or persisted library");
        { std::ofstream file(movedVideoB, std::ios::binary); }
        Expect(app.ReceiveCommand(repair), "the relocation command accepts valid video pairs");
        loaded = Settings::Load(data);
        Expect(loaded.videos == std::vector<fs::path>{first, movedVideoA, movedVideoB} &&
            loaded.PreferencesFor(movedVideoA).fit == FitMode::Fit && loaded.PreferencesFor(movedVideoA).mute &&
            loaded.PreferencesFor(movedVideoB).fit == FitMode::Stretch && !loaded.PreferencesFor(movedVideoB).mute &&
            SameVideoPath(loaded.active, first), "batch relocation preserves preferences, library order and unrelated selection");
        app.ReceiveCommand(L"remove\n" + movedVideoA.wstring());
        app.ReceiveCommand(L"remove\n" + movedVideoB.wstring());

        const auto rejectedImage = data / L"静态图片.png";
        { std::ofstream file(rejectedImage, std::ios::binary); }
        app.Import({rejectedImage});
        Expect(app.importResult_.added == 0 && app.importResult_.invalid == 1 && !app.InLibrary(rejectedImage),
            "static image files are rejected from import");

        const auto sampleVideo = data / L"示例视频.mp4";
        { std::ofstream file(sampleVideo, std::ios::binary); }
        app.Import({sampleVideo});
        loaded = Settings::Load(data);
        loaded.active = sampleVideo;
        loaded.Save(data);
        Expect(SameVideoPath(Settings::Load(data).active, sampleVideo), "the active video wallpaper survives a restart");
        App signIn(Options{.tray = true, .testSession = true, .dataDirectory = data});
        signIn.RestoreSavedWallpaper();
        Expect(signIn.desktopRecovery_ == App::DesktopRecovery::SignIn && !signIn.Wallpaper(),
            "tray startup queues the saved wallpaper without opening a desktop window");
        const Failure desktopNotReady(L"Explorer is not ready", DesktopNotReady);
        signIn.HandleDesktopRecoveryFailure(App::DesktopRecovery::SignIn, desktopNotReady);
        Expect(signIn.desktopRecovery_ == App::DesktopRecovery::SignIn && signIn.recoveryAt_ > GetTickCount64() &&
            signIn.LastError().empty(), "a temporarily unavailable desktop is retried in the background");
        signIn.HandleDesktopRecoveryFailure(App::DesktopRecovery::SignIn, desktopNotReady);
        signIn.HandleDesktopRecoveryFailure(App::DesktopRecovery::SignIn, desktopNotReady);
        Expect(signIn.desktopRecovery_ == App::DesktopRecovery::None && !signIn.LastError().empty() &&
            signIn.settings_.active == sampleVideo && Settings::Load(data).active == sampleVideo,
            "sign-in retries stop after three attempts and preserve the saved wallpaper for next time");
        signIn.RestoreSavedWallpaper();
        const Failure notFound(L"Missing wallpaper", HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
        signIn.HandleDesktopRecoveryFailure(App::DesktopRecovery::SignIn, notFound);
        Expect(signIn.desktopRecovery_ == App::DesktopRecovery::None && signIn.failedVideoMissing_ &&
            signIn.failedVideo_ == sampleVideo, "sign-in reports a missing wallpaper without retrying");
        signIn.Stop();
        signIn.RestoreSavedWallpaper();
        Expect(signIn.desktopRecovery_ == App::DesktopRecovery::None && !signIn.Wallpaper(),
            "an empty wallpaper selection does not queue a restore at sign-in");
        const auto quotedName = data / L" '单引号与前导空格'.mp4";
        Settings specialPaths;
        specialPaths.videos = {quotedName};
        specialPaths.active = quotedName;
        specialPaths.Save(data);
        const auto reloadedSpecial = Settings::Load(data);
        Expect(reloadedSpecial.videos.size() == 1 && reloadedSpecial.videos.front() == quotedName &&
            reloadedSpecial.active == quotedName,
            "quoted INI paths preserve leading spaces and single quotes across save and reload");
        App coverageGate(Options{.testSession = true, .dataDirectory = data});
        coverageGate.settings_.pauseFullscreen = true;
        coverageGate.settings_.releaseOnCover = false;
        coverageGate.settings_.active.clear();
        Expect(!coverageGate.ShouldCheckDesktopCoverage(), "idle core skips desktop window enumeration");
        coverageGate.settings_.active = first;
        coverageGate.policy_.manual = false;
        Expect(coverageGate.ShouldCheckDesktopCoverage(), "active video checks desktop coverage when automatic pause is enabled");
        coverageGate.policy_.locked = true;
        Expect(!coverageGate.ShouldCheckDesktopCoverage(), "locked session skips desktop window enumeration");
        coverageGate.policy_.locked = false;
        coverageGate.policy_.displayOff = true;
        Expect(!coverageGate.ShouldCheckDesktopCoverage(), "display-off state skips desktop window enumeration");
        coverageGate.policy_.displayOff = false;
        coverageGate.policy_.suspended = true;
        Expect(!coverageGate.ShouldCheckDesktopCoverage(), "suspended system skips desktop window enumeration");
        coverageGate.policy_.suspended = false;
        coverageGate.policy_.manual = true;
        Expect(!coverageGate.ShouldCheckDesktopCoverage(), "manual pause skips desktop window enumeration when resource release is off");
        coverageGate.settings_.releaseOnCover = true;
        coverageGate.autoUnloaded_ = false;
        Expect(coverageGate.ShouldCheckDesktopCoverage(), "manual pause still checks coverage while resources can be released");
        coverageGate.autoUnloaded_ = true;
        Expect(!coverageGate.ShouldCheckDesktopCoverage(), "already-released manual pause skips desktop window enumeration");
        Expect(!coverageGate.NeedsPolicyTimer(), "policy timer turns off when no coverage check, load timeout or desktop retry is active");
        coverageGate.playbackReadyBy_ = GetTickCount64() + 5000;
        Expect(coverageGate.NeedsPolicyTimer(), "pending video load timeout keeps policy timer active");
        coverageGate.playbackReadyBy_ = 0;
        coverageGate.autoUnloaded_ = false;
        coverageGate.desktopRecovery_ = App::DesktopRecovery::SignIn;
        Expect(coverageGate.NeedsPolicyTimer(), "pending desktop recovery keeps policy timer active");
        coverageGate.desktopRecovery_ = App::DesktopRecovery::None;

        app.PublishStatus();
        const auto firstRevision = app.snapshotRevision_;
        app.PublishStatus();
        Expect(firstRevision != 0 && app.snapshotRevision_ == firstRevision && !app.statusDirty_ &&
            app.OnController(nullptr, MsgSnapshot, firstRevision, 1) == 2 &&
            app.OnController(nullptr, MsgSnapshot, 0, 0) == 1,
            "unchanged status snapshots reuse their revision and fast-path revision-aware clients");
        app.ReceiveCommand(L"coverage\n0");
        Expect(app.snapshotRevision_ > firstRevision &&
            app.OnController(nullptr, MsgSnapshot, firstRevision, 1) == 1 &&
            app.OnController(nullptr, MsgSnapshot, app.snapshotRevision_, 1) == 2,
            "mutating state advances the snapshot revision");

        {
            Player firstGpu, secondGpu;
            const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
            if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &firstGpu.device_, nullptr, nullptr))) {
                ComPtr<IDXGIDevice> dxgi;
                Check(firstGpu.device_.As(&dxgi), L"读取测试 DXGI 设备失败");
                Check(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&firstGpu.composition_)), L"创建测试合成设备失败");
                firstGpu.adapterName_ = L"SharedAdapter";
                secondGpu.ShareGraphicsFrom(firstGpu);
                Expect(secondGpu.device_.Get() == firstGpu.device_.Get() &&
                    secondGpu.composition_.Get() == firstGpu.composition_.Get() &&
                    secondGpu.AdapterName() == L"SharedAdapter",
                    "seamless video transition shares the D3D11 and DirectComposition devices");
            }
        }

        // Folder sources, exclusions, rescan, and per-video volume.
        app.ReceiveCommand(L"video-volume\n" + first.wstring() + L"\n50");
        Expect(app.settings_.PreferencesFor(first).volume == 50 &&
            Settings::Load(data).PreferencesFor(first).volume == 50, "per-video volume persists independently");
        Expect(Rejected(L"video-volume\n" + first.wstring() + L"\n101") &&
            Rejected(L"video-volume\n" + first.wstring() + L"\n-1") &&
            Rejected(L"video-volume\n" + first.wstring() + L"\nabc"), "out-of-range or non-numeric volume values are rejected");
        const auto folderA = data / L"sourceA";
        const auto folderSub = folderA / L"nested";
        const auto folderB = data / L"sourceB";
        fs::create_directories(folderSub);
        fs::create_directories(folderB);
        const auto folderIgnoredImg = folderA / L"ignored-pic.png";
        const auto folderVidA = folderA / L"folder-vid-a.mkv";
        const auto folderVid = folderSub / L"folder-vid.mp4";
        const auto folderVidB = folderB / L"other-vid.mp4";
        { std::ofstream file(folderIgnoredImg, std::ios::binary); }
        { std::ofstream file(folderVidA, std::ios::binary); }
        { std::ofstream file(folderVid, std::ios::binary); }
        { std::ofstream file(folderVidB, std::ios::binary); }
        app.Import({folderVidA});
        app.ReceiveCommand(L"video-fit\n" + folderVidA.wstring() + L"\n2");
        Expect(app.ReceiveCommand(L"add-folders\n" + folderA.wstring() + L"\n" + folderB.wstring()),
            "adding multiple folders succeeds");
        Expect(app.importResult_.foldersAdded == 2 && app.folderStatuses_.size() == 2 &&
            app.folderStatuses_[0].videoCount == 2 && app.folderStatuses_[1].videoCount == 1 &&
            !app.InLibrary(folderIgnoredImg), "folders recursively discover videos while ignoring static images");
        Expect(std::none_of(app.settings_.videos.begin(), app.settings_.videos.end(),
            [&](const fs::path& entry) { return SameVideoPath(entry, folderVidA); }) &&
            app.settings_.PreferencesFor(folderVidA).fit == FitMode::Stretch,
            "adding a folder absorbs standalone files inside it while preserving their preferences");
        app.ReceiveCommand(L"video-volume\n" + folderVid.wstring() + L"\n25");
        auto reloadedFolders = Settings::Load(data);
        Expect(reloadedFolders.folders.size() == 2 &&
            reloadedFolders.PreferencesFor(folderVidA).fit == FitMode::Stretch &&
            reloadedFolders.PreferencesFor(folderVid).volume == 25,
            "folder sources and folder-item preferences persist across reload");
        app.ReceiveCommand(L"remove\n" + folderVid.wstring());
        Expect(!app.InLibrary(folderVid) && Settings::Load(data).excluded.size() == 1,
            "removing a folder-owned wallpaper excludes it from rescans");
        app.Import({folderVid});
        Expect(app.InLibrary(folderVid) && Settings::Load(data).excluded.empty(),
            "re-importing an excluded folder wallpaper restores it");
        const auto addedLater = folderB / L"later.webm";
        { std::ofstream file(addedLater, std::ios::binary); }
        app.ReceiveCommand(L"rescan");
        Expect(app.InLibrary(addedLater) && app.folderStatuses_[1].videoCount == 2,
            "rescan discovers files added later to watched folders");
        app.ReceiveCommand(L"remove-folder\n" + folderA.wstring());
        Expect(app.settings_.folders.size() == 1 && !app.InLibrary(folderVidA) && !app.InLibrary(folderVid),
            "removing a folder removes its discovered entries from the library");

        // NTFS File ID tracking, folder-boundary rules, and linked bug regressions.
        Expect(IsInRecycleBin(L"C:\\$Recycle.Bin\\S-1-5-21-123\\$R1234.mp4") &&
            IsInRecycleBin(L"D:\\RECYCLER\\old.mp4") &&
            !IsInRecycleBin(L"D:\\Wallpapers\\normal.mp4"),
            "recycle bin path filter rejects recycled paths while allowing normal paths");
        const auto idStandaloneOld = data / L"standalone-old.mp4";
        const auto idStandaloneRenamed = data / L"standalone-renamed.mp4";
        const auto idStandaloneMovedDir = data / L"moved-standalone";
        const auto idStandaloneMoved = idStandaloneMovedDir / L"standalone-moved.mp4";
        fs::create_directories(idStandaloneMovedDir);
        { std::ofstream file(idStandaloneOld, std::ios::binary); }
        app.Import({idStandaloneOld});
        app.ReceiveCommand(L"video-fit\n" + idStandaloneOld.wstring() + L"\n2");
        app.settings_.active = idStandaloneOld;
        app.Save();
        const auto savedStandaloneId = Settings::Load(data).IdentityFor(idStandaloneOld, false);
        Expect(savedStandaloneId.valid, "standalone import persists its NTFS File ID");
        fs::rename(idStandaloneOld, idStandaloneRenamed);
        app.ReceiveCommand(L"rescan");
        Expect(app.InLibrary(idStandaloneRenamed) && !app.InLibrary(idStandaloneOld) &&
            app.settings_.PreferencesFor(idStandaloneRenamed).fit == FitMode::Stretch &&
            SameVideoPath(app.settings_.active, idStandaloneRenamed) &&
            !app.settings_.HasPreferences(idStandaloneOld),
            "renaming a standalone wallpaper auto-follows via NTFS File ID and preserves preferences and active state");
        fs::rename(idStandaloneRenamed, idStandaloneMoved);
        {
            App offlineReload(Options{.testSession = true, .dataDirectory = data});
            Expect(offlineReload.InLibrary(idStandaloneMoved) && !offlineReload.InLibrary(idStandaloneRenamed) &&
                offlineReload.settings_.PreferencesFor(idStandaloneMoved).fit == FitMode::Stretch &&
                SameVideoPath(offlineReload.settings_.active, idStandaloneMoved),
                "moving a standalone wallpaper to another folder on the same volume auto-follows offline on reload");
        }
        app.ReceiveCommand(L"rescan");
        Expect(app.InLibrary(idStandaloneMoved) && SameVideoPath(app.settings_.active, idStandaloneMoved),
            "live core rescan matches offline standalone move");
        const auto deletedId = app.settings_.IdentityFor(idStandaloneMoved, false);
        app.ReceiveCommand(L"remove\n" + idStandaloneMoved.wstring());
        fs::remove(idStandaloneMoved);
        Expect(ResolveFileByIdentity(deletedId, false, idStandaloneMoved).empty(),
            "deleting a file prevents File ID resolution from returning a stale path");

        const auto trackFolder = data / L"track-folder";
        const auto trackSub = trackFolder / L"sub";
        const auto trackOutside = data / L"outside-folder";
        fs::create_directories(trackSub);
        fs::create_directories(trackOutside);
        const auto trackFileOld = trackFolder / L"inside-old.mp4";
        const auto trackFileRenamed = trackSub / L"inside-renamed.mp4";
        const auto trackFileEscaped = trackOutside / L"escaped.mp4";
        { std::ofstream file(trackFileOld, std::ios::binary); }
        Expect(app.ReceiveCommand(L"add-folders\n" + trackFolder.wstring()), "adding tracked folder succeeds");
        app.ReceiveCommand(L"video-fit\n" + trackFileOld.wstring() + L"\n1");
        app.settings_.active = trackFileOld;
        app.Save();
        Expect(Settings::Load(data).IdentityFor(trackFolder, true).valid &&
            Settings::Load(data).IdentityFor(trackFileOld, false).valid,
            "folder source and customized folder wallpaper persist their NTFS File IDs");
        fs::rename(trackFileOld, trackFileRenamed);
        app.ReceiveCommand(L"rescan");
        Expect(app.InLibrary(trackFileRenamed) && !app.InLibrary(trackFileOld) &&
            app.settings_.PreferencesFor(trackFileRenamed).fit == FitMode::Fit &&
            SameVideoPath(app.settings_.active, trackFileRenamed) &&
            !app.settings_.HasPreferences(trackFileOld),
            "renaming a wallpaper inside a watched folder preserves preferences, active state, and cleans stale options");
        fs::rename(trackFileRenamed, trackFileEscaped);
        app.ReceiveCommand(L"rescan");
        Expect(!app.InLibrary(trackFileEscaped) && !app.InLibrary(trackFileRenamed) &&
            app.settings_.active.empty() && !app.settings_.HasPreferences(trackFileRenamed),
            "moving a folder wallpaper outside watched folders does not follow, clears active safely, and prunes orphaned options");

        const auto trackFile2Old = trackFolder / L"folder-vid2.mp4";
        { std::ofstream file(trackFile2Old, std::ios::binary); }
        app.ReceiveCommand(L"rescan");
        app.ReceiveCommand(L"video-fit\n" + trackFile2Old.wstring() + L"\n2");
        app.settings_.active = trackFile2Old;
        app.Save();
        const auto trackFolderRenamed = data / L"track-folder-renamed";
        fs::rename(trackFolder, trackFolderRenamed);
        const auto trackFile2Moved = trackFolderRenamed / L"folder-vid2-renamed.mp4";
        fs::rename(trackFolderRenamed / L"folder-vid2.mp4", trackFile2Moved);
        app.ReceiveCommand(L"rescan");
        Expect(std::any_of(app.settings_.folders.begin(), app.settings_.folders.end(),
            [&](const fs::path& f) { return SameVideoPath(f, trackFolderRenamed); }) &&
            std::none_of(app.settings_.folders.begin(), app.settings_.folders.end(),
                [&](const fs::path& f) { return SameVideoPath(f, trackFolder); }) &&
            app.InLibrary(trackFile2Moved) &&
            app.settings_.PreferencesFor(trackFile2Moved).fit == FitMode::Stretch &&
            SameVideoPath(app.settings_.active, trackFile2Moved),
            "simultaneous folder rename and inner file rename auto-track via NTFS File IDs");

        const auto folderMissing = trackFolderRenamed / L"manual-missing.mp4";
        const auto folderReplacement = trackFolderRenamed / L"manual-replacement.mp4";
        { std::ofstream file(folderMissing, std::ios::binary); }
        app.ReceiveCommand(L"rescan");
        app.ReceiveCommand(L"video-fit\n" + folderMissing.wstring() + L"\n1");
        fs::remove(folderMissing);
        { std::ofstream file(folderReplacement, std::ios::binary); }
        Expect(app.Relocate(folderMissing, folderReplacement) &&
            app.InLibrary(folderReplacement) && !app.InLibrary(folderMissing) &&
            app.settings_.PreferencesFor(folderReplacement).fit == FitMode::Fit &&
            !app.settings_.HasPreferences(folderMissing),
            "manual relocate works for folder-owned wallpapers and transfers preferences");

        // Standalone file moved into a watched folder is absorbed without duplicates.
        const auto absorbSrc = data / L"absorb-standalone.mp4";
        const auto absorbDst = trackFolderRenamed / L"absorbed-inside.mp4";
        { std::ofstream file(absorbSrc, std::ios::binary); }
        app.Import({absorbSrc});
        app.ReceiveCommand(L"video-fit\n" + absorbSrc.wstring() + L"\n2");
        fs::rename(absorbSrc, absorbDst);
        app.ReceiveCommand(L"rescan");
        Expect(app.InLibrary(absorbDst) && !app.InLibrary(absorbSrc) &&
            std::none_of(app.settings_.videos.begin(), app.settings_.videos.end(),
                [&](const fs::path& v) { return SameVideoPath(v, absorbSrc) || SameVideoPath(v, absorbDst); }) &&
            app.settings_.PreferencesFor(absorbDst).fit == FitMode::Stretch,
            "moving a standalone wallpaper into a watched folder absorbs it while preserving preferences");

        // Excluded folder wallpaper renamed inside the folder remains excluded, and restore commands recover it.
        app.ReceiveCommand(L"remove\n" + absorbDst.wstring());
        const auto absorbRenamed = trackFolderRenamed / L"absorbed-excluded-renamed.mp4";
        fs::rename(absorbDst, absorbRenamed);
        app.ReceiveCommand(L"rescan");
        Expect(!app.InLibrary(absorbRenamed) &&
            std::any_of(app.settings_.excluded.begin(), app.settings_.excluded.end(),
                [&](const fs::path& e) { return SameVideoPath(e, absorbRenamed); }),
            "renaming an excluded folder wallpaper keeps it excluded");
        app.ReceiveCommand(L"restore-excluded\n" + absorbRenamed.wstring());
        Expect(app.InLibrary(absorbRenamed) &&
            std::none_of(app.settings_.excluded.begin(), app.settings_.excluded.end(),
                [&](const fs::path& e) { return SameVideoPath(e, absorbRenamed); }),
            "restore-excluded returns a single excluded folder wallpaper to the library");
        app.ReceiveCommand(L"remove\n" + absorbRenamed.wstring());
        app.ReceiveCommand(L"restore-all-excluded");
        Expect(app.InLibrary(absorbRenamed) && app.settings_.excluded.empty(),
            "restore-all-excluded clears all excluded folder entries");

        // Manual folder relocation rebases preferences and active selection.
        const auto relocateTarget = data / L"relocated-folder-dest";
        fs::create_directories(relocateTarget);
        const auto relocatedVid = relocateTarget / L"keep-pref.mp4";
        { std::ofstream file(relocatedVid, std::ios::binary); }
        const auto offlineFolder = data / L"unplugged-folder";
        const auto offlinePrefFile = offlineFolder / L"keep-pref.mp4";
        app.settings_.folders.push_back(offlineFolder);
        app.settings_.SetPreferences(offlinePrefFile, {true, 100, FitMode::Fit, 150}, false);
        app.Save();
        app.ReceiveCommand(L"rescan");
        Expect(app.settings_.HasPreferences(offlinePrefFile) &&
            app.settings_.PreferencesFor(offlinePrefFile).fit == FitMode::Fit,
            "unavailable folder sources preserve saved per-wallpaper preferences across rescans");
        app.ReceiveCommand(L"relocate-folder\n" + offlineFolder.wstring() + L"\n" + relocateTarget.wstring());
        Expect(std::any_of(app.settings_.folders.begin(), app.settings_.folders.end(),
            [&](const fs::path& f) { return SameVideoPath(f, relocateTarget); }) &&
            std::none_of(app.settings_.folders.begin(), app.settings_.folders.end(),
                [&](const fs::path& f) { return SameVideoPath(f, offlineFolder); }) &&
            app.InLibrary(relocatedVid) &&
            app.settings_.PreferencesFor(relocatedVid).fit == FitMode::Fit &&
            app.settings_.PreferencesFor(relocatedVid).speed == 150,
            "relocate-folder updates the folder source and rebases per-wallpaper preferences");
        app.ReceiveCommand(L"remove-folder\n" + relocateTarget.wstring());
        app.ReceiveCommand(L"remove-folder\n" + trackFolderRenamed.wstring());

        // Alt+Tab, Task View, Snap Assist, and transient shell overlays must not trigger coverage pause/release.
        Expect(IsIgnoredCoverageWindow(L"XamlExplorerHostIslandWindow", WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST) &&
            IsIgnoredCoverageWindow(L"XamlExplorerHostIslandWindow", 0) &&
            IsIgnoredCoverageWindow(L"MultitaskingViewFrame", 0) &&
            IsIgnoredCoverageWindow(L"TaskSwitcherWnd", 0) &&
            IsIgnoredCoverageWindow(L"TaskSwitcherOverlayWnd", 0) &&
            IsIgnoredCoverageWindow(L"ForegroundStaging", 0) &&
            IsIgnoredCoverageWindow(L"LivePreview", 0) &&
            IsIgnoredCoverageWindow(L"ApplicationManager_DesktopShellWindow", 0),
            "Windows Alt+Tab, Task View, and shell switcher overlays are ignored for desktop coverage");
        Expect(IsIgnoredCoverageWindow(L"FutureShellOverlay", WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP) &&
            IsIgnoredCoverageWindow(L"Windows.UI.Core.CoreWindow", WS_EX_NOREDIRECTIONBITMAP, L"TextInputHost.exe") &&
            IsIgnoredCoverageWindow(L"Windows.UI.Core.CoreWindow", WS_EX_NOREDIRECTIONBITMAP, L"startmenuexperiencehost.exe") &&
            IsIgnoredCoverageWindow(L"Windows.UI.Core.CoreWindow", WS_EX_NOREDIRECTIONBITMAP, L"SearchHost.exe") &&
            IsIgnoredCoverageWindow(L"Windows.UI.Core.CoreWindow", WS_EX_NOREDIRECTIONBITMAP, L"ShellExperienceHost.exe"),
            "DirectComposition tool-window and shell CoreWindow overlays are ignored for desktop coverage");
        Expect(!IsIgnoredCoverageWindow(L"Chrome_WidgetWin_1", WS_EX_NOREDIRECTIONBITMAP | WS_EX_WINDOWEDGE) &&
            !IsIgnoredCoverageWindow(L"CabinetWClass", WS_EX_WINDOWEDGE, L"explorer.exe") &&
            !IsIgnoredCoverageWindow(L"ApplicationFrameWindow", WS_EX_NOREDIRECTIONBITMAP | WS_EX_WINDOWEDGE) &&
            !IsIgnoredCoverageWindow(L"Windows.UI.Core.CoreWindow", WS_EX_NOREDIRECTIONBITMAP, L"GameApp.exe") &&
            !IsIgnoredCoverageWindow(L"Wallpaper.Test.Maximized", 0),
            "genuine application and game windows remain coverage candidates");
        if (HWND progman = FindWindowW(L"Progman", nullptr))
            Expect(GetWindowCoverage(progman, GetCurrentProcessId()) == DesktopCoverage::None,
                "live Progman desktop window never reports coverage");
        if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr))
            Expect(GetWindowCoverage(tray, GetCurrentProcessId()) == DesktopCoverage::None,
                "live taskbar window never reports coverage");

        // Cloud reparse tags (OneDrive / Cloud Files) must not be treated as symlink/junction loops.
        Expect(IsNameSurrogateReparseTag(IO_REPARSE_TAG_SYMLINK) &&
            IsNameSurrogateReparseTag(IO_REPARSE_TAG_MOUNT_POINT) &&
            !IsNameSurrogateReparseTag(IO_REPARSE_TAG_CLOUD) &&
            !IsNameSurrogateReparseTag(IO_REPARSE_TAG_CLOUD_1) &&
            !IsNameSurrogateReparseTag(0) &&
            !IsLinkReparsePoint(data),
            "reparse-point filter skips symlink/junction surrogates while allowing cloud-synced folders");

        // Battery and Energy Saver policy evaluation, persistence, and coverage-timer short-circuit.
        PolicyState powerPolicy{};
        powerPolicy.batteryPolicy = BatteryPolicy::Continue;
        powerPolicy.onBattery = true;
        powerPolicy.energySaver = true;
        Expect(EvaluatePolicy(powerPolicy) == PauseReason::None,
            "battery policy Continue keeps video running on battery and energy saver");
        powerPolicy.batteryPolicy = BatteryPolicy::PauseOnEnergySaver;
        powerPolicy.energySaver = false;
        Expect(EvaluatePolicy(powerPolicy) == PauseReason::None,
            "battery policy PauseOnEnergySaver keeps video running on battery when saver is off");
        powerPolicy.energySaver = true;
        Expect(EvaluatePolicy(powerPolicy) == PauseReason::EnergySaver,
            "battery policy PauseOnEnergySaver pauses video when energy saver is active");
        powerPolicy.batteryPolicy = BatteryPolicy::PauseOnBatteryOrSaver;
        powerPolicy.energySaver = false;
        Expect(EvaluatePolicy(powerPolicy) == PauseReason::OnBattery,
            "battery policy PauseOnBatteryOrSaver pauses video when running on battery");
        powerPolicy.manual = true;
        Expect(EvaluatePolicy(powerPolicy) == PauseReason::Manual,
            "manual pause keeps priority over battery pause");

        Expect(app.ReceiveCommand(L"battery-policy\n1") &&
            app.settings_.batteryPolicy == BatteryPolicy::PauseOnEnergySaver &&
            Settings::Load(data).batteryPolicy == BatteryPolicy::PauseOnEnergySaver,
            "battery-policy command persists across settings reload");
        Expect(app.ReceiveCommand(L"battery-policy\n2") &&
            app.settings_.batteryPolicy == BatteryPolicy::PauseOnBatteryOrSaver &&
            Rejected(L"battery-policy\n3") && Rejected(L"battery-policy\n-1"),
            "battery-policy accepts valid modes and rejects out-of-range values");

        app.settings_.active = first;
        app.settings_.pauseFullscreen = true;
        app.settings_.releaseOnCover = false;
        app.policy_.manual = false;
        app.policy_.onBattery = true;
        app.policy_.energySaver = false;
        Expect(!app.ShouldCheckDesktopCoverage(),
            "coverage detection stops while video is paused on battery without resource release");
        app.settings_.releaseOnCover = true;
        app.autoUnloaded_ = false;
        Expect(app.ShouldCheckDesktopCoverage(),
            "coverage detection remains active on battery when resource release on cover is enabled");
        app.policy_.onBattery = false;
        app.policy_.energySaver = false;
        app.settings_.releaseOnCover = false;

        // Slideshow persistence, candidate selection (sequential and random shuffle bag), and defer gating.
        Expect(app.ReceiveCommand(L"slideshow\n30\n1") &&
            app.settings_.slideshowInterval == 30 &&
            app.settings_.slideshowMode == SlideshowMode::Random &&
            Settings::Load(data).slideshowInterval == 30 &&
            Settings::Load(data).slideshowMode == SlideshowMode::Random,
            "slideshow interval and mode persist across settings reload");
        Expect(Rejected(L"slideshow\n1441\n0") && Rejected(L"slideshow\n15\n2") &&
            Rejected(L"slideshow\n15\n0\n0") && Rejected(L"slideshow\n15"),
            "invalid slideshow arguments are rejected");

        const auto slideVid1 = data / L"slide-1.mp4";
        const auto slideVid2 = data / L"slide-2.mkv";
        const auto slideVid3 = data / L"slide-3.webm";
        const auto slideVid4 = data / L"slide-4.mov";
        { std::ofstream f(slideVid1, std::ios::binary); }
        { std::ofstream f(slideVid2, std::ios::binary); }
        { std::ofstream f(slideVid3, std::ios::binary); }
        { std::ofstream f(slideVid4, std::ios::binary); }
        app.settings_.folders.clear();
        app.settings_.excluded.clear();
        app.settings_.videos = {slideVid1, slideVid2, slideVid3, slideVid4};
        app.settings_.active = slideVid1;
        app.pendingVideo_.clear();
        app.RebuildLibrary();

        app.settings_.slideshowInterval = 15;
        app.settings_.slideshowMode = SlideshowMode::Sequential;
        Expect(app.EligibleSlideshowWallpapers().size() == 4,
            "slideshow test library isolates exactly four valid videos");
        Expect(SameVideoPath(app.PickNextSlideshowWallpaper(false), slideVid2),
            "sequential slideshow picks the next wallpaper in library order");
        app.settings_.active = slideVid4;
        Expect(SameVideoPath(app.PickNextSlideshowWallpaper(false), slideVid1),
            "sequential slideshow wraps around from the last wallpaper to the first");

        app.settings_.slideshowMode = SlideshowMode::Random;
        app.slideshowPlayed_.clear();
        app.settings_.active = slideVid1;
        std::vector<fs::path> visited{slideVid1};
        bool repeatedBackToBack = false;
        for (int step = 0; step < 3; ++step) {
            const auto nextSlide = app.PickNextSlideshowWallpaper(true);
            if (nextSlide.empty() || SameVideoPath(nextSlide, app.settings_.active)) repeatedBackToBack = true;
            if (std::none_of(visited.begin(), visited.end(), [&](const fs::path& p) { return SameVideoPath(p, nextSlide); }))
                visited.push_back(nextSlide);
            app.settings_.active = nextSlide;
        }
        const auto afterCycle = app.PickNextSlideshowWallpaper(true);
        Expect(!repeatedBackToBack && visited.size() == 4 &&
            !afterCycle.empty() && !SameVideoPath(afterCycle, app.settings_.active),
            "random slideshow shuffle bag visits every eligible wallpaper before repeating and avoids immediate repeats");

        app.currentReason_ = PauseReason::None;
        app.policy_.manual = false;
        app.policy_.locked = false;
        app.policy_.displayOff = false;
        app.policy_.suspended = false;
        app.policy_.fullscreen = false;
        app.policy_.windowCovered = false;
        app.settings_.active = slideVid1;
        Expect(app.CanAutoAdvanceSlideshow(), "slideshow auto-advance is enabled while active wallpaper runs freely");
        app.policy_.fullscreen = true;
        Expect(!app.CanAutoAdvanceSlideshow(), "slideshow auto-advance defers while desktop is covered by fullscreen");
        app.policy_.fullscreen = false;
        app.currentReason_ = PauseReason::OnBattery;
        Expect(!app.CanAutoAdvanceSlideshow(), "slideshow auto-advance defers while video is paused on battery");
        app.currentReason_ = PauseReason::None;
        app.settings_.active.clear();
        Expect(!app.CanAutoAdvanceSlideshow(), "slideshow does not hijack desktop when no wallpaper is active");
        app.ReceiveCommand(L"slideshow\n0\n0");

        // App theme persistence and validation (0 = System, 1 = Light, 2 = Dark).
        Expect(app.settings_.theme == AppTheme::System, "theme defaults to follow system");
        Expect(app.ReceiveCommand(L"theme\n1") && app.settings_.theme == AppTheme::Light &&
            Settings::Load(data).theme == AppTheme::Light,
            "theme command persists Light selection");
        Expect(app.ReceiveCommand(L"theme\n2") && app.settings_.theme == AppTheme::Dark &&
            Settings::Load(data).theme == AppTheme::Dark,
            "theme command persists Dark selection");
        Expect(Rejected(L"theme\n3") && Rejected(L"theme\n-1") && Rejected(L"theme\n0\nextra") &&
            app.settings_.theme == AppTheme::Dark,
            "out-of-range theme arguments are rejected without altering theme");
        Expect(app.ReceiveCommand(L"theme\n0") && app.settings_.theme == AppTheme::System &&
            Settings::Load(data).theme == AppTheme::System,
            "theme command restores System default");

        // Pin, favorite, manual custom order persistence, sequential slideshow order, and rename/relocate preservation.
        {
            const auto orderDir = data / L"order-folder";
            fs::create_directories(orderDir);
            const auto ordA = data / L"ord-a.mp4";
            const auto ordB = data / L"ord-b.mp4";
            const auto ordC = orderDir / L"ord-c.mp4";
            const auto ordD = orderDir / L"ord-d.mp4";
            { std::ofstream f(ordA, std::ios::binary); }
            { std::ofstream f(ordB, std::ios::binary); }
            { std::ofstream f(ordC, std::ios::binary); }
            { std::ofstream f(ordD, std::ios::binary); }
            app.settings_.folders = {orderDir};
            app.settings_.excluded.clear();
            app.settings_.customOrder.clear();
            app.settings_.videos = {ordA, ordB};
            app.settings_.active = ordA;
            app.pendingVideo_.clear();
            app.Save();
            app.RebuildLibrary();

            Expect(app.ReceiveCommand(L"video-favorite\n" + ordB.wstring() + L"\n1") &&
                app.settings_.PreferencesFor(ordB).favorite &&
                !app.settings_.PreferencesFor(ordB).pinned &&
                Settings::Load(data).PreferencesFor(ordB).favorite &&
                !Settings::Load(data).PreferencesFor(ordA).favorite,
                "video-favorite persists independently without pinning");
            Expect(Rejected(L"video-favorite\n" + ordB.wstring() + L"\n2") &&
                Rejected(L"video-pin\n" + ordB.wstring() + L"\n2") &&
                Rejected(L"video-pin\n" + (data / L"outside.mp4").wstring() + L"\n1"),
                "invalid video-pin and video-favorite commands are rejected");

            Expect(app.ReceiveCommand(L"reorder\n" + ordC.wstring() + L"\n" + ordA.wstring() + L"\n" + ordD.wstring() + L"\n" + ordB.wstring()),
                "reorder command accepts a valid mixed standalone and folder library order");
            Expect(app.resolvedVideos_.size() == 4 &&
                SameVideoPath(app.resolvedVideos_[0], ordC) &&
                SameVideoPath(app.resolvedVideos_[1], ordA) &&
                SameVideoPath(app.resolvedVideos_[2], ordD) &&
                SameVideoPath(app.resolvedVideos_[3], ordB),
                "manual reorder updates resolved library order immediately");
            Expect(Settings::Load(data).customOrder.size() == 4 &&
                SameVideoPath(Settings::Load(data).customOrder[0], ordC) &&
                SameVideoPath(Settings::Load(data).customOrder[3], ordB),
                "manual custom order persists across settings reload");
            Expect(Rejected(L"reorder\n" + ordA.wstring() + L"\n" + ordA.wstring()) &&
                Rejected(L"reorder\n" + (data / L"not-in-library.mp4").wstring()),
                "reorder rejects duplicate or unknown paths");

            // Pinning moves an item ahead of unpinned items while preserving manual order within each group.
            Expect(app.ReceiveCommand(L"video-pin\n" + ordB.wstring() + L"\n1") &&
                app.settings_.PreferencesFor(ordB).pinned &&
                Settings::Load(data).PreferencesFor(ordB).pinned &&
                SameVideoPath(app.resolvedVideos_[0], ordB) &&
                SameVideoPath(app.resolvedVideos_[1], ordC) &&
                SameVideoPath(app.resolvedVideos_[2], ordA) &&
                SameVideoPath(app.resolvedVideos_[3], ordD),
                "pinning moves a wallpaper to the front while preserving manual order of unpinned items");
            Expect(app.ReceiveCommand(L"video-pin\n" + ordD.wstring() + L"\n1") &&
                SameVideoPath(app.resolvedVideos_[0], ordD) &&
                SameVideoPath(app.resolvedVideos_[1], ordB) &&
                SameVideoPath(app.resolvedVideos_[2], ordC) &&
                SameVideoPath(app.resolvedVideos_[3], ordA),
                "multiple pinned wallpapers keep their relative custom order");

            // Sequential slideshow follows the pinned-first manual order.
            app.settings_.slideshowMode = SlideshowMode::Sequential;
            app.settings_.active = ordD;
            Expect(SameVideoPath(app.PickNextSlideshowWallpaper(false), ordB),
                "sequential slideshow advances from first pinned to second pinned wallpaper");
            app.settings_.active = ordB;
            Expect(SameVideoPath(app.PickNextSlideshowWallpaper(false), ordC),
                "sequential slideshow advances from pinned group into manual-ordered unpinned group");
            app.settings_.active = ordA;
            Expect(SameVideoPath(app.PickNextSlideshowWallpaper(false), ordD),
                "sequential slideshow wraps back to the first pinned wallpaper");

            // NTFS File ID rename preserves custom order slot, pinned, and favorite flags.
            const auto ordCRenamed = orderDir / L"ord-c-renamed.mp4";
            fs::rename(ordC, ordCRenamed);
            app.ReceiveCommand(L"rescan");
            Expect(app.resolvedVideos_.size() == 4 &&
                SameVideoPath(app.resolvedVideos_[2], ordCRenamed) &&
                SameVideoPath(app.resolvedVideos_[3], ordA),
                "renaming a folder wallpaper preserves its manual order position via NTFS File ID");

            // Unpinning returns a wallpaper to its manual order slot.
            Expect(app.ReceiveCommand(L"video-pin\n" + ordB.wstring() + L"\n0") &&
                SameVideoPath(app.resolvedVideos_[0], ordD) &&
                SameVideoPath(app.resolvedVideos_[1], ordCRenamed) &&
                SameVideoPath(app.resolvedVideos_[2], ordA) &&
                SameVideoPath(app.resolvedVideos_[3], ordB),
                "unpinning restores a wallpaper to its persisted manual order position");

            // Removing cleans customOrder entry cleanly.
            app.ReceiveCommand(L"remove\n" + ordB.wstring());
            Expect(std::none_of(app.settings_.customOrder.begin(), app.settings_.customOrder.end(),
                [&](const fs::path& p) { return SameVideoPath(p, ordB); }),
                "removing a wallpaper cleans its customOrder entry");
            app.ReceiveCommand(L"remove-folder\n" + orderDir.wstring());
            Expect(std::none_of(app.settings_.customOrder.begin(), app.settings_.customOrder.end(),
                [&](const fs::path& p) { return IsPathUnderFolder(p, orderDir); }),
                "removing a folder cleans its customOrder entries");
        }

        // Targeted covering-window WinEvent filtering and hook lifecycle (close, hide, cloak, drag-restore/resize).
        const HWND fakeTracked = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x1234));
        const HWND fakeOther = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x5678));
        Expect(App::IsTrackedCoveringWindowEvent(EVENT_OBJECT_DESTROY, fakeTracked, OBJID_WINDOW, CHILDID_SELF, fakeTracked) &&
            App::IsTrackedCoveringWindowEvent(EVENT_OBJECT_HIDE, fakeTracked, OBJID_WINDOW, CHILDID_SELF, fakeTracked) &&
            App::IsTrackedCoveringWindowEvent(EVENT_OBJECT_LOCATIONCHANGE, fakeTracked, OBJID_WINDOW, CHILDID_SELF, fakeTracked) &&
            App::IsTrackedCoveringWindowEvent(EVENT_OBJECT_CLOAKED, fakeTracked, OBJID_WINDOW, CHILDID_SELF, fakeTracked),
            "tracked covering window event filter matches destroy, hide, location-change (drag/restore) and cloak events");
        Expect(!App::IsTrackedCoveringWindowEvent(EVENT_OBJECT_SHOW, fakeTracked, OBJID_WINDOW, CHILDID_SELF, fakeTracked) &&
            !App::IsTrackedCoveringWindowEvent(EVENT_OBJECT_LOCATIONCHANGE, fakeOther, OBJID_WINDOW, CHILDID_SELF, fakeTracked) &&
            !App::IsTrackedCoveringWindowEvent(EVENT_OBJECT_LOCATIONCHANGE, fakeTracked, OBJID_CARET, CHILDID_SELF, fakeTracked) &&
            !App::IsTrackedCoveringWindowEvent(EVENT_OBJECT_LOCATIONCHANGE, fakeTracked, OBJID_WINDOW, 1, fakeTracked) &&
            !App::IsTrackedCoveringWindowEvent(EVENT_OBJECT_DESTROY, fakeTracked, OBJID_WINDOW, CHILDID_SELF, nullptr),
            "tracked covering window event filter ignores unrelated events, windows, objects and child elements");
        {
            struct MessageWindow {
                HWND handle = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
                ~MessageWindow() { if (handle && IsWindow(handle)) DestroyWindow(handle); }
            } dummyController, targetA, targetB;
            CheckWin(dummyController.handle && targetA.handle && targetB.handle, L"创建覆盖钩子测试窗口失败");
            App hookApp(Options{.testSession = true, .dataDirectory = data});
            hookApp.controller_ = dummyController.handle;
            hookApp.winEventHooksActive_ = true;
            hookApp.UpdateTrackedCoveringWindowHook(targetA.handle);
            const HWINEVENTHOOK firstLocationHook = hookApp.coveringWindowHooks_[2];
            Expect(hookApp.trackedCoveringWindow_ == targetA.handle &&
                hookApp.coveringWindowHooks_[0] && hookApp.coveringWindowHooks_[1] &&
                hookApp.coveringWindowHooks_[2] && hookApp.coveringWindowHooks_[3],
                "tracking a covering window installs targeted destroy, hide, location-change and cloak hooks");
            hookApp.UpdateTrackedCoveringWindowHook(targetA.handle);
            Expect(hookApp.coveringWindowHooks_[2] == firstLocationHook,
                "re-tracking the same covering window keeps existing hooks without churn");
            hookApp.UpdateTrackedCoveringWindowHook(targetB.handle);
            Expect(hookApp.trackedCoveringWindow_ == targetB.handle &&
                hookApp.coveringWindowHooks_[0] && hookApp.coveringWindowHooks_[1] &&
                hookApp.coveringWindowHooks_[2] && hookApp.coveringWindowHooks_[3],
                "switching to another covering window retargets the hooks cleanly");
            DestroyWindow(targetB.handle);
            targetB.handle = nullptr;
            hookApp.UpdateTrackedCoveringWindowHook(hookApp.trackedCoveringWindow_);
            Expect(!hookApp.trackedCoveringWindow_ && !hookApp.coveringWindowHooks_[0] &&
                !hookApp.coveringWindowHooks_[1] && !hookApp.coveringWindowHooks_[2] && !hookApp.coveringWindowHooks_[3],
                "destroying a tracked covering window unhooks and clears tracked state");
            hookApp.controller_ = nullptr;
            hookApp.winEventHooksActive_ = false;
        }

        // MP4 keyframe index lookup (stts + stss) for fast cover-release recovery without mid-GOP burst decode.
        {
            auto appendBE32 = [](std::vector<unsigned char>& out, uint32_t v) {
                out.push_back(static_cast<unsigned char>((v >> 24) & 0xFF));
                out.push_back(static_cast<unsigned char>((v >> 16) & 0xFF));
                out.push_back(static_cast<unsigned char>((v >> 8) & 0xFF));
                out.push_back(static_cast<unsigned char>(v & 0xFF));
            };
            auto makeBox = [&](const char type[4], const std::vector<unsigned char>& payload) {
                std::vector<unsigned char> box;
                appendBE32(box, static_cast<uint32_t>(8 + payload.size()));
                box.insert(box.end(), type, type + 4);
                box.insert(box.end(), payload.begin(), payload.end());
                return box;
            };
            std::vector<unsigned char> mdhdPayload(24, 0);
            mdhdPayload[12] = 0; mdhdPayload[13] = 0; mdhdPayload[14] = 0xEA; mdhdPayload[15] = 0x60; // timescale = 60000
            std::vector<unsigned char> hdlrPayload(16, 0);
            hdlrPayload[8] = 'v'; hdlrPayload[9] = 'i'; hdlrPayload[10] = 'd'; hdlrPayload[11] = 'e';
            std::vector<unsigned char> sttsPayload(4, 0);
            appendBE32(sttsPayload, 1); appendBE32(sttsPayload, 2000); appendBE32(sttsPayload, 1000); // 60 fps, 33.33s
            std::vector<unsigned char> stssPayload(4, 0);
            appendBE32(stssPayload, 4);
            appendBE32(stssPayload, 1); appendBE32(stssPayload, 251); appendBE32(stssPayload, 501); appendBE32(stssPayload, 751);
            std::vector<unsigned char> stblContent;
            for (const auto& b : {makeBox("stts", sttsPayload), makeBox("stss", stssPayload)})
                stblContent.insert(stblContent.end(), b.begin(), b.end());
            auto minf = makeBox("minf", makeBox("stbl", stblContent));
            std::vector<unsigned char> mdiaContent;
            for (const auto& b : {makeBox("mdhd", mdhdPayload), makeBox("hdlr", hdlrPayload), minf})
                mdiaContent.insert(mdiaContent.end(), b.begin(), b.end());
            auto moov = makeBox("moov", makeBox("trak", makeBox("mdia", mdiaContent)));
            auto ftyp = makeBox("ftyp", {'i', 's', 'o', 'm', 0, 0, 0, 0});
            const auto synthMp4 = data / L"keyframe-index-test.mp4";
            {
                std::ofstream out(synthMp4, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(ftyp.data()), static_cast<std::streamsize>(ftyp.size()));
                out.write(reinterpret_cast<const char*>(moov.data()), static_cast<std::streamsize>(moov.size()));
            }
            const auto kf0 = FindNearestMp4Keyframe(synthMp4, 0.5, 33.33);
            const auto kf1 = FindNearestMp4Keyframe(synthMp4, 4.0, 33.33);
            const auto kf2 = FindNearestMp4Keyframe(synthMp4, 10.0, 33.33);
            const auto kf3 = FindNearestMp4Keyframe(synthMp4, 12.4, 33.33);
            Expect(kf0 && std::abs(*kf0 - 0.0) < 0.001 &&
                kf1 && std::abs(*kf1 - (250.0 / 60.0)) < 0.001 &&
                kf2 && std::abs(*kf2 - (500.0 / 60.0)) < 0.001 &&
                kf3 && std::abs(*kf3 - (750.0 / 60.0)) < 0.001,
                "MP4 keyframe lookup snaps mid-GOP timestamps to the nearest sync sample");
            const auto badMp4 = data / L"corrupt.mp4";
            { std::ofstream out(badMp4, std::ios::binary | std::ios::trunc); out << "not-an-mp4"; }
            Expect(!FindNearestMp4Keyframe(badMp4, 5.0, 30.0).has_value() &&
                !FindNearestMp4Keyframe(data / L"other.mkv", 5.0, 30.0).has_value(),
                "MP4 keyframe lookup safely falls back on non-MP4 or malformed files");
        }

        Expect(!app.Controller() && !app.Wallpaper() && !app.VideoPlayer().IsReady(), "verification never creates desktop windows or starts playback");
    } catch (const Failure& error) {
        report << "FAIL " << Utf8(error.message + L" " + Hex(error.code)) << '\n'; failed = true;
    } catch (const std::exception& error) {
        report << "FAIL " << error.what() << '\n'; failed = true;
    }
    report << (failed ? "RESULT FAIL\n" : "RESULT PASS\n");
    report.flush();
    return failed || !report ? 1 : 0;
}
namespace {
struct AudioSessionCounts {
    UINT active{};
    UINT inactive{};
    bool hasRenderEndpoint{};
};
AudioSessionCounts CountProcessAudioSessions(DWORD targetPid) {
    AudioSessionCounts counts;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))))
        return counts;
    ComPtr<IMMDeviceCollection> devices;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)) || !devices)
        return counts;
    UINT deviceCount = 0;
    if (FAILED(devices->GetCount(&deviceCount)) || deviceCount == 0)
        return counts;
    counts.hasRenderEndpoint = true;
    for (UINT d = 0; d < deviceCount; ++d) {
        ComPtr<IMMDevice> device;
        if (FAILED(devices->Item(d, &device)) || !device) continue;
        ComPtr<IAudioSessionManager2> manager;
        if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(manager.GetAddressOf()))) || !manager) continue;
        ComPtr<IAudioSessionEnumerator> sessions;
        if (FAILED(manager->GetSessionEnumerator(&sessions)) || !sessions) continue;
        int sessionCount = 0;
        if (FAILED(sessions->GetCount(&sessionCount))) continue;
        for (int s = 0; s < sessionCount; ++s) {
            ComPtr<IAudioSessionControl> control;
            if (FAILED(sessions->GetSession(s, &control)) || !control) continue;
            AudioSessionState state{};
            if (FAILED(control->GetState(&state)) || state == AudioSessionStateExpired) continue;
            ComPtr<IAudioSessionControl2> control2;
            if (FAILED(control.As(&control2)) || !control2) continue;
            DWORD pid = 0;
            if (SUCCEEDED(control2->GetProcessId(&pid)) && pid == targetPid) {
                if (state == AudioSessionStateActive) ++counts.active;
                else if (state == AudioSessionStateInactive) ++counts.inactive;
            }
        }
    }
    return counts;
}
}
int RunAudioTest(const fs::path& video, const fs::path& directory) {
    fs::create_directories(directory);
    std::ofstream report(directory / L"audio-test.txt", std::ios::trunc);
    if (!report) return 1;
    bool failed{};
    const auto Expect = [&](bool condition, const char* name) {
        report << (condition ? "PASS " : "FAIL ") << name << '\n';
        report.flush();
        if (!condition) failed = true;
    };
    try {
        struct HiddenHost {
            HWND handle = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"",
                WS_POPUP, 0, 0, 320, 180, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            ~HiddenHost() { if (handle) DestroyWindow(handle); }
        } host;
        CheckWin(host.handle != nullptr, L"创建音频测试宿主窗口失败");
        const auto data = fs::absolute(directory / (L"audio-data-" + std::to_wstring(GetCurrentProcessId()) +
            L"-" + std::to_wstring(GetTickCount64())));
        const auto input = fs::absolute(video);
        App app(Options{.testSession = true, .dataDirectory = data});
        app.RegisterClasses();
        app.controller_ = CreateWindowExW(WS_EX_TOOLWINDOW, L"Wallpaper.Controller.UITest", L"", WS_POPUP,
            0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), &app);
        CheckWin(app.controller_ != nullptr, L"创建音频测试控制窗口失败");
        const DesktopTarget desktop{host.handle, host.handle, RECT{0, 0, 320, 180}, false};
        app.settings_.videos = {input};
        app.settings_.pauseFullscreen = false;
        app.settings_.SetPreferences(input, {true, 100, FitMode::Fill});
        const DWORD selfPid = GetCurrentProcessId();

        const auto pump = [&](const std::function<bool()>& done, ULONGLONG timeoutMs) {
            const auto deadline = GetTickCount64() + timeoutMs;
            while (GetTickCount64() < deadline) {
                MSG msg{};
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                if (done()) return true;
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 25, QS_ALLINPUT);
            }
            return done();
        };

        // 1. Muted (volume 100) => zero audio pipeline, zero active WASAPI render streams, NV12 fit modes.
        Expect(app.ApplyWallpaper(input, &desktop), "start muted AAC video");
        Expect(pump([&] { return app.player_->IsReady() && app.player_->Time() > 0.15; }, 8000),
            "muted AAC video plays video frames without audio module");
        const bool nv12Active = app.player_->UsesNv12Output();
        report << "INFO video_output_format=" << (nv12Active ? "NV12" : "B8G8R8A8_UNORM") << '\n';
        for (const auto fit : {FitMode::Fit, FitMode::Stretch, FitMode::Fill}) app.player_->SetFit(fit);
        Expect(app.player_->IsReady() && app.LastError().empty(),
            "all fit modes apply cleanly on active video output format");
        const auto mutedCounts = CountProcessAudioSessions(selfPid);
        report << "INFO render_endpoint=" << (mutedCounts.hasRenderEndpoint ? 1 : 0)
            << " muted_active=" << mutedCounts.active << " muted_inactive=" << mutedCounts.inactive << '\n';
        Expect(!app.player_->HasAudioPipeline() && !app.player_->EngineHasAudio(),
            "muted video strips the audio stream and disables audio pipeline");
        if (mutedCounts.hasRenderEndpoint)
            Expect(mutedCounts.active == 0, "muted video has zero active WASAPI render streams");
        else report << "SKIP no active audio render endpoint\n";

        // 2. Unmuted with volume == 0 => zero audio pipeline, zero active WASAPI render streams.
        app.Stop();
        app.settings_.videos = {input};
        app.settings_.SetPreferences(input, {false, 0, FitMode::Fill});
        Expect(app.ApplyWallpaper(input, &desktop), "start volume-0 AAC video");
        Expect(pump([&] { return app.player_->IsReady() && app.player_->Time() > 0.15; }, 8000),
            "volume-0 AAC video plays video frames without audio module");
        const auto zeroCounts = CountProcessAudioSessions(selfPid);
        report << "INFO vol_zero_active=" << zeroCounts.active << " vol_zero_inactive=" << zeroCounts.inactive << '\n';
        Expect(!app.player_->HasAudioPipeline() && !app.player_->EngineHasAudio(),
            "volume-0 video strips the audio stream and disables audio pipeline");
        if (zeroCounts.hasRenderEndpoint)
            Expect(zeroCounts.active == 0, "volume-0 video has zero active WASAPI render streams");

        // 3. Runtime volume 0 -> 60 => seamlessly enables audio pipeline and activates WASAPI render stream.
        app.ReceiveCommand(L"video-volume\n" + input.wstring() + L"\n60");
        Expect(pump([&] { return !app.audioReloading_ && !app.HasRetainedWallpaper() && app.player_->IsReady() && app.player_->HasAudioPipeline(); }, 8000),
            "raising volume from 0 to 60 reloads with audio pipeline enabled");
        pump([&] { return app.player_->Time() > 0.15; }, 2000);
        pump([] { return false; }, 250);
        Expect(app.player_->EngineHasAudio() && app.player_->Volume() == 60 &&
            std::abs(app.player_->engine_->GetVolume() - 0.6) < 0.02,
            "audio-enabled player reports audio track and 60% volume");
        const auto vol60Counts = CountProcessAudioSessions(selfPid);
        report << "INFO vol_60_active=" << vol60Counts.active << " vol_60_inactive=" << vol60Counts.inactive << '\n';
        if (vol60Counts.hasRenderEndpoint)
            Expect(vol60Counts.active >= 1, "audio-enabled playback activates a WASAPI render stream");

        // 4. Runtime volume 60 -> 25 => updates in-place without rebuilding engine.
        const UINT genBefore = app.generation_;
        app.ReceiveCommand(L"video-volume\n" + input.wstring() + L"\n25");
        Expect(app.generation_ == genBefore && !app.audioReloading_ &&
            std::abs(app.player_->engine_->GetVolume() - 0.25) < 0.02,
            "changing non-zero volume updates gain in place without rebuilding player");

        // 4b. Playback speed applies natively via Media Foundation without rebuilding engine.
        app.ReceiveCommand(L"video-speed\n" + input.wstring() + L"\n150");
        Expect(app.generation_ == genBefore && app.player_->Speed() == 150 &&
            std::abs(app.player_->engine_->GetPlaybackRate() - 1.5) < 0.05 &&
            std::abs(app.player_->engine_->GetDefaultPlaybackRate() - 1.5) < 0.05,
            "per-video playback speed applies natively in place");
        app.ReceiveCommand(L"video-speed\n" + input.wstring() + L"\n100");
        app.player_->SetSpeed(100);
        Expect(app.player_->MatchesPrimaryAdapter(),
            "hardware video device matches the primary monitor adapter");

        // 4c. Auto-mute when another app plays audio mutes and restores in place without engine reload.
        app.settings_.muteOnOtherAudio = true;
        app.testOtherAudioActive_ = true;
        app.RefreshPolicy();
        Expect(app.generation_ == genBefore && app.otherAudioMuted_ && app.player_->IsMuted() &&
            app.player_->HasAudioPipeline(),
            "other-app audio auto-mutes active wallpaper in place without rebuilding engine");
        app.testOtherAudioActive_ = false;
        app.RefreshPolicy();
        Expect(app.generation_ == genBefore && !app.otherAudioMuted_ && !app.player_->IsMuted(),
            "audio automatically restores when other-app audio stops");
        app.ReceiveCommand(L"mute-other-audio\n0");
        app.testOtherAudioActive_ = true;
        app.RefreshPolicy();
        Expect(!app.otherAudioMuted_ && !app.player_->IsMuted(),
            "disabling mute-other-audio prevents auto-muting");
        app.testOtherAudioActive_ = false;
        app.ReceiveCommand(L"mute-other-audio\n1");

        // 4d. Opening an unmuted video while another app plays audio starts muted immediately (no 1-second leak).
        app.testOtherAudioActive_ = true;
        app.Stop(false);
        app.OpenWallpaperOn(desktop, 0.0);
        Expect(pump([&] { return app.player_->IsReady(); }, 8000) && app.otherAudioMuted_ && app.player_->IsMuted(),
            "opening an unmuted video while another app plays audio starts muted without leaking audio");
        app.testOtherAudioActive_ = false;
        app.RefreshPolicy();
        Expect(!app.otherAudioMuted_ && !app.player_->IsMuted(),
            "unmutes cleanly once the pre-existing external audio stops");

        // 4e. Seeking to saved timestamp resumes playback near that position (used after resource release).
        pump([&] { return app.player_->Time() > 0.6; }, 3000);
        const double savedPos = app.player_->Time();
        app.Stop(false);
        app.OpenWallpaperOn(desktop, savedPos);
        Expect(!app.player_->HasSurfacePresented(),
            "new player with saved resume timestamp does not commit an empty surface before first frame");
        Expect(pump([&] { return app.player_->IsReady() && app.player_->HasSurfacePresented() &&
            app.player_->Time() >= savedPos - 0.25; }, 8000),
            "reopening with a saved resume timestamp seeks near the prior playback position and presents the decoded surface");
        app.Stop(false);
        app.OpenWallpaperOn(desktop, savedPos, true);
        Expect(pump([&] { return app.player_->IsReady() && app.player_->HasSurfacePresented() &&
            app.player_->Time() > 0.05; }, 8000),
            "reopening with keyframe-snapped resume opens cleanly and presents the decoded surface");

        // 5. Runtime volume 25 -> 0 => shuts down audio pipeline and drops active WASAPI streams to 0.
        app.ReceiveCommand(L"video-volume\n" + input.wstring() + L"\n0");
        Expect(pump([&] { return !app.audioReloading_ && !app.HasRetainedWallpaper() && app.player_->IsReady() && !app.player_->HasAudioPipeline(); }, 8000),
            "setting volume to 0 reloads and shuts down audio pipeline");
        pump([] { return false; }, 250);
        const auto backZeroCounts = CountProcessAudioSessions(selfPid);
        report << "INFO back_zero_active=" << backZeroCounts.active << " back_zero_inactive=" << backZeroCounts.inactive << '\n';
        Expect(!app.player_->EngineHasAudio(), "volume-0 reload removes audio track from engine");
        if (backZeroCounts.hasRenderEndpoint)
            Expect(backZeroCounts.active == 0, "returning volume to 0 leaves zero active WASAPI render streams");

        // 6. Runtime volume 0 -> 80 then mute => shuts down audio pipeline and drops active WASAPI streams to 0.
        app.ReceiveCommand(L"video-volume\n" + input.wstring() + L"\n80");
        Expect(pump([&] { return !app.audioReloading_ && !app.HasRetainedWallpaper() && app.player_->IsReady() && app.player_->HasAudioPipeline(); }, 8000),
            "raising volume back to 80 enables audio pipeline");
        app.ReceiveCommand(L"video-mute\n" + input.wstring() + L"\n1");
        Expect(pump([&] { return !app.audioReloading_ && !app.HasRetainedWallpaper() && app.player_->IsReady() && !app.player_->HasAudioPipeline(); }, 8000),
            "muting active audio video reloads and shuts down audio pipeline");
        pump([] { return false; }, 250);
        const auto backMutedCounts = CountProcessAudioSessions(selfPid);
        report << "INFO back_muted_active=" << backMutedCounts.active << " back_muted_inactive=" << backMutedCounts.inactive << '\n';
        Expect(!app.player_->EngineHasAudio(), "mute reload removes audio track from engine");
        if (backMutedCounts.hasRenderEndpoint)
            Expect(backMutedCounts.active == 0, "muting leaves zero active WASAPI render streams");

        // 7. Paused audio toggle preserves paused state across seamless audio reload.
        app.ReceiveCommand(L"pause");
        app.ReceiveCommand(L"video-mute\n" + input.wstring() + L"\n0");
        Expect(pump([&] { return !app.audioReloading_ && !app.HasRetainedWallpaper() && app.player_->IsReady() &&
            app.player_->HasSurfacePresented() && app.player_->HasAudioPipeline(); }, 8000) &&
            app.player_->IsPaused(),
            "enabling audio while paused reloads seamlessly, presents the frame and preserves pause");
        app.ReceiveCommand(L"video-volume\n" + input.wstring() + L"\n0");
        Expect(pump([&] { return !app.audioReloading_ && !app.HasRetainedWallpaper() && app.player_->IsReady() &&
            app.player_->HasSurfacePresented() && !app.player_->HasAudioPipeline(); }, 8000) &&
            app.player_->IsPaused() && !app.player_->EngineHasAudio(),
            "setting volume to 0 while paused shuts down audio module, presents the frame and preserves pause");
        pump([] { return false; }, 250);
        const auto pausedZeroCounts = CountProcessAudioSessions(selfPid);
        report << "INFO paused_zero_active=" << pausedZeroCounts.active << " paused_zero_inactive=" << pausedZeroCounts.inactive << '\n';
        if (pausedZeroCounts.hasRenderEndpoint)
            Expect(pausedZeroCounts.active == 0, "paused volume-0 reload leaves zero active WASAPI render streams");

        Expect(!IsWindowVisible(host.handle) && app.LastError().empty(),
            "audio test completes silently with no errors");
        app.Stop();
    } catch (const Failure& error) {
        report << "FAIL " << Utf8(error.message + L" " + Hex(error.code)) << '\n';
        failed = true;
    } catch (const std::exception& error) {
        report << "FAIL " << error.what() << '\n';
        failed = true;
    }
    report << (failed ? "RESULT FAIL\n" : "RESULT PASS\n");
    report.flush();
    return failed || !report ? 1 : 0;
}
void SmokeTest::Expect(bool condition, const char* name) {
    report_ << (condition ? "PASS " : "FAIL ") << name << '\n';
    report_.flush();
    if (!condition) failed_ = true;
}
void SmokeTest::Fail(const Failure& error) {
    report_ << "FAIL " << Utf8(error.message + L" " + Hex(error.code)) << '\n';
    failed_ = true;
    Finish();
}
void SmokeTest::LaunchProbe(bool maximized) {
    if (fullscreen_) { PostMessageW(fullscreen_, WM_CLOSE, 0, 0); fullscreen_ = nullptr; }
    if (probeProcess_) { CloseHandle(probeProcess_); probeProcess_ = nullptr; }
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    auto command = L"\"" + ExePath().wstring() + (maximized ? L"\" --maximized-probe" : L"\" --fullscreen-probe");
    CheckWin(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process),
        L"启动窗口暂停测试失败");
    probeProcess_ = process.hProcess; CloseHandle(process.hThread);
    AllowSetForegroundWindow(process.dwProcessId);
}
void SmokeTest::LaunchCoverageProbe() {
    if (fullscreen_) { PostMessageW(fullscreen_, WM_CLOSE, 0, 0); fullscreen_ = nullptr; }
    if (probeProcess_) { CloseHandle(probeProcess_); probeProcess_ = nullptr; }
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    auto command = L"\"" + ExePath().wstring() + L"\" --coverage-probe " + std::to_wstring(static_cast<int>(coverageMode_));
    CheckWin(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process),
        L"启动全屏模式验证失败");
    probeProcess_ = process.hProcess; CloseHandle(process.hThread);
    AllowSetForegroundWindow(process.dwProcessId);
    report_ << "Fullscreen mode: " << Utf8(CoverageProbeName(coverageMode_)) << '\n'; report_.flush();
}
void SmokeTest::Finish() {
    if (desktopToggled_) { ToggleDesktop(); desktopToggled_ = false; }
    if (fullscreen_) PostMessageW(fullscreen_, WM_CLOSE, 0, 0);
    if (probeProcess_) { CloseHandle(probeProcess_); probeProcess_ = nullptr; }
    if (!app_.lastError_.empty()) report_ << "Last error: " << Utf8(app_.lastError_) << '\n';
    report_ << (failed_ ? "RESULT FAIL\n" : "RESULT PASS\n"); report_.flush();
    app_.Stop();
    SetThreadExecutionState(ES_CONTINUOUS);
    if (originalForeground_ && IsWindow(originalForeground_)) SetForegroundWindow(originalForeground_);
    PostQuitMessage(failed_ ? 1 : 0);
    stage_ = 99;
}
void SmokeTest::Tick() {
    if (stage_ == 99) return;
    const ULONGLONG now = GetTickCount64(), elapsed = now - stageTime_;
    if (now - started_ > 150000) { Expect(false, "integration test completed before timeout"); Finish(); return; }
    auto& player = *app_.player_;
    const auto resourcesReleased = [&]() {
        return !app_.wallpaper_ && !player.IsReady() && !player.engine_ && !player.extended_ &&
            !player.notify_ && !player.device_ && !player.manager_ && !player.composition_ &&
            !player.target_ && !player.visual_ && !player.surface_ && !player.surfaceHandle_;
    };
    switch (stage_) {
    case 0:
        if (!app_.lastError_.empty()) { Expect(false, "video opens successfully"); Finish(); return; }
        if (!player.IsReady() || !app_.pendingVideo_.empty()) return;
        if (app_.policy_.displayOff) {
            report_ << "NOTE Session display initially reported off; simulating an on notification for playback tests.\n";
            DisplayNotification(app_.controller_, 1);
        }
        Expect(player.Width() == 1920 && player.Height() == 1080, "1080p video metadata loaded");
        Expect(player.IsMuted() && player.Loops(), "silent looping enabled");
        Expect((GetWindowLongPtrW(app_.wallpaper_, GWL_STYLE) & WS_CHILD) != 0 &&
            (WindowClass(GetParent(app_.wallpaper_)) == L"Progman" ||
             WindowClass(GetParent(app_.wallpaper_)) == L"WorkerW"), "video window attached to shell desktop");
        {
            const auto shell = FindDesktop();
            HWND list = FindWindowExW(shell.icons, nullptr, L"SysListView32", nullptr);
            const LRESULT items = list ? SendMessageW(list, LVM_GETITEMCOUNT, 0, 0) : -1;
            report_ << "Desktop: modern=" << shell.modern << ", iconsVisible=" << IsWindowVisible(shell.icons)
                << ", listVisible=" << (list && IsWindowVisible(list)) << ", itemCount=" << items << '\n';
            for (HWND child = GetWindow(shell.parent, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
                report_ << "Desktop child: " << Utf8(WindowClass(child)) << ", visible=" << IsWindowVisible(child) << '\n';
            }
            if (GetParent(shell.icons) == GetParent(app_.wallpaper_)) {
                bool iconsSeen = false, behind = false;
                for (HWND child = GetWindow(shell.parent, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
                    if (child == shell.icons) iconsSeen = true;
                    if (child == app_.wallpaper_) behind = iconsSeen;
                }
                Expect(behind, "wallpaper z-order remains behind desktop icons");
                HWND worker = FindWindowExW(shell.parent, nullptr, L"WorkerW", nullptr);
                bool videoSeen = false, above = false;
                for (HWND child = GetWindow(shell.parent, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
                    if (child == app_.wallpaper_) videoSeen = true;
                    if (child == worker) above = videoSeen;
                }
                Expect(above, "wallpaper stays above static wallpaper worker");
            }
        }
        report_ << "Adapter: " << Utf8(player.AdapterName()) << '\n';
        app_.PublishStatus();
        Expect(IsFile(app_.dataDirectory_ / L"status.json"), "native status snapshot is available to WinUI client");
        {
            const auto window = app_.wallpaper_;
            SendMessageW(app_.controller_, MsgWallpaperLost, app_.generation_ - 1, 0);
            Expect(app_.wallpaper_ == window && player.IsReady() && app_.desktopRecovery_ == App::DesktopRecovery::None,
                "a stale wallpaper-destroy notification cannot stop the current player");
        }
        timeBefore_ = player.Time(); stage_ = 1; stageTime_ = now; break;
    case 1:
        if (elapsed < 1500) return;
        Expect(player.Time() > timeBefore_ + 0.5, "video timeline advances");
        app_.Command(IdPause); stage_ = 2; stageTime_ = now; break;
    case 2:
        if (elapsed < 600) return;
        timeBefore_ = player.Time(); stage_ = 3; stageTime_ = now; break;
    case 3:
        if (elapsed < 1000) return;
        Expect(player.IsPaused() && std::abs(player.Time() - timeBefore_) < 0.1, "manual pause stops timeline");
        SendMessageW(app_.controller_, WM_WTSSESSION_CHANGE, WTS_SESSION_LOCK, 0);
        SendMessageW(app_.controller_, MsgResume, 0, 0);
        Expect(player.IsPaused(), "resume remains paused while session lock notification is active");
        SendMessageW(app_.controller_, WM_WTSSESSION_CHANGE, WTS_SESSION_UNLOCK, 0);
        Expect(!player.IsPaused(), "unlock notification resumes eligible video");
        DisplayNotification(app_.controller_, 0);
        Expect(player.IsPaused(), "display-off notification pauses playback");
        DisplayNotification(app_.controller_, 1);
        Expect(!player.IsPaused(), "display-on notification resumes playback");
        SendMessageW(app_.controller_, WM_POWERBROADCAST, PBT_APMSUSPEND, 0);
        Expect(player.IsPaused(), "suspend notification pauses playback");
        SendMessageW(app_.controller_, WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0);
        Expect(!player.IsPaused(), "resume notification restores playback");
        for (auto fit : {FitMode::Fit, FitMode::Stretch, FitMode::Fill}) player.SetFit(fit);
        Expect(player.IsReady(), "all video sizing modes apply without renderer failure");
        ToggleDesktop(); desktopToggled_ = true;
        app_.settings_.pauseFullscreen = true;
        app_.RefreshPolicy();
        LaunchProbe(false);
        stage_ = 4; stageTime_ = now; break;
    case 4:
        if (elapsed < 1500) return;
        fullscreen_ = FindWindowW(L"Wallpaper.Test.Fullscreen", nullptr);
        if (fullscreen_) {
            SetForegroundWindow(fullscreen_);
            SetWindowPos(fullscreen_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            SetCursorPos(100, 100);
            INPUT click[2]{}; click[0].type = click[1].type = INPUT_MOUSE;
            click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN; click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
            SendInput(2, click, sizeof(INPUT));
            SetCursorPos(originalCursor_.x, originalCursor_.y);
            SetWindowPos(fullscreen_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        app_.RefreshPolicy();
        Expect(fullscreen_ && CoversPrimaryMonitor(fullscreen_, GetCurrentProcessId()), "external fullscreen window covers primary monitor");
        if (GetForegroundWindow() == fullscreen_) {
            Expect(IsFullscreenOnPrimary(GetCurrentProcessId()) && player.IsPaused(), "foreground fullscreen application triggers automatic pause");
        } else {
            report_ << "SKIP Foreground activation blocked by Windows; automatic foreground transition requires interactive verification.\n";
        }
        app_.ReceiveCommand(L"coverage\n2");
        Expect(app_.autoUnloaded_ && resourcesReleased() && !app_.settings_.active.empty(),
            "fullscreen release shuts down the media engine, device, composition and wallpaper while retaining selection");
        {
            const auto selected = Settings::Load(app_.dataDirectory_);
            Expect(selected.pauseFullscreen && selected.releaseOnCover, "resource release choice is persisted");
        }
        app_.ReceiveCommand(L"coverage\n1");
        Expect(!app_.autoUnloaded_ && app_.wallpaper_, "switching from release to pause reloads the covered wallpaper");
        if (fullscreen_) { PostMessageW(fullscreen_, WM_CLOSE, 0, 0); fullscreen_ = nullptr; }
        stage_ = 5; stageTime_ = now; break;
    case 5:
        if (elapsed < 1200) return;
        if (!player.IsReady() && elapsed < 12000) return;
        app_.RefreshPolicy();
        Expect(!player.IsPaused(), "leaving fullscreen resumes playback");
        Expect(!app_.Library() && player.IsReady(), "native playback continues without a management window");
        LaunchProbe(true);
        stage_ = 10; stageTime_ = now; break;
    case 10:
        if (elapsed < 1500) return;
        fullscreen_ = FindWindowW(L"Wallpaper.Test.Maximized", nullptr);
        if (!fullscreen_) { Expect(false, "maximized probe opens"); Finish(); return; }
        app_.RefreshPolicy();
        Expect(IsZoomed(fullscreen_) && GetWindowCoverage(fullscreen_, GetCurrentProcessId()) != DesktopCoverage::None,
            "ordinary maximized window covers the primary work area");
        Expect(player.IsPaused(), "visible maximized window automatically pauses video");
        stage_ = 11; stageTime_ = now; break;
    case 11:
        if (elapsed < 700) return;
        timeBefore_ = player.Time();
        stage_ = 12; stageTime_ = now; break;
    case 12:
        if (elapsed < 1500) return;
        Expect(player.IsPaused() && std::abs(player.Time() - timeBefore_) < 0.1,
            "maximized window pause freezes the media timeline");
        app_.settings_.pauseFullscreen = false; app_.RefreshPolicy();
        Expect(!player.IsPaused(), "disabling automatic pause permits playback under a maximized window");
        app_.settings_.pauseFullscreen = true; app_.RefreshPolicy();
        ShowWindow(fullscreen_, SW_MINIMIZE);
        stage_ = 13; stageTime_ = now; break;
    case 13:
        if (elapsed < 1200) return;
        app_.RefreshPolicy();
        Expect(GetWindowCoverage(fullscreen_, GetCurrentProcessId()) == DesktopCoverage::None && !player.IsPaused(),
            "minimizing the covering window resumes playback");
        ShowWindow(fullscreen_, SW_SHOWMAXIMIZED);
        stage_ = 14; stageTime_ = now; break;
    case 14:
        if (elapsed < 1200) return;
        app_.RefreshPolicy();
        Expect(player.IsPaused(), "maximizing the window again pauses playback");
        app_.Command(IdPause);
        ShowWindow(fullscreen_, SW_RESTORE);
        stage_ = 15; stageTime_ = now; break;
    case 15:
        if (elapsed < 1200) return;
        app_.RefreshPolicy();
        Expect(GetWindowCoverage(fullscreen_, GetCurrentProcessId()) == DesktopCoverage::None,
            "restored partial window does not cover the desktop");
        Expect(player.IsPaused() && app_.policy_.manual, "ending coverage preserves an earlier manual pause");
        app_.Command(IdPause);
        Expect(!player.IsPaused(), "manual resume plays video after restoring the window");
        ShowWindow(fullscreen_, SW_HIDE);
        Expect(GetWindowCoverage(fullscreen_, GetCurrentProcessId()) == DesktopCoverage::None,
            "hidden windows do not trigger automatic pause");
        SetWindowLongPtrW(fullscreen_, GWL_EXSTYLE, GetWindowLongPtrW(fullscreen_, GWL_EXSTYLE) | WS_EX_LAYERED);
        CheckWin(SetLayeredWindowAttributes(fullscreen_, 0, 0, LWA_ALPHA), L"设置透明测试窗口失败");
        ShowWindow(fullscreen_, SW_SHOWMAXIMIZED);
        stage_ = 16; stageTime_ = now; break;
    case 16:
        if (elapsed < 1200) return;
        app_.RefreshPolicy();
        Expect(IsZoomed(fullscreen_) && GetWindowCoverage(fullscreen_, GetCurrentProcessId()) == DesktopCoverage::None &&
            !player.IsPaused(), "transparent maximized overlays do not pause the wallpaper");
        CheckWin(SetLayeredWindowAttributes(fullscreen_, 0, 255, LWA_ALPHA), L"还原测试窗口透明度失败");
        app_.ReceiveCommand(L"coverage\n2");
        Expect(app_.autoUnloaded_ && resourcesReleased(), "maximized coverage releases all playback resources");
        app_.PublishStatus();
        Expect(app_.Status().find(L"已停止并释放资源") != std::wstring::npos,
            "automatic resource release is reported distinctly from manual stop");
        stage_ = 17; stageTime_ = now; break;
    case 17:
        if (elapsed < 1200) return;
        app_.RefreshPolicy();
        Expect(app_.autoUnloaded_ && resourcesReleased(), "policy timer does not recreate resources while covered");
        SendMessageW(app_.controller_, app_.taskbarCreated_, 0, 0);
        Expect(app_.autoUnloaded_ && resourcesReleased() && app_.desktopRecovery_ == App::DesktopRecovery::None,
            "taskbar recreation keeps an automatically unloaded wallpaper released");
        app_.Apply(app_.settings_.active);
        Expect(app_.autoUnloaded_ && resourcesReleased(), "applying a video while covered avoids allocating a decoder or GPU device");
        app_.ReceiveCommand(L"pause");
        ShowWindow(fullscreen_, SW_MINIMIZE);
        stage_ = 18; stageTime_ = now; break;
    case 18:
        if (elapsed < 1200) return;
        app_.RefreshPolicy();
        Expect(app_.autoUnloaded_ && app_.policy_.manual && resourcesReleased(),
            "returning to the desktop preserves manual pause without reloading resources");
        SendMessageW(app_.controller_, WM_WTSSESSION_CHANGE, WTS_SESSION_LOCK, 0);
        app_.ReceiveCommand(L"resume");
        Expect(app_.autoUnloaded_ && resourcesReleased(), "manual resume does not reload resources while Windows remains locked");
        SendMessageW(app_.controller_, WM_WTSSESSION_CHANGE, WTS_SESSION_UNLOCK, 0);
        stage_ = 19; stageTime_ = now; break;
    case 19:
        if (!player.IsReady() && elapsed < 12000) return;
        Expect(player.IsReady() && !player.IsPaused() && !app_.autoUnloaded_ && app_.lastError_.empty(),
            "resuming on the desktop reloads and plays the released video");
        Expect(player.IsMuted() == app_.settings_.PreferencesFor(app_.PlaybackPath()).mute && player.Loops(), "automatic reload preserves per-wallpaper mute and loop preferences");
        ShowWindow(fullscreen_, SW_SHOWMAXIMIZED);
        stage_ = 20; stageTime_ = now; break;
    case 20:
        if (elapsed < 1200) return;
        app_.RefreshPolicy();
        Expect(app_.autoUnloaded_ && resourcesReleased(), "repeated coverage unloads the recreated player again");
        app_.ShowFailure(Failure(L"测试先前的加载失败", E_FAIL), false);
        ShowWindow(fullscreen_, SW_MINIMIZE);
        stage_ = 24; stageTime_ = now; break;
    case 24:
        if (!player.IsReady() && elapsed < 12000) return;
        Expect(player.IsReady() && !player.IsPaused() && !app_.autoUnloaded_ && app_.lastError_.empty(),
            "successful automatic reload clears an earlier playback error");
        ShowWindow(fullscreen_, SW_SHOWMAXIMIZED);
        stage_ = 25; stageTime_ = now; break;
    case 25:
        if (elapsed < 1200) return;
        app_.RefreshPolicy();
        Expect(app_.autoUnloaded_ && resourcesReleased(), "automatic reload can be followed by another resource release");
        app_.ReceiveCommand(L"coverage\n0");
        Expect(!app_.autoUnloaded_ && app_.wallpaper_, "continue playing reloads resources even while the window stays maximized");
        stage_ = 21; stageTime_ = now; break;
    case 21:
        if (!player.IsReady() && elapsed < 12000) return;
        Expect(player.IsReady() && !player.IsPaused(), "continue playing remains active under the covering window");
        app_.ReceiveCommand(L"coverage\n2");
        app_.ReceiveCommand(L"stop");
        Expect(resourcesReleased() && !app_.autoUnloaded_ && app_.settings_.active.empty(),
            "manual stop while unloaded clears the automatic restore selection");
        ShowWindow(fullscreen_, SW_MINIMIZE);
        stage_ = 22; stageTime_ = now; break;
    case 22:
        if (elapsed < 1200) return;
        app_.RefreshPolicy();
        Expect(resourcesReleased() && app_.settings_.active.empty(), "returning to the desktop does not undo manual stop");
        app_.ReceiveCommand(L"coverage\n0");
        app_.Apply(app_.options_.video);
        stage_ = 23; stageTime_ = now; break;
    case 23:
        if (!player.IsReady() && elapsed < 12000) return;
        Expect(player.IsReady() && !player.IsPaused(), "video can be applied again after manually stopping an unloaded wallpaper");
        ShowWindow(fullscreen_, SW_HIDE);
        PostMessageW(fullscreen_, WM_CLOSE, 0, 0); fullscreen_ = nullptr;
        app_.settings_.pauseFullscreen = false; app_.RefreshPolicy();
        report_ << "MEASUREMENT_START PID=" << GetCurrentProcessId() << '\n'; report_.flush();
        cpuBefore_ = ProcessCpu(); sampleBefore_ = now;
        stage_ = 6; stageTime_ = now; break;
    case 6:
        if (elapsed >= 1500 && !captured_) {
            captured_ = true;
            Capture(nullptr, directory_ / L"desktop.png");
            const auto hit = WindowFromPoint({GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2});
            report_ << "Desktop center input target: " << Utf8(WindowClass(hit)) << '\n';
            Expect(hit != app_.wallpaper_, "desktop receives pointer input above wallpaper");
            HDC screen = GetDC(nullptr);
            int colored{};
            for (int i = 1; i <= 5; ++i) {
                const COLORREF pixel = GetPixel(screen, GetSystemMetrics(SM_CXSCREEN) * i / 6, GetSystemMetrics(SM_CYSCREEN) / 3);
                if (pixel != CLR_INVALID && GetRValue(pixel) + GetGValue(pixel) + GetBValue(pixel) > 100) ++colored;
            }
            ReleaseDC(nullptr, screen);
            Expect(colored >= 3, "video color bars are visible on actual desktop capture");
        }
        if (elapsed < 10000) return;
        {
            PROCESS_MEMORY_COUNTERS_EX memory{};
            memory.cb = sizeof(memory);
            CheckWin(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory)), L"读取内存占用失败");
            const double cpu = static_cast<double>(ProcessCpu() - cpuBefore_) /
                (static_cast<double>(now - sampleBefore_) * 10000.0 * GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)) * 100.0;
            report_ << "Measurement: 1080p30 H.264, UI closed, 10 seconds\n"
                << "CPU percent (all logical CPUs): " << cpu << '\n'
                << "Working set MiB: " << static_cast<double>(memory.WorkingSetSize) / 1048576 << '\n'
                << "Private commit MiB: " << static_cast<double>(memory.PrivateUsage) / 1048576 << '\n';
        }
        Expect(player.IsReady() && !player.IsPaused(), "wallpaper keeps playing with UI closed");
        if (desktopToggled_) { ToggleDesktop(); desktopToggled_ = false; }
        Check(player.engine_->SetCurrentTime(player.Duration() - 0.5), L"测试循环定位失败");
        stage_ = 7; stageTime_ = now; break;
    case 7:
        if (elapsed < 1800) return;
        Expect(player.Time() < 3 && !player.IsPaused(), "video loops from end back to start");
        SendMessageW(app_.controller_, app_.taskbarCreated_, 0, 0);
        stage_ = 8; stageTime_ = now; break;
    case 8:
        if (elapsed < 3500) return;
        if (!player.IsReady() && elapsed < 12000) return;
        Expect(player.IsReady() && app_.lastError_.empty(), "taskbar recreation notification restores wallpaper");
        app_.PublishStatus();
        Expect(IsFile(app_.dataDirectory_ / L"status.json"), "status snapshot remains available after desktop recovery");
        {
            const auto paused = player.paused_;
            Check(player.engine_->Shutdown(), L"准备媒体设备失效测试失败");
            bool rejected{};
            try { player.SetPaused(!paused); } catch (const Failure&) { rejected = true; }
            Expect(rejected && player.paused_ == paused,
                "a failed media pause does not cache a successful transition");
        }
        app_.Stop();
        Expect(!app_.wallpaper_ && app_.settings_.active.empty(), "stop removes desktop video and clears restore state");
        {
            const auto bad = directory_ / L"invalid.mp4";
            std::ofstream out(bad, std::ios::binary); out << "this is not a video"; out.close();
            app_.Import({bad});
            Expect(!app_.wallpaper_, "importing into a populated library does not start playback");
            app_.Apply(bad);
        }
        stage_ = 9; stageTime_ = now; break;
    case 9:
        if (app_.lastError_.empty() && elapsed < 12000) return;
        Expect(!app_.lastError_.empty() && !app_.wallpaper_, "unsupported media reports error and releases wallpaper");
        ToggleDesktop(); desktopToggled_ = true;
        app_.ReceiveCommand(L"coverage\n2");
        app_.Apply(app_.options_.video);
        stage_ = 30; stageTime_ = now; break;
    case 30:
        if ((!player.IsReady() || app_.autoUnloaded_) && elapsed < 12000) return;
        Expect(player.IsReady() && !app_.autoUnloaded_, "fullscreen mode suite starts with desktop video playing");
        LaunchCoverageProbe();
        stage_ = 31; stageTime_ = now; break;
    case 31:
        if (elapsed < 800) return;
        {
            const auto className = std::wstring(L"Wallpaper.Test.Coverage.") + CoverageProbeName(coverageMode_);
            fullscreen_ = FindWindowW(className.c_str(), nullptr);
        }
        if (!fullscreen_ && elapsed < 6000) return;
        if (!fullscreen_) { Expect(false, "fullscreen mode probe opens"); Finish(); return; }
        SetWindowPos(fullscreen_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetForegroundWindow(fullscreen_);
        {
            RECT bounds{}; GetWindowRect(fullscreen_, &bounds);
            SetCursorPos(bounds.left + 200, bounds.top + 100);
            INPUT click[2]{}; click[0].type = click[1].type = INPUT_MOUSE;
            click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN; click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
            SendInput(2, click, sizeof(INPUT));
            SetCursorPos(originalCursor_.x, originalCursor_.y);
        }
        SetWindowPos(fullscreen_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        {
            DWORD_PTR result{};
            const bool entered = SendMessageTimeoutW(fullscreen_, MsgProbeEnter, 0, 0, SMTO_ABORTIFHUNG, 5000, &result) && result;
            Expect(entered, "D3D fullscreen mode probe enters requested mode");
            if (!entered) { Finish(); return; }
        }
        stage_ = 32; stageTime_ = now; break;
    case 32:
        if (elapsed < 1800) return;
        {
            DWORD_PTR flags{};
            const bool responsive = SendMessageTimeoutW(fullscreen_, MsgProbeState, 0, 0, SMTO_ABORTIFHUNG, 1000, &flags) != 0;
            QUERY_USER_NOTIFICATION_STATE notification{};
            const HRESULT queried = SHQueryUserNotificationState(&notification);
            report_ << "DXGI probe flags: " << flags << ", shell notification state: "
                << (SUCCEEDED(queried) ? static_cast<int>(notification) : -1) << '\n';
            Expect(responsive && (flags & ProbeReady) && (flags & ProbePresented) && !(flags & ProbeFailed),
                "fullscreen probe presents real Direct3D frames");
            if (coverageMode_ == CoverageProbeMode::Exclusive) {
                Expect((flags & ProbeExclusive) && !(flags & ProbeWindowed),
                    "DXGI GetFullscreenState confirms fullscreen on the primary output");
            } else {
                Expect((flags & ProbeWindowed) && !(flags & ProbeExclusive),
                    "windowed fullscreen probe remains a windowed DXGI swapchain");
            }
            if (coverageMode_ == CoverageProbeMode::Windowed || coverageMode_ == CoverageProbeMode::WorkArea)
                Expect(!IsZoomed(fullscreen_), "coverage does not require a maximized window flag");
        }
        Expect(GetDesktopCoverage(GetCurrentProcessId()) != DesktopCoverage::None,
            "fullscreen mode covers the primary desktop");
        Expect(app_.autoUnloaded_ && resourcesReleased(), "fullscreen mode automatically releases all wallpaper playback resources");
        stage_ = 33; stageTime_ = now; break;
    case 33:
        if (elapsed < 1000) return;
        Expect(app_.autoUnloaded_ && resourcesReleased(), "fullscreen mode keeps playback resources released across policy ticks");
        {
            DWORD_PTR result{};
            const bool left = SendMessageTimeoutW(fullscreen_, MsgProbeLeave, 0, 0, SMTO_ABORTIFHUNG, 5000, &result) && result;
            Expect(left, "fullscreen mode exits back to an ordinary window");
        }
        stage_ = 34; stageTime_ = now; break;
    case 34:
        if ((!player.IsReady() || app_.autoUnloaded_) && elapsed < 12000) return;
        Expect(player.IsReady() && !player.IsPaused() && !app_.autoUnloaded_ && app_.lastError_.empty(),
            "leaving fullscreen mode automatically reloads and resumes the selected video");
        if (fullscreen_) { PostMessageW(fullscreen_, WM_CLOSE, 0, 0); fullscreen_ = nullptr; }
        coverageMode_ = static_cast<CoverageProbeMode>(static_cast<int>(coverageMode_) + 1);
        if (coverageMode_ == CoverageProbeMode::Count) { Finish(); return; }
        stage_ = 30; stageTime_ = now; break;
    default: break;
    }
}
}
