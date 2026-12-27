#include "App.h"
#include "SmokeTest.h"
#include "CoverageProbe.h"
#include <shellapi.h>

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    using namespace qj;
    HANDLE mutex{};
    bool comStarted{};
    int exitCode = 1;
    Options options;
    try {
        int count{};
        auto args = CommandLineToArgvW(GetCommandLineW(), &count);
        if (!args) throw Failure(L"读取命令行失败", E_OUTOFMEMORY);
        std::vector<std::wstring> arguments;
        for (int i = 1; i < count; ++i) arguments.emplace_back(args[i]);
        LocalFree(args);
        UINT action = MsgShow;
        for (size_t i = 0; i < arguments.size(); ++i) {
            const auto& arg = arguments[i];
            if (arg == L"--fullscreen-probe") return RunFullscreenProbe();
            else if (arg == L"--startup-test" && i + 1 < arguments.size()) return RunStartupTest(fs::path(arguments[++i]));
            else if (arg == L"--paused-switch-test" && i + 2 < arguments.size())
                return RunPausedSwitchTest(fs::path(arguments[i + 1]), fs::path(arguments[i + 2]));
            else if (arg == L"--desktop-switch-test" && i + 3 < arguments.size())
                return RunDesktopSwitchTest(arguments[i + 1], arguments[i + 2], arguments[i + 3]);
            else if (arg == L"--settings-test" && i + 1 < arguments.size()) {
                Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), L"初始化后台测试失败");
                comStarted = true;
                const int result = RunSettingsTest(fs::path(arguments[++i]));
                ShutdownMediaFoundation();
                CoUninitialize();
                return result;
            }
            else if (arg == L"--audio-test" && i + 2 < arguments.size()) {
                Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), L"初始化音频测试失败");
                comStarted = true;
                const int result = RunAudioTest(fs::path(arguments[i + 1]), fs::path(arguments[i + 2]));
                ShutdownMediaFoundation();
                CoUninitialize();
                return result;
            }
            else if (arg == L"--maximized-probe") return RunMaximizedProbe();
            else if (arg == L"--coverage-probe" && i + 1 < arguments.size()) {
                const auto mode = std::stoi(arguments[++i]);
                if (mode < 0 || mode >= static_cast<int>(CoverageProbeMode::Count)) throw Failure(L"测试模式无效", E_INVALIDARG);
                return RunCoverageProbe(static_cast<CoverageProbeMode>(mode));
            }
            else if (arg == L"--capture-window" && i + 2 < arguments.size()) {
                Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), L"初始化截图失败");
                const auto pid = std::stoul(arguments[++i]);
                const auto output = fs::absolute(arguments[++i]);
                const int result = CaptureWindowForTest(pid, output);
                CoUninitialize(); return result;
            }
            else if (arg == L"--tray") options.tray = true;
            else if (arg == L"--background") options.background = true;
            else if (arg == L"--test-session") options.testSession = true;
            else if (arg == L"--data-dir" && i + 1 < arguments.size()) options.dataDirectory = fs::absolute(arguments[++i]);
            else if (arg == L"--quit") action = MsgQuit;
            else if (arg == L"--pause") action = MsgPause;
            else if (arg == L"--resume") action = MsgResume;
            else if (arg == L"--next") action = MsgNext;
            else if (arg == L"--smoke-test" && i + 1 < arguments.size()) {
                options.smoke = true; options.video = fs::absolute(arguments[++i]);
            } else if (arg == L"--output" && i + 1 < arguments.size()) options.reportDirectory = fs::absolute(arguments[++i]);
            else throw Failure(L"不支持的命令行参数：" + arg, E_INVALIDARG);
        }
        if (options.smoke && (options.reportDirectory.empty() || options.video.empty()))
            throw Failure(L"测试需要 --smoke-test 视频路径 --output 报告目录", E_INVALIDARG);
        if (!options.dataDirectory.empty() && !options.testSession) throw Failure(L"独立设置目录仅用于测试会话", E_INVALIDARG);
        if (!options.smoke) {
            mutex = CreateMutexW(nullptr, FALSE, options.testSession ? L"Local\\DynamicWallpaper.UITest" : CoreMutexName);
            if (!mutex) throw Failure(L"创建单实例锁失败", HRESULT_FROM_WIN32(GetLastError()));
            if (GetLastError() == ERROR_ALREADY_EXISTS) {
                if (options.tray && action == MsgShow) { CloseHandle(mutex); return 0; }
                HWND existing = FindWindowW(options.testSession ? L"Wallpaper.Controller.UITest" : ControllerClass, nullptr);
                if (!existing) throw Failure(L"程序正在启动，请稍后重试", HRESULT_FROM_WIN32(ERROR_BUSY));
                DWORD pid{}; GetWindowThreadProcessId(existing, &pid); AllowSetForegroundWindow(pid);
                if (!options.background || action != MsgShow) PostMessageW(existing, action, 0, 0);
                CloseHandle(mutex); return 0;
            }
            if (action != MsgShow) { CloseHandle(mutex); return 0; }
        }
        Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), L"初始化 Windows 组件失败");
        comStarted = true;
        { App app(std::move(options)); exitCode = app.Run(); }
    } catch (const Failure& error) {
        const auto message = error.message + L"\n" + Hex(error.code);
        if (options.tray) OutputDebugStringW(message.c_str());
        else MessageBoxW(nullptr, message.c_str(), AppName, MB_OK | MB_ICONERROR);
    } catch (const std::exception&) {
        constexpr wchar_t message[] = L"程序无法启动，请检查文件和设置目录。";
        if (options.tray) OutputDebugStringW(message);
        else MessageBoxW(nullptr, message, AppName, MB_OK | MB_ICONERROR);
    }
    ShutdownMediaFoundation();
    if (comStarted) CoUninitialize();
    if (mutex) CloseHandle(mutex);
    return exitCode;
}
