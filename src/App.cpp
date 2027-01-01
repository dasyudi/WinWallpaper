#include "App.h"
#include "SmokeTest.h"
#include "resource.h"
#include <commctrl.h>
#include <wtsapi32.h>
#include <powrprof.h>
#include <dbt.h>
#include <shlobj.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <strsafe.h>
#include <cmath>
#include <thread>
#include <utility>

namespace qj {
namespace {
constexpr UINT_PTR PolicyTimer = 1, TestTimer = 2, SlideshowTimer = 3;
constexpr ULONGLONG PlaybackLoadTimeout = 15000;
constexpr ULONGLONG DesktopRetryDelay = 3000;
constexpr UINT DesktopRecoveryAttempts = 3;
const HRESULT MissingWallpaper = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
HICON MakeIcon() {
    HICON icon{};
    Check(LoadIconMetric(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON), LIM_SMALL, &icon), L"加载应用图标失败");
    return icon;
}
void SetUxMenuTheme(AppTheme theme, bool flushOnly = false) {
    static HMODULE uxtheme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!uxtheme) return;
    using SetPreferredAppModeFn = int(WINAPI*)(int);
    using FlushMenuThemesFn = void(WINAPI*)();
    if (!flushOnly) {
        if (auto setMode = reinterpret_cast<SetPreferredAppModeFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(135)))) {
            // 1 = AllowDark (follow system), 2 = ForceDark, 3 = ForceLight
            const int mode = theme == AppTheme::Dark ? 2 : theme == AppTheme::Light ? 3 : 1;
            setMode(mode);
        }
    }
    if (auto flush = reinterpret_cast<FlushMenuThemesFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(136))))
        flush();
}
std::wstring TruncateText(std::wstring text, size_t maxLength) {
    if (text.size() <= maxLength) return text;
    if (maxLength <= 1) return L"…";
    text.resize(maxLength - 1);
    text.push_back(L'…');
    return text;
}
void CloseWallpaperWindow(HWND& window) {
    const auto handle = std::exchange(window, nullptr);
    if (handle && GetWindowThreadProcessId(handle, nullptr) == GetCurrentThreadId()) {
        SetWindowLongPtrW(handle, GWLP_USERDATA, 0);
        DestroyWindow(handle);
    }
}
std::atomic<HWND> g_winEventController{nullptr};
std::atomic<bool> g_coverageCheckPending{false};
std::atomic<HWND> g_trackedCoveringWindow{nullptr};

bool SameExecutableWindow(HWND window, const fs::path& expectedExecutable) {
    DWORD pid{};
    if (!GetWindowThreadProcessId(window, &pid) || !pid) return false;
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t stackBuffer[MAX_PATH]{};
    DWORD length = ARRAYSIZE(stackBuffer);
    BOOL ok = QueryFullProcessImageNameW(process, 0, stackBuffer, &length);
    if (ok && length > 0) {
        CloseHandle(process);
        return SameVideoPath(fs::path(stackBuffer, stackBuffer + length).lexically_normal(), expectedExecutable);
    }
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        CloseHandle(process);
        return false;
    }
    std::wstring buffer(32768, L'\0');
    length = static_cast<DWORD>(buffer.size());
    ok = QueryFullProcessImageNameW(process, 0, buffer.data(), &length);
    CloseHandle(process);
    if (!ok || !length) return false;
    buffer.resize(length);
    return SameVideoPath(fs::path(buffer).lexically_normal(), expectedExecutable);
}
bool HasOtherActiveAudioSession(DWORD ownProcess, ComPtr<IUnknown>& enumeratorCache) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if (enumeratorCache) {
        if (FAILED(enumeratorCache.As(&enumerator))) enumeratorCache.Reset();
    }
    if (!enumerator) {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) || !enumerator)
            return false;
        enumeratorCache = enumerator;
    }
    ComPtr<IMMDeviceCollection> devices;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)) || !devices) {
        enumeratorCache.Reset();
        return false;
    }
    UINT deviceCount = 0;
    if (FAILED(devices->GetCount(&deviceCount)) || deviceCount == 0)
        return false;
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
            if (FAILED(control->GetState(&state)) || state != AudioSessionStateActive) continue;
            ComPtr<IAudioSessionControl2> control2;
            if (FAILED(control.As(&control2)) || !control2) continue;
            if (control2->IsSystemSoundsSession() == S_OK) continue;
            DWORD pid = 0;
            if (FAILED(control2->GetProcessId(&pid)) || pid == 0 || pid == ownProcess) continue;
            ComPtr<ISimpleAudioVolume> volume;
            if (SUCCEEDED(control.As(&volume)) && volume) {
                BOOL muted = FALSE;
                float level = 1.0f;
                if (SUCCEEDED(volume->GetMute(&muted)) && muted) continue;
                if (SUCCEEDED(volume->GetMasterVolume(&level)) && level <= 0.001f) continue;
            }
            return true;
        }
    }
    return false;
}
void RevealInExplorerNative(const fs::path& path) {
    if (IsFile(path)) {
        if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str())) {
            const HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
            ILFree(pidl);
            if (SUCCEEDED(hr)) return;
        }
        const auto parent = path.parent_path();
        if (!parent.empty() && IsDirectory(parent))
            ShellExecuteW(nullptr, L"open", parent.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if (IsDirectory(path)) {
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}
std::wstring FormatSpeedSuffix(int speed) {
    if (speed == DefaultPlaybackSpeed) return {};
    const int whole = speed / 100;
    const int frac = speed % 100;
    std::wstring text = L" · " + std::to_wstring(whole) + L".";
    if (frac % 10 == 0) text += std::to_wstring(frac / 10);
    else {
        if (frac < 10) text.push_back(L'0');
        text += std::to_wstring(frac);
    }
    text.push_back(L'×');
    return text;
}
}
App::App(Options options) : options_(std::move(options)) {
    std::random_device rd;
    const uint64_t seed = (static_cast<uint64_t>(rd()) << 32) ^ rd() ^ GetTickCount64() ^ GetCurrentProcessId();
    slideshowRng_.seed(seed);
    dataDirectory_ = options_.smoke ? options_.reportDirectory / L"data" :
        options_.dataDirectory.empty() ? DefaultDataDirectory() : options_.dataDirectory;
    settings_ = options_.smoke ? Settings{} : Settings::Load(dataDirectory_);
    ReconcileLibrary(!options_.smoke, true);
    policy_.manual = settings_.manualPaused;
    policy_.pauseFullscreen = settings_.pauseFullscreen;
    policy_.batteryPolicy = settings_.batteryPolicy;
    icon_ = MakeIcon();
}
App::~App() {
    alive_->store(false, std::memory_order_release);
    UpdateWinEventHooks(false);
    Stop(false);
    audioEnumerator_.Reset();
    if (policyTimerActive_ && controller_) KillTimer(controller_, PolicyTimer);
    if (slideshowTimerActive_ && controller_) KillTimer(controller_, SlideshowTimer);
    if (tray_.hWnd) Shell_NotifyIconW(NIM_DELETE, &tray_);
    if (sessionPowerNotify_) UnregisterPowerSettingNotification(sessionPowerNotify_);
    if (powerSourceNotify_) UnregisterPowerSettingNotification(powerSourceNotify_);
    if (powerSavingNotify_) UnregisterPowerSettingNotification(powerSavingNotify_);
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
    if (!options_.smoke && !options_.testSession) ApplyMenuTheme(false);
    const auto controllerClass = options_.smoke ? L"Wallpaper.Controller.Smoke" : options_.testSession ? L"Wallpaper.Controller.UITest" : ControllerClass;
    controller_ = CreateWindowExW(WS_EX_TOOLWINDOW, controllerClass, AppName, WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    CheckWin(controller_ != nullptr, L"创建控制窗口失败");
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    if (!options_.smoke && !options_.testSession) AddTray();
    WTSRegisterSessionNotification(controller_, NOTIFY_FOR_THIS_SESSION);
    sessionPowerNotify_ = RegisterPowerSettingNotification(controller_, &GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);
    powerSourceNotify_ = RegisterPowerSettingNotification(controller_, &GUID_ACDC_POWER_SOURCE, DEVICE_NOTIFY_WINDOW_HANDLE);
    powerSavingNotify_ = RegisterPowerSettingNotification(controller_, &GUID_POWER_SAVING_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);
    if (!options_.smoke && !options_.testSession) SyncPowerStatus();
    if (options_.smoke) {
        smoke_ = std::make_unique<SmokeTest>(*this, options_.reportDirectory);
        SetTimer(controller_, TestTimer, 200, nullptr);
        try { Import({options_.video}); } catch (const Failure& error) { ShowFailure(error, false); }
    } else {
        RestoreSavedWallpaper();
        if (!options_.background && !options_.tray) ShowLibrary();
    }
    UpdatePolicyTimer();
    UpdateSlideshowTimer();
    MSG message{};
    int result{};
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    if (result == -1) throw Failure(L"消息循环失败", HRESULT_FROM_WIN32(GetLastError()));
    return smoke_ ? smoke_->ExitCode() : static_cast<int>(message.wParam);
}
HWND App::Library() const {
    if (options_.smoke || options_.testSession) return nullptr;
    struct Search { fs::path executable; HWND match{}; } search{(ExePath().parent_path() / L"WinWallpaper.exe").lexically_normal()};
    EnumWindows([](HWND window, LPARAM param) -> BOOL {
        if (WindowClass(window) != L"WinUIDesktopWin32WindowClass") return TRUE;
        wchar_t title[64]{};
        GetWindowTextW(window, title, ARRAYSIZE(title));
        if (std::wstring_view(title) != AppName) return TRUE;
        auto& state = *reinterpret_cast<Search*>(param);
        if (!SameExecutableWindow(window, state.executable)) return TRUE;
        state.match = window;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.match;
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
    if (autoUnloaded_) {
        if (policy_.manual) return L"已手动暂停 · 壁纸资源已释放";
        if (policy_.locked) return L"已释放壁纸资源 · Windows 已锁定";
        if (policy_.displayOff) return L"已释放壁纸资源 · 显示器已关闭";
        if (policy_.suspended) return L"已释放壁纸资源 · 系统正在休眠";
        return L"已停止并释放资源 · 主屏被窗口覆盖";
    }
    if (!pendingVideo_.empty()) return L"正在验证所选壁纸…";
    if (!wallpaper_ && !lastError_.empty()) return lastError_;
    if (!wallpaper_) return L"尚未应用壁纸";
    if (!player_->IsReady()) return L"正在加载壁纸…";
    switch (currentReason_) {
    case PauseReason::Manual: return L"已手动暂停";
    case PauseReason::Locked: return L"已暂停 · Windows 已锁定";
    case PauseReason::DisplayOff: return L"已暂停 · 显示器已关闭";
    case PauseReason::Suspended: return L"已暂停 · 系统正在休眠";
    case PauseReason::EnergySaver: return L"已自动暂停 · 系统处于省电模式";
    case PauseReason::OnBattery: return L"已自动暂停 · 正在使用电池";
    case PauseReason::Fullscreen: return L"已自动暂停 · 主屏有全屏应用";
    case PauseReason::WindowCovered: return L"已自动暂停 · 主屏被窗口覆盖";
    default: {
        const auto prefs = settings_.PreferencesFor(PlaybackPath());
        const auto speedSuffix = FormatSpeedSuffix(prefs.speed);
        const auto audioSuffix = !prefs.AudioEnabled() ? L" · 静音循环" :
            otherAudioMuted_ ? L" · 已自动静音（其他应用正在播放音频）" :
            prefs.volume < 100 ? L" · 音量 " + std::to_wstring(prefs.volume) + L"% · 循环播放" :
            L" · 循环播放";
        return L"正在播放 · " + std::to_wstring(player_->Width()) + L" × " + std::to_wstring(player_->Height()) + speedSuffix + audioSuffix;
    }
    }
}
void App::UpdateUi() { statusDirty_ = true; UpdateTray(); }
bool App::InLibrary(const fs::path& path) const {
    return std::any_of(resolvedVideos_.begin(), resolvedVideos_.end(), [&](const fs::path& entry) { return SameVideoPath(entry, path); });
}
void App::BuildLibraryIndex(const Settings& settings, std::vector<fs::path>& resolved,
    std::vector<FolderSourceStatus>& statuses, std::vector<bool>& standaloneAvailable, size_t& libraryTruncated) {
    resolved.clear();
    statuses.clear();
    standaloneAvailable.clear();
    libraryTruncated = 0;
    const auto contains = [](const std::vector<fs::path>& list, const fs::path& target) {
        return std::any_of(list.begin(), list.end(), [&](const fs::path& entry) { return SameVideoPath(entry, target); });
    };
    standaloneAvailable.reserve(settings.videos.size());
    for (const auto& entry : settings.videos) {
        standaloneAvailable.push_back(IsFile(entry));
        if (!contains(resolved, entry)) {
            if (resolved.size() < MaxVideos) resolved.push_back(entry);
            else ++libraryTruncated;
        }
    }
    for (const auto& folder : settings.folders) {
        FolderSourceStatus status{folder, false, 0};
        if (IsDirectory(folder) && !IsLinkReparsePoint(folder)) {
            status.available = true;
            std::vector<fs::path> found;
            std::error_code ec;
            fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec);
            const fs::recursive_directory_iterator end;
            while (!ec && it != end) {
                const auto& entry = *it;
                std::error_code itemEc;
                const bool isDir = entry.is_directory(itemEc);
                if (!itemEc && isDir) {
                    if (entry.is_symlink(itemEc) || IsLinkReparsePoint(entry.path()))
                        it.disable_recursion_pending();
                } else if (!itemEc && entry.is_regular_file(itemEc)) {
                    const auto& candidate = entry.path();
                    if (IsVideo(candidate)) {
                        try {
                            found.push_back(NormalizeWallpaperPath(candidate));
                        } catch (const Failure&) {}
                    }
                }
                it.increment(ec);
                if (ec) {
                    ec.clear();
                    break;
                }
            }
            std::sort(found.begin(), found.end(), [](const fs::path& a, const fs::path& b) {
                return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
            });
            for (const auto& file : found) {
                if (contains(settings.excluded, file)) continue;
                ++status.videoCount;
                if (!contains(resolved, file)) {
                    if (resolved.size() < MaxVideos) resolved.push_back(file);
                    else ++libraryTruncated;
                }
            }
        }
        statuses.push_back(std::move(status));
    }
    if (resolved.size() > 1) {
        struct RankedEntry {
            fs::path path;
            bool pinned{};
            size_t rank{SIZE_MAX};
        };
        std::vector<RankedEntry> ranked;
        ranked.reserve(resolved.size());
        for (auto& path : resolved) {
            size_t rank = SIZE_MAX;
            for (size_t i = 0; i < settings.customOrder.size(); ++i) {
                if (SameVideoPath(settings.customOrder[i], path)) { rank = i; break; }
            }
            const bool pinned = settings.PreferencesFor(path).pinned;
            ranked.push_back({std::move(path), pinned, rank});
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](const RankedEntry& a, const RankedEntry& b) {
            if (a.pinned != b.pinned) return a.pinned;
            return a.rank < b.rank;
        });
        resolved.clear();
        for (auto& entry : ranked) resolved.push_back(std::move(entry.path));
    }
}
void App::RebuildLibrary() {
    BuildLibraryIndex(settings_, resolvedVideos_, folderStatuses_, standaloneAvailable_, libraryTruncated_);
    ++libraryMutationSeq_;
    statusDirty_ = true;
}
App::LibraryScanResult App::ComputeReconcile(Settings next, fs::path nextPending, fs::path nextFailed) {
    bool changed = false;
    bool clearFailedError = false;
    const auto contains = [](const std::vector<fs::path>& list, const fs::path& target) {
        return std::any_of(list.begin(), list.end(), [&](const fs::path& entry) { return SameVideoPath(entry, target); });
    };
    const auto isUnderAnyFolder = [&](const fs::path& file) {
        return std::any_of(next.folders.begin(), next.folders.end(),
            [&](const fs::path& folder) { return IsPathUnderFolder(file, folder); });
    };
    const auto transferPreferences = [&](const fs::path& from, const fs::path& to) {
        if (SameVideoPath(from, to)) return;
        if (next.HasPreferences(from)) {
            const auto prefs = next.PreferencesFor(from);
            if (!next.HasPreferences(to)) {
                next.SetPreferences(to, prefs, false);
                changed = true;
            }
            next.ForgetPreferences(from);
            changed = true;
        }
    };
    const auto migrateRuntimePath = [&](const fs::path& from, const fs::path& to) {
        if (SameVideoPath(from, to)) return;
        if (!next.active.empty() && SameVideoPath(next.active, from)) {
            next.active = to;
            changed = true;
        }
        if (!nextPending.empty() && SameVideoPath(nextPending, from)) {
            nextPending = to;
        }
        if (!nextFailed.empty() && SameVideoPath(nextFailed, from)) {
            nextFailed.clear();
            clearFailedError = true;
        }
    };

    // Phase 1: Reconcile renamed or moved folder sources via NTFS File ID.
    std::vector<std::pair<fs::path, fs::path>> rebasedFolders;
    std::vector<fs::path> updatedFolders;
    updatedFolders.reserve(next.folders.size());
    for (const auto& folder : next.folders) {
        fs::path target = folder;
        if (!IsDirectory(folder) || IsLinkReparsePoint(folder)) {
            const auto id = next.IdentityFor(folder, true);
            if (id.valid) {
                const auto resolved = ResolveFileByIdentity(id, true, folder);
                if (!resolved.empty() && !SameVideoPath(resolved, folder)) {
                    target = resolved;
                    rebasedFolders.emplace_back(folder, resolved);
                    next.RenameIdentity(folder, resolved, true);
                    changed = true;
                }
            }
        }
        if (!contains(updatedFolders, target)) updatedFolders.push_back(std::move(target));
        else changed = true;
    }
    next.folders = std::move(updatedFolders);
    for (const auto& [oldFolder, newFolder] : rebasedFolders) {
        if (!next.active.empty() && IsPathUnderFolder(next.active, oldFolder)) {
            next.active = RebasePathUnderFolder(next.active, oldFolder, newFolder);
            changed = true;
        }
        if (!nextPending.empty() && IsPathUnderFolder(nextPending, oldFolder))
            nextPending = RebasePathUnderFolder(nextPending, oldFolder, newFolder);
        if (!nextFailed.empty() && IsPathUnderFolder(nextFailed, oldFolder)) {
            nextFailed.clear();
            clearFailedError = true;
        }
        std::vector<fs::path> updatedExcluded;
        updatedExcluded.reserve(next.excluded.size());
        for (const auto& entry : next.excluded) {
            const auto rebased = IsPathUnderFolder(entry, oldFolder) ? RebasePathUnderFolder(entry, oldFolder, newFolder) : entry;
            if (!contains(updatedExcluded, rebased)) updatedExcluded.push_back(rebased);
        }
        next.excluded = std::move(updatedExcluded);
        std::vector<fs::path> updatedOrder;
        updatedOrder.reserve(next.customOrder.size());
        for (const auto& entry : next.customOrder) {
            const auto rebased = IsPathUnderFolder(entry, oldFolder) ? RebasePathUnderFolder(entry, oldFolder, newFolder) : entry;
            if (!contains(updatedOrder, rebased)) updatedOrder.push_back(rebased);
        }
        next.customOrder = std::move(updatedOrder);
        std::vector<WallpaperOptions> updatedOptions;
        updatedOptions.reserve(next.wallpaperOptions.size());
        for (const auto& opt : next.wallpaperOptions) {
            if (!IsPathUnderFolder(opt.path, oldFolder)) {
                updatedOptions.push_back(opt);
                continue;
            }
            const auto rebased = RebasePathUnderFolder(opt.path, oldFolder, newFolder);
            const auto existing = std::find_if(updatedOptions.begin(), updatedOptions.end(),
                [&](const WallpaperOptions& item) { return SameVideoPath(item.path, rebased); });
            if (existing == updatedOptions.end()) updatedOptions.push_back({rebased, opt.preferences});
        }
        next.wallpaperOptions = std::move(updatedOptions);
        std::vector<FileIdentityEntry> updatedFileIds;
        updatedFileIds.reserve(next.fileIds.size());
        for (const auto& entry : next.fileIds) {
            if (entry.directory || !IsPathUnderFolder(entry.path, oldFolder)) {
                updatedFileIds.push_back(entry);
                continue;
            }
            const auto rebased = RebasePathUnderFolder(entry.path, oldFolder, newFolder);
            const auto existing = std::find_if(updatedFileIds.begin(), updatedFileIds.end(),
                [&](const FileIdentityEntry& item) { return !item.directory && SameVideoPath(item.path, rebased); });
            if (existing == updatedFileIds.end()) updatedFileIds.push_back({rebased, false, entry.identity});
        }
        next.fileIds = std::move(updatedFileIds);
        std::erase_if(next.videos, [&](const fs::path& file) { return IsPathUnderFolder(file, newFolder); });
    }

    // Phase 2: Reconcile renamed or moved standalone files via NTFS File ID (auto-follow on same volume).
    std::vector<fs::path> updatedVideos;
    updatedVideos.reserve(next.videos.size());
    for (const auto& file : next.videos) {
        if (IsFile(file)) {
            if (!contains(updatedVideos, file)) updatedVideos.push_back(file);
            continue;
        }
        const auto id = next.IdentityFor(file, false);
        fs::path resolved;
        if (id.valid) {
            const auto candidate = ResolveFileByIdentity(id, false, file);
            if (!candidate.empty() && !SameVideoPath(candidate, file))
                resolved = candidate;
        }
        if (resolved.empty()) {
            if (!contains(updatedVideos, file)) updatedVideos.push_back(file);
            continue;
        }
        changed = true;
        if (isUnderAnyFolder(resolved)) {
            std::erase_if(next.excluded, [&](const fs::path& entry) { return SameVideoPath(entry, resolved); });
            transferPreferences(file, resolved);
            next.ReplaceCustomOrderPath(file, resolved);
            next.RenameIdentity(file, resolved, false);
            migrateRuntimePath(file, resolved);
        } else if (contains(updatedVideos, resolved) ||
            std::any_of(next.videos.begin(), next.videos.end(), [&](const fs::path& existing) {
                return !SameVideoPath(existing, file) && SameVideoPath(existing, resolved);
            })) {
            next.ForgetPreferences(file);
            next.ReplaceCustomOrderPath(file, resolved);
            next.ForgetIdentity(file, false);
            migrateRuntimePath(file, resolved);
        } else {
            updatedVideos.push_back(resolved);
            transferPreferences(file, resolved);
            next.ReplaceCustomOrderPath(file, resolved);
            next.RenameIdentity(file, resolved, false);
            migrateRuntimePath(file, resolved);
        }
    }
    next.videos = std::move(updatedVideos);

    // Phase 3: Reconcile folder-tracked files via NTFS File ID ONLY when still inside an added folder.
    std::vector<fs::path> folderTracked;
    const auto collectTracked = [&](const fs::path& path) {
        if (path.empty() || contains(next.videos, path) || contains(folderTracked, path)) return;
        folderTracked.push_back(path);
    };
    collectTracked(next.active);
    collectTracked(nextPending);
    for (const auto& opt : next.wallpaperOptions) collectTracked(opt.path);
    for (const auto& entry : next.excluded) collectTracked(entry);
    for (const auto& entry : next.customOrder) collectTracked(entry);
    for (const auto& oldPath : folderTracked) {
        if (IsFile(oldPath)) continue;
        const auto id = next.IdentityFor(oldPath, false);
        if (!id.valid) continue;
        const auto resolved = ResolveFileByIdentity(id, false, oldPath);
        if (resolved.empty() || SameVideoPath(resolved, oldPath))
            continue;
        // Folder wallpapers moved outside all added folders do NOT follow.
        if (!isUnderAnyFolder(resolved)) continue;
        changed = true;
        transferPreferences(oldPath, resolved);
        next.ReplaceCustomOrderPath(oldPath, resolved);
        const auto excludedIt = std::find_if(next.excluded.begin(), next.excluded.end(),
            [&](const fs::path& entry) { return SameVideoPath(entry, oldPath); });
        if (excludedIt != next.excluded.end()) {
            if (contains(next.excluded, resolved)) next.excluded.erase(excludedIt);
            else *excludedIt = resolved;
        }
        next.RenameIdentity(oldPath, resolved, false);
        migrateRuntimePath(oldPath, resolved);
    }

    // Phase 4: Scan folders with the updated settings to build resolved library and folder availability.
    std::vector<fs::path> resolved;
    std::vector<FolderSourceStatus> statuses;
    std::vector<bool> standaloneAvailable;
    size_t libraryTruncated{};
    BuildLibraryIndex(next, resolved, statuses, standaloneAvailable, libraryTruncated);
    const auto inResolved = [&](const fs::path& path) {
        return std::any_of(resolved.begin(), resolved.end(), [&](const fs::path& entry) { return SameVideoPath(entry, path); });
    };

    // Phase 5: Prune orphaned folder metadata for available folders, and backfill missing File IDs.
    const auto isUnderUnavailableFolder = [&](const fs::path& path) {
        return std::any_of(statuses.begin(), statuses.end(), [&](const FolderSourceStatus& status) {
            return !status.available && IsPathUnderFolder(path, status.path);
        });
    };
    const auto removedPrefs = std::erase_if(next.wallpaperOptions, [&](const WallpaperOptions& opt) {
        if (contains(next.videos, opt.path) || inResolved(opt.path) || contains(next.excluded, opt.path)) return false;
        return !isUnderUnavailableFolder(opt.path);
    });
    if (removedPrefs > 0) changed = true;
    const auto removedExcluded = std::erase_if(next.excluded, [&](const fs::path& entry) {
        if (contains(next.videos, entry)) return true;
        if (isUnderUnavailableFolder(entry)) return false;
        return !isUnderAnyFolder(entry) || !IsFile(entry);
    });
    if (removedExcluded > 0) changed = true;
    const auto removedOrder = std::erase_if(next.customOrder, [&](const fs::path& entry) {
        if (contains(next.videos, entry) || inResolved(entry)) return false;
        return !isUnderUnavailableFolder(entry);
    });
    if (removedOrder > 0) changed = true;

    const bool activeMissing = !next.active.empty() && !inResolved(next.active);
    const bool pendingMissing = !nextPending.empty() && !inResolved(nextPending);
    if (activeMissing) {
        next.active.clear();
        if (nextPending.empty() || pendingMissing) next.manualPaused = false;
        changed = true;
    }

    // Skip repeated CreateFileW/FileIdInfo probes when a valid File ID is already cached for an existing path.
    const auto captureIdIfMissing = [&](const fs::path& path, bool directory) {
        if (path.empty()) return;
        if (directory ? (!IsDirectory(path) || IsLinkReparsePoint(path)) : !IsFile(path)) return;
        if (next.IdentityFor(path, directory).valid) return;
        if (const auto id = ReadFileIdentity(path, directory); id.valid && next.SetIdentity(path, directory, id))
            changed = true;
    };
    for (const auto& folder : next.folders) captureIdIfMissing(folder, true);
    for (const auto& file : next.videos) captureIdIfMissing(file, false);
    captureIdIfMissing(next.active, false);
    if (!pendingMissing) captureIdIfMissing(nextPending, false);
    for (const auto& opt : next.wallpaperOptions) captureIdIfMissing(opt.path, false);
    for (const auto& entry : next.excluded) captureIdIfMissing(entry, false);
    for (const auto& entry : next.customOrder) captureIdIfMissing(entry, false);

    const auto removedIds = std::erase_if(next.fileIds, [&](const FileIdentityEntry& entry) {
        if (!entry.identity.valid) return true;
        if (entry.directory) return !contains(next.folders, entry.path);
        if (!next.active.empty() && SameVideoPath(next.active, entry.path)) return false;
        if (!pendingMissing && !nextPending.empty() && SameVideoPath(nextPending, entry.path)) return false;
        if (contains(next.videos, entry.path) || contains(next.excluded, entry.path) || contains(next.customOrder, entry.path)) return false;
        return !next.HasPreferences(entry.path);
    });
    if (removedIds > 0) changed = true;

    return {std::move(next), std::move(resolved), std::move(statuses), std::move(standaloneAvailable),
        libraryTruncated, std::move(nextPending), std::move(nextFailed), changed, clearFailedError, 0};
}
void App::ApplyReconcileResult(LibraryScanResult&& result, bool persistChanges, bool ignoreSaveFailure) {
    const auto previousActive = settings_.active;
    const auto previousPending = pendingVideo_;
    if (persistChanges && result.changed) {
        try {
            result.settings.Save(dataDirectory_);
        } catch (...) {
            if (!ignoreSaveFailure) throw;
        }
    }
    settings_ = std::move(result.settings);
    resolvedVideos_ = std::move(result.resolvedVideos);
    folderStatuses_ = std::move(result.folderStatuses);
    standaloneAvailable_ = std::move(result.standaloneAvailable);
    libraryTruncated_ = result.libraryTruncated;
    pendingVideo_ = std::move(result.pendingVideo);
    ++libraryMutationSeq_;

    if (result.clearFailedError || (!result.failedVideo.empty() && !InLibrary(result.failedVideo))) {
        failedVideo_.clear();
        lastError_.clear();
        failedVideoMissing_ = false;
    } else {
        failedVideo_ = std::move(result.failedVideo);
    }

    const bool activeMissing = !previousActive.empty() && settings_.active.empty();
    const bool pendingMissing = !previousPending.empty() && !InLibrary(pendingVideo_);
    if (activeMissing) DiscardRetainedWallpaper();
    if (pendingMissing) {
        pendingVideo_.clear();
        const bool restored = RestoreRetainedWallpaper();
        if (restored) {
            const auto prefs = settings_.PreferencesFor(settings_.active);
            if (player_->HasAudioPipeline() != prefs.AudioEnabled())
                ReloadAudioMode();
            RefreshPolicy();
        } else {
            Stop(false);
            if (!settings_.active.empty() && controller_) Apply(settings_.active);
        }
    } else if (activeMissing && pendingVideo_.empty()) {
        Stop(false);
        policy_.manual = settings_.manualPaused;
    }
    statusDirty_ = true;
    if (controller_) UpdateTray();
}
void App::ReconcileLibrary(bool persistChanges, bool ignoreSaveFailure) {
    auto result = ComputeReconcile(settings_, pendingVideo_, failedVideo_);
    ApplyReconcileResult(std::move(result), persistChanges, ignoreSaveFailure);
}
void App::StartAsyncRescan() {
    if (!controller_) {
        ReconcileLibrary(true);
        return;
    }
    if (asyncRescanRunning_) return;
    asyncRescanRunning_ = true;
    const uint64_t seq = libraryMutationSeq_;
    auto settingsCopy = settings_;
    auto pendingCopy = pendingVideo_;
    auto failedCopy = failedVideo_;
    const HWND controller = controller_;
    auto alive = alive_;
    auto slot = asyncRescanSlot_;
    std::thread([seq, settingsCopy = std::move(settingsCopy), pendingCopy = std::move(pendingCopy),
        failedCopy = std::move(failedCopy), controller, alive = std::move(alive), slot = std::move(slot)]() mutable {
        try {
            auto result = ComputeReconcile(std::move(settingsCopy), std::move(pendingCopy), std::move(failedCopy));
            result.mutationSeq = seq;
            if (alive->load(std::memory_order_acquire)) {
                {
                    std::lock_guard guard(slot->lock);
                    slot->result = std::move(result);
                }
                PostMessageW(controller, MsgRescanReady, 0, 0);
            }
        } catch (...) {
            if (alive->load(std::memory_order_acquire))
                PostMessageW(controller, MsgRescanReady, 0, 0);
        }
    }).detach();
}
void App::CompleteAsyncRescan() {
    asyncRescanRunning_ = false;
    std::optional<LibraryScanResult> result;
    {
        std::lock_guard guard(asyncRescanSlot_->lock);
        result = std::move(asyncRescanSlot_->result);
        asyncRescanSlot_->result.reset();
    }
    if (!result || result->mutationSeq != libraryMutationSeq_) return;
    ApplyReconcileResult(std::move(*result), true, true);
}
void App::Import(const std::vector<fs::path>& paths) {
    auto next = settings_;
    const bool wasEmpty = resolvedVideos_.empty();
    ImportResult result;
    std::vector<fs::path> seen = resolvedVideos_;
    const auto contains = [](const std::vector<fs::path>& list, const fs::path& target) {
        return std::any_of(list.begin(), list.end(), [&](const fs::path& entry) { return SameVideoPath(entry, target); });
    };
    fs::path firstAdded;
    for (const auto& path : paths) {
        fs::path absolute;
        try { absolute = NormalizeWallpaperPath(path); } catch (const Failure&) { ++result.invalid; continue; }
        if (!IsFile(absolute)) { ++result.unavailable; continue; }
        const auto excludedIt = std::find_if(next.excluded.begin(), next.excluded.end(),
            [&](const fs::path& entry) { return SameVideoPath(entry, absolute); });
        const bool underFolder = std::any_of(next.folders.begin(), next.folders.end(),
            [&](const fs::path& folder) { return IsPathUnderFolder(absolute, folder); });
        if (contains(seen, absolute)) {
            ++result.duplicate;
        } else if (seen.size() >= MaxVideos) {
            ++result.full;
        } else if (excludedIt != next.excluded.end() && underFolder) {
            next.excluded.erase(excludedIt);
            seen.push_back(absolute);
            if (firstAdded.empty()) firstAdded = absolute;
            ++result.added;
        } else if (underFolder) {
            seen.push_back(absolute);
            if (firstAdded.empty()) firstAdded = absolute;
            ++result.added;
        } else {
            next.videos.push_back(absolute);
            next.SetPreferences(absolute, {}, false);
            if (const auto id = ReadFileIdentity(absolute, false); id.valid)
                next.SetIdentity(absolute, false, id);
            seen.push_back(absolute);
            if (firstAdded.empty()) firstAdded = absolute;
            ++result.added;
        }
    }
    const bool firstWallpaper = wasEmpty && paths.size() == 1 && result.added == 1 && !firstAdded.empty();
    if (result.added) {
        next.Save(dataDirectory_);
        settings_ = std::move(next);
        RebuildLibrary();
    }
    importResult_ = result;
    statusDirty_ = true;
    if (firstWallpaper) Apply(firstAdded);
}
void App::AddFolders(const std::vector<fs::path>& folders) {
    auto next = settings_;
    const auto previous = resolvedVideos_;
    const bool wasEmpty = previous.empty();
    ImportResult result;
    const auto contains = [](const std::vector<fs::path>& list, const fs::path& target) {
        return std::any_of(list.begin(), list.end(), [&](const fs::path& entry) { return SameVideoPath(entry, target); });
    };
    for (const auto& folderPath : folders) {
        fs::path normalized;
        try { normalized = NormalizeFolderPath(folderPath); } catch (const Failure&) { ++result.invalid; continue; }
        if (!IsDirectory(normalized) || IsLinkReparsePoint(normalized)) { ++result.unavailable; continue; }
        if (contains(next.folders, normalized)) { ++result.duplicate; continue; }
        if (next.folders.size() >= MaxFolders) { ++result.full; continue; }
        next.folders.push_back(normalized);
        if (const auto id = ReadFileIdentity(normalized, true); id.valid)
            next.SetIdentity(normalized, true, id);
        std::erase_if(next.videos, [&](const fs::path& file) { return IsPathUnderFolder(file, normalized); });
        std::erase_if(next.excluded, [&](const fs::path& file) { return IsPathUnderFolder(file, normalized); });
        ++result.foldersAdded;
    }
    if (result.foldersAdded) {
        next.Save(dataDirectory_);
        settings_ = std::move(next);
        RebuildLibrary();
        for (const auto& path : resolvedVideos_) {
            if (!contains(previous, path)) ++result.added;
        }
        result.truncated = libraryTruncated_;
    }
    importResult_ = result;
    statusDirty_ = true;
    if (wasEmpty && resolvedVideos_.size() == 1) Apply(resolvedVideos_.front());
}
void App::RelocateFolder(const fs::path& oldFolder, const fs::path& newFolder) {
    const auto original = NormalizeFolderPath(oldFolder);
    const auto replacement = NormalizeFolderPath(newFolder);
    if (!IsDirectory(replacement) || IsLinkReparsePoint(replacement))
        throw Failure(L"选定的文件夹不可用，请重新选择。", HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND));
    auto next = settings_;
    const auto found = std::find_if(next.folders.begin(), next.folders.end(),
        [&](const fs::path& entry) { return SameVideoPath(entry, original); });
    if (found == next.folders.end()) throw Failure(L"未找到该壁纸文件夹", E_INVALIDARG);
    if (SameVideoPath(original, replacement)) {
        ReconcileLibrary(true);
        return;
    }
    if (std::any_of(next.folders.begin(), next.folders.end(),
        [&](const fs::path& entry) { return SameVideoPath(entry, replacement); }))
        throw Failure(L"目标文件夹已在壁纸来源中。", E_INVALIDARG);

    const auto contains = [](const std::vector<fs::path>& list, const fs::path& target) {
        return std::any_of(list.begin(), list.end(), [&](const fs::path& entry) { return SameVideoPath(entry, target); });
    };
    *found = replacement;
    next.ForgetIdentity(original, true);
    if (const auto id = ReadFileIdentity(replacement, true); id.valid)
        next.SetIdentity(replacement, true, id);

    auto nextPending = pendingVideo_;
    auto nextFailed = failedVideo_;
    bool clearFailed = false;
    if (!next.active.empty() && IsPathUnderFolder(next.active, original))
        next.active = RebasePathUnderFolder(next.active, original, replacement);
    if (!nextPending.empty() && IsPathUnderFolder(nextPending, original))
        nextPending = RebasePathUnderFolder(nextPending, original, replacement);
    if (!nextFailed.empty() && IsPathUnderFolder(nextFailed, original)) {
        nextFailed.clear();
        clearFailed = true;
    }

    std::vector<fs::path> updatedExcluded;
    updatedExcluded.reserve(next.excluded.size());
    for (const auto& entry : next.excluded) {
        const auto rebased = IsPathUnderFolder(entry, original) ? RebasePathUnderFolder(entry, original, replacement) : entry;
        if (!contains(updatedExcluded, rebased)) updatedExcluded.push_back(rebased);
    }
    next.excluded = std::move(updatedExcluded);

    std::vector<fs::path> updatedOrder;
    updatedOrder.reserve(next.customOrder.size());
    for (const auto& entry : next.customOrder) {
        const auto rebased = IsPathUnderFolder(entry, original) ? RebasePathUnderFolder(entry, original, replacement) : entry;
        if (!contains(updatedOrder, rebased)) updatedOrder.push_back(rebased);
    }
    next.customOrder = std::move(updatedOrder);

    std::vector<WallpaperOptions> updatedOptions;
    updatedOptions.reserve(next.wallpaperOptions.size());
    for (const auto& opt : next.wallpaperOptions) {
        if (!IsPathUnderFolder(opt.path, original)) {
            updatedOptions.push_back(opt);
            continue;
        }
        const auto rebased = RebasePathUnderFolder(opt.path, original, replacement);
        const auto existing = std::find_if(updatedOptions.begin(), updatedOptions.end(),
            [&](const WallpaperOptions& item) { return SameVideoPath(item.path, rebased); });
        if (existing == updatedOptions.end()) updatedOptions.push_back({rebased, opt.preferences});
    }
    next.wallpaperOptions = std::move(updatedOptions);

    std::vector<FileIdentityEntry> updatedFileIds;
    updatedFileIds.reserve(next.fileIds.size());
    for (const auto& entry : next.fileIds) {
        if (entry.directory || !IsPathUnderFolder(entry.path, original)) {
            updatedFileIds.push_back(entry);
            continue;
        }
        const auto rebased = RebasePathUnderFolder(entry.path, original, replacement);
        const auto existing = std::find_if(updatedFileIds.begin(), updatedFileIds.end(),
            [&](const FileIdentityEntry& item) { return !item.directory && SameVideoPath(item.path, rebased); });
        if (existing == updatedFileIds.end()) updatedFileIds.push_back({rebased, false, entry.identity});
    }
    next.fileIds = std::move(updatedFileIds);
    std::erase_if(next.videos, [&](const fs::path& file) { return IsPathUnderFolder(file, replacement); });

    auto scan = ComputeReconcile(std::move(next), std::move(nextPending), std::move(nextFailed));
    scan.changed = true;
    if (clearFailed) scan.clearFailedError = true;
    ApplyReconcileResult(std::move(scan), true, false);
}
void App::RestoreExcluded(const fs::path& path) {
    const auto normalized = NormalizeWallpaperPath(path);
    auto next = settings_;
    const auto removed = std::erase_if(next.excluded,
        [&](const fs::path& entry) { return SameVideoPath(entry, normalized); });
    if (removed == 0) throw Failure(L"该壁纸不在已排除列表中。", E_INVALIDARG);
    next.Save(dataDirectory_);
    settings_ = std::move(next);
    RebuildLibrary();
}
void App::RestoreAllExcluded() {
    if (settings_.excluded.empty()) return;
    auto next = settings_;
    next.excluded.clear();
    next.Save(dataDirectory_);
    settings_ = std::move(next);
    RebuildLibrary();
}
void App::RemoveFolder(const fs::path& folder) {
    const auto normalized = NormalizeFolderPath(folder);
    auto next = settings_;
    const auto found = std::find_if(next.folders.begin(), next.folders.end(),
        [&](const fs::path& entry) { return SameVideoPath(entry, normalized); });
    if (found == next.folders.end()) throw Failure(L"未找到该壁纸文件夹", E_INVALIDARG);
    const auto previous = resolvedVideos_;
    next.folders.erase(found);
    next.ForgetIdentity(normalized, true);
    std::erase_if(next.excluded, [&](const fs::path& file) { return IsPathUnderFolder(file, normalized); });
    const auto oldSettings = settings_;
    const auto oldResolved = resolvedVideos_;
    const auto oldStatuses = folderStatuses_;
    const auto oldStandaloneAvailable = standaloneAvailable_;
    const auto oldTruncated = libraryTruncated_;
    settings_ = next;
    RebuildLibrary();
    const bool activeRemoved = !next.active.empty() && !InLibrary(next.active);
    const bool pendingRemoved = !pendingVideo_.empty() && !InLibrary(pendingVideo_);
    if (activeRemoved) {
        next.active.clear();
        if (pendingVideo_.empty()) next.manualPaused = false;
    }
    for (const auto& entry : previous) {
        if (!InLibrary(entry)) {
            next.ForgetPreferences(entry);
            next.ForgetCustomOrder(entry);
            next.ForgetIdentity(entry, false);
        }
    }
    std::erase_if(next.customOrder, [&](const fs::path& entry) {
        return IsPathUnderFolder(entry, normalized) && !InLibrary(entry);
    });
    try {
        next.Save(dataDirectory_);
    } catch (...) {
        settings_ = oldSettings;
        resolvedVideos_ = oldResolved;
        folderStatuses_ = oldStatuses;
        standaloneAvailable_ = oldStandaloneAvailable;
        libraryTruncated_ = oldTruncated;
        throw;
    }
    settings_ = std::move(next);
    statusDirty_ = true;
    if (activeRemoved) DiscardRetainedWallpaper();
    if (pendingRemoved) {
        const bool restored = RestoreRetainedWallpaper();
        pendingVideo_.clear();
        if (restored) {
            const auto prefs = settings_.PreferencesFor(settings_.active);
            if (player_->HasAudioPipeline() != prefs.AudioEnabled())
                ReloadAudioMode();
            RefreshPolicy();
        } else {
            Stop(false);
            if (!settings_.active.empty()) Apply(settings_.active);
        }
    } else if (activeRemoved && pendingVideo_.empty()) {
        Stop(false);
        policy_.manual = settings_.manualPaused;
    }
    if (!failedVideo_.empty() && !InLibrary(failedVideo_)) {
        failedVideo_.clear();
        lastError_.clear();
    }
}
bool App::Apply(const fs::path& path) { return ApplyWallpaper(path, nullptr); }
bool App::ApplyWallpaper(const fs::path& path, const DesktopTarget* target) {
    const auto requested = NormalizeWallpaperPath(path);
    if (!IsFile(requested)) {
        ShowFailure(Failure(L"找不到原壁纸文件，请重新定位。", MissingWallpaper), true, requested);
        return false;
    }
    lastError_.clear(); failedVideo_.clear(); lastCommandError_.clear();
    const bool alreadyActive = SameVideoPath(settings_.active, requested);
    if (alreadyActive && pendingVideo_.empty() && (wallpaper_ || autoUnloaded_)) return true;
    if (SameVideoPath(pendingVideo_, requested) && (wallpaper_ || autoUnloaded_)) return true;
    if (alreadyActive && RestoreRetainedWallpaper()) {
        pendingVideo_.clear();
        audioReloading_ = false;
        const auto prefs = settings_.PreferencesFor(settings_.active);
        if (player_->HasAudioPipeline() != prefs.AudioEnabled())
            ReloadAudioMode();
        RefreshPolicy();
        UpdateUi();
        return true;
    }
    if (audioReloading_) {
        audioReloading_ = false;
        CloseLoadedWallpaper();
    } else if (HasRetainedWallpaper()) CloseLoadedWallpaper();
    else if (!alreadyActive && pendingVideo_.empty() && wallpaper_ && IsWindow(wallpaper_) && player_->IsReady())
        RetainCurrentWallpaper();
    else Stop(false);
    if (!alreadyActive) {
        autoUnloadResumeTime_ = 0.0;
        autoUnloadResumePath_.clear();
    }
    pendingVideo_ = alreadyActive ? fs::path{} : requested;
    recoveryAttempts_ = 0;
    statusDirty_ = true;
    try {
        RefreshPolicy();
        if (!autoUnloaded_ && !wallpaper_) {
            if (target) OpenWallpaperOn(*target);
            else OpenWallpaper();
        }
    } catch (const Failure& error) {
        FailPlayback(error);
        return false;
    }
    UpdateUi();
    return true;
}
void App::OpenWallpaper(double startTime, bool snapToKeyframe) {
    if (!PlaybackPath().empty() && !IsFile(PlaybackPath())) {
        ReconcileLibrary(true, true);
        if (PlaybackPath().empty()) return;
    }
    const auto& path = PlaybackPath();
    if (!IsFile(path)) throw Failure(L"找不到原壁纸文件，请重新定位。", MissingWallpaper);
    OpenWallpaperOn(FindDesktop(), startTime, snapToKeyframe);
}
void App::OpenWallpaperOn(const DesktopTarget& target, double startTime, bool snapToKeyframe) {
    const auto& path = PlaybackPath();
    constexpr DWORD style = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP;
    wallpaper_ = CreateWindowExW(style,
        WallpaperClass, L"WinWallpaper · 桌面壁纸", WS_POPUP | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        target.bounds.left, target.bounds.top, target.bounds.right - target.bounds.left, target.bounds.bottom - target.bounds.top,
        nullptr, nullptr, GetModuleHandleW(nullptr), this);
    CheckWin(wallpaper_ != nullptr, L"创建壁纸窗口失败");
    try {
        AttachToDesktop(wallpaper_, target, HasRetainedWallpaper() ? retained_.window : nullptr);
        generation_ = ++lastGeneration_;
        const auto preferences = settings_.PreferencesFor(path);
        const bool wantMute = !preferences.AudioEnabled();
        if (settings_.muteOnOtherAudio && preferences.AudioEnabled()) {
            otherAudioMuted_ = QueryOtherAudioActive(true);
        } else {
            otherAudioMuted_ = false;
            lastAudioSessionCheckAt_ = 0;
        }
        const bool tempMute = (HasRetainedWallpaper() && preferences.AudioEnabled()) || otherAudioMuted_;
        player_->Open(wallpaper_, controller_, generation_, path, wantMute, preferences.fit,
            preferences.volume, tempMute, startTime, preferences.speed, snapToKeyframe);
        player_->SetPaused(currentReason_ != PauseReason::None);
        if (!pendingVideo_.empty() || audioReloading_)
            playbackReadyBy_ = GetTickCount64() + PlaybackLoadTimeout;
        UpdatePolicyTimer();
    } catch (...) { CloseLoadedWallpaper(); throw; }
}
void App::ReloadAudioMode() {
    if (!wallpaper_ || autoUnloaded_) return;
    const auto& path = PlaybackPath();
    if (path.empty() || !IsFile(path)) return;
    const auto prefs = settings_.PreferencesFor(path);
    if (player_->HasAudioPipeline() == prefs.AudioEnabled()) return;
    if (player_->IsReady() && pendingVideo_.empty() && !audioReloading_) {
        const double position = player_->Time();
        try { player_->SetMuted(true); } catch (...) {}
        RetainCurrentWallpaper();
        audioReloading_ = true;
        try {
            OpenWallpaperOn(FindDesktop(), position);
        } catch (const Failure& error) {
            FailPlayback(error);
        }
    } else {
        const double position = audioReloading_ && HasRetainedWallpaper() && retained_.player
            ? retained_.player->Time() : 0.0;
        const bool wasAudioReload = audioReloading_;
        CloseLoadedWallpaper();
        audioReloading_ = wasAudioReload;
        try {
            OpenWallpaperOn(FindDesktop(), position);
        } catch (const Failure& error) {
            FailPlayback(error);
        }
    }
    UpdateUi();
}
bool App::HasRetainedWallpaper() const {
    return retained_.window && GetWindowLongPtrW(retained_.window, GWLP_USERDATA) == reinterpret_cast<LONG_PTR>(this);
}
void App::RetainCurrentWallpaper() {
    auto nextPlayer = std::make_unique<Player>();
    nextPlayer->ShareGraphicsFrom(*player_);
    player_->SetPaused(true);
    retained_ = {std::move(player_), std::exchange(wallpaper_, nullptr), generation_};
    player_ = std::move(nextPlayer);
}
void App::CloseLoadedWallpaper() {
    generation_ = ++lastGeneration_;
    player_->Close();
    CloseWallpaperWindow(wallpaper_);
    playbackReadyBy_ = 0;
    UpdatePolicyTimer();
}
void App::DiscardRetainedWallpaper() {
    if (retained_.player) retained_.player->Close();
    CloseWallpaperWindow(retained_.window);
    retained_ = {};
}
bool App::RestoreRetainedWallpaper() {
    if (!HasRetainedWallpaper()) return false;
    CloseLoadedWallpaper();
    player_ = std::move(retained_.player);
    wallpaper_ = std::exchange(retained_.window, nullptr);
    generation_ = retained_.generation;
    retained_.generation = 0;
    return true;
}
void App::CommitWallpaper() {
    if (pendingVideo_.empty() && !audioReloading_) return;
    const bool committedNewWallpaper = !pendingVideo_.empty();
    if (committedNewWallpaper) {
        auto next = settings_;
        next.active = pendingVideo_;
        if (const auto id = ReadFileIdentity(next.active, false); id.valid)
            next.SetIdentity(next.active, false, id);
        next.Save(dataDirectory_);
        settings_ = std::move(next);
        ++libraryMutationSeq_;
        pendingVideo_.clear();
    }
    const auto prefs = settings_.PreferencesFor(settings_.active);
    if (settings_.muteOnOtherAudio && prefs.AudioEnabled() && currentReason_ == PauseReason::None &&
        wallpaper_ && !autoUnloaded_) {
        otherAudioMuted_ = QueryOtherAudioActive(true);
    } else {
        otherAudioMuted_ = false;
        lastAudioSessionCheckAt_ = 0;
    }
    player_->SetVolume(prefs.volume);
    player_->SetMuted(!prefs.AudioEnabled() || otherAudioMuted_);
    player_->SetSpeed(prefs.speed);
    audioReloading_ = false;
    playbackReadyBy_ = 0;
    DiscardRetainedWallpaper();
    statusDirty_ = true;
    UpdatePolicyTimer();
    if (committedNewWallpaper) ResetSlideshowSchedule();
}
void App::Stop(bool clearActive) {
    stopping_ = true;
    audioReloading_ = false;
    otherAudioMuted_ = false;
    lastAudioSessionCheckAt_ = 0;
    CloseLoadedWallpaper();
    DiscardRetainedWallpaper();
    stopping_ = false; desktopRecovery_ = DesktopRecovery::None; autoUnloaded_ = false;
    lastCoveringWindow_ = nullptr;
    if (clearActive) {
        autoUnloadResumeTime_ = 0.0;
        autoUnloadResumePath_.clear();
        pendingVideo_.clear(); settings_.active.clear(); failedVideo_.clear(); lastError_.clear(); lastCommandError_.clear();
        settings_.manualPaused = false; policy_.manual = false;
        Save(); UpdateUi();
        ResetSlideshowSchedule();
    }
    statusDirty_ = true;
    UpdatePolicyTimer();
}
void App::FailPlayback(const Failure& error) {
    const bool wasAudioReload = audioReloading_;
    audioReloading_ = false;
    const auto failed = PlaybackPath();
    const auto failure = error.code == MissingWallpaper || (!failed.empty() && !IsFile(failed))
        ? Failure(L"找不到原壁纸文件，请重新定位。", MissingWallpaper) : error;
    const bool switching = !pendingVideo_.empty() || wasAudioReload;
    const bool restored = switching && RestoreRetainedWallpaper();
    if (!restored) Stop(false);
    pendingVideo_.clear();
    if (!switching) {
        settings_.active.clear();
        Save();
    }
    if (!settings_.active.empty()) {
        try {
            RefreshPolicy();
            if (!autoUnloaded_ && !wallpaper_) OpenWallpaper();
        } catch (const Failure& restoreError) {
            ShowFailure(Failure(failure.message + L" 原壁纸也未能恢复：" + restoreError.message, failure.code), true, failed);
            return;
        }
    }
    ShowFailure(failure, true, failed);
}
void App::Save() { settings_.Save(dataDirectory_); ++libraryMutationSeq_; }
bool App::ShouldCheckDesktopCoverage() const {
    const auto& path = PlaybackPath();
    if (path.empty() || !settings_.pauseFullscreen) return false;
    if (policy_.locked || policy_.displayOff || policy_.suspended) return false;
    const bool batteryPaused =
        (settings_.batteryPolicy != BatteryPolicy::Continue && policy_.energySaver) ||
        (settings_.batteryPolicy == BatteryPolicy::PauseOnBatteryOrSaver && policy_.onBattery);
    if ((policy_.manual || batteryPaused) && (!settings_.releaseOnCover || autoUnloaded_)) return false;
    return true;
}
bool App::ShouldCheckOtherAudio() const {
    if (!settings_.muteOnOtherAudio) return false;
    const auto& path = PlaybackPath();
    if (path.empty() || !wallpaper_ || autoUnloaded_) return false;
    if (currentReason_ != PauseReason::None) return false;
    return settings_.PreferencesFor(path).AudioEnabled();
}
bool App::QueryOtherAudioActive(bool force) {
    if (options_.smoke || options_.testSession) return testOtherAudioActive_;
    const ULONGLONG now = GetTickCount64();
    if (!force && lastAudioSessionCheckAt_ != 0 && now - lastAudioSessionCheckAt_ < 500)
        return otherAudioMuted_;
    lastAudioSessionCheckAt_ = now ? now : 1;
    return HasOtherActiveAudioSession(GetCurrentProcessId(), audioEnumerator_);
}
bool App::NeedsPolicyTimer() const {
    if (playbackReadyBy_ != 0) return true;
    if (wallpaper_ && player_ && !player_->HasSurfacePresented()) return true;
    if (desktopRecovery_ != DesktopRecovery::None && !autoUnloaded_ && !PlaybackPath().empty()) return true;
    return ShouldCheckDesktopCoverage() || ShouldCheckOtherAudio();
}
bool App::IsTrackedCoveringWindowEvent(DWORD event, HWND hwnd, LONG idObject, LONG idChild, HWND tracked) {
    if (!tracked || hwnd != tracked || idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return false;
    return event == EVENT_OBJECT_DESTROY || event == EVENT_OBJECT_HIDE ||
        event == EVENT_OBJECT_LOCATIONCHANGE || event == EVENT_OBJECT_CLOAKED;
}
void CALLBACK App::WinEventProc(HWINEVENTHOOK, DWORD, HWND, LONG idObject, LONG, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW) return;
    if (HWND controller = g_winEventController.load(std::memory_order_acquire)) {
        if (!g_coverageCheckPending.exchange(true, std::memory_order_acq_rel))
            PostMessageW(controller, MsgCoverageCheck, 0, 0);
    }
}
void CALLBACK App::CoveringWindowWinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    const HWND tracked = g_trackedCoveringWindow.load(std::memory_order_acquire);
    if (!IsTrackedCoveringWindowEvent(event, hwnd, idObject, idChild, tracked)) return;
    if (HWND controller = g_winEventController.load(std::memory_order_acquire)) {
        if (!g_coverageCheckPending.exchange(true, std::memory_order_acq_rel))
            PostMessageW(controller, MsgCoverageCheck, 0, 0);
    }
}
void App::UnhookTrackedCoveringWindow() {
    for (auto& hook : coveringWindowHooks_) {
        if (hook) { UnhookWinEvent(hook); hook = nullptr; }
    }
    trackedCoveringWindow_ = nullptr;
    trackedCoveringProcess_ = 0;
    trackedCoveringThread_ = 0;
    g_trackedCoveringWindow.store(nullptr, std::memory_order_release);
}
void App::UpdateTrackedCoveringWindowHook(HWND window) {
    if (!winEventHooksActive_ || !controller_ || !window) {
        UnhookTrackedCoveringWindow();
        return;
    }
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(window, &pid);
    if (!tid || !pid || !IsWindow(window)) {
        const bool shouldRecheck = trackedCoveringWindow_ != nullptr || window == lastCoveringWindow_;
        UnhookTrackedCoveringWindow();
        if (shouldRecheck && !g_coverageCheckPending.exchange(true, std::memory_order_acq_rel))
            PostMessageW(controller_, MsgCoverageCheck, 0, 0);
        return;
    }
    if (trackedCoveringWindow_ == window && trackedCoveringProcess_ == pid && trackedCoveringThread_ == tid)
        return;
    UnhookTrackedCoveringWindow();
    trackedCoveringWindow_ = window;
    trackedCoveringProcess_ = pid;
    trackedCoveringThread_ = tid;
    g_trackedCoveringWindow.store(window, std::memory_order_release);
    constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    coveringWindowHooks_[0] = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, CoveringWindowWinEventProc, pid, tid, flags);
    coveringWindowHooks_[1] = SetWinEventHook(EVENT_OBJECT_HIDE, EVENT_OBJECT_HIDE, nullptr, CoveringWindowWinEventProc, pid, tid, flags);
    coveringWindowHooks_[2] = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, CoveringWindowWinEventProc, pid, tid, flags);
    coveringWindowHooks_[3] = SetWinEventHook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_CLOAKED, nullptr, CoveringWindowWinEventProc, 0, 0, flags);
}
void App::UpdateWinEventHooks(bool enabled) {
    if (options_.smoke || options_.testSession) return;
    if (!controller_ && enabled) return;
    if (enabled == winEventHooksActive_) {
        if (enabled) UpdateTrackedCoveringWindowHook(lastCoveringWindow_);
        return;
    }
    if (enabled) {
        g_winEventController.store(controller_, std::memory_order_release);
        g_coverageCheckPending.store(false, std::memory_order_release);
        constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
        winEventHooks_[0] = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, WinEventProc, 0, 0, flags);
        winEventHooks_[1] = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, WinEventProc, 0, 0, flags);
        winEventHooks_[2] = SetWinEventHook(EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND, nullptr, WinEventProc, 0, 0, flags);
        winEventHooksActive_ = true;
        UpdateTrackedCoveringWindowHook(lastCoveringWindow_);
    } else {
        UnhookTrackedCoveringWindow();
        for (auto& hook : winEventHooks_) {
            if (hook) { UnhookWinEvent(hook); hook = nullptr; }
        }
        g_winEventController.store(nullptr, std::memory_order_release);
        g_coverageCheckPending.store(false, std::memory_order_release);
        winEventHooksActive_ = false;
    }
}
void App::UpdatePolicyTimer() {
    if (!controller_) return;
    UpdateWinEventHooks(ShouldCheckDesktopCoverage());
    const bool needed = NeedsPolicyTimer();
    if (needed == policyTimerActive_) return;
    if (needed) {
        policyTimerActive_ = SetCoalescableTimer(controller_, PolicyTimer, 1000, nullptr, 100) != 0 ||
            SetTimer(controller_, PolicyTimer, 1000, nullptr) != 0;
    } else {
        KillTimer(controller_, PolicyTimer);
        policyTimerActive_ = false;
    }
}
void App::SyncPowerStatus() {
    SYSTEM_POWER_STATUS status{};
    if (!GetSystemPowerStatus(&status)) return;
    policy_.onBattery = status.ACLineStatus == 0;
    policy_.energySaver = status.SystemStatusFlag != 0;
}
std::vector<fs::path> App::EligibleSlideshowWallpapers() const {
    std::vector<fs::path> result;
    result.reserve(resolvedVideos_.size());
    for (const auto& path : resolvedVideos_) {
        if (!IsFile(path)) continue;
        result.push_back(path);
    }
    return result;
}
fs::path App::PickNextSlideshowWallpaper(bool recordHistory) {
    const auto eligible = EligibleSlideshowWallpapers();
    if (eligible.empty()) return {};
    const auto& current = PlaybackPath();
    if (eligible.size() == 1)
        return !current.empty() && SameVideoPath(eligible.front(), current) ? fs::path{} : eligible.front();
    if (settings_.slideshowMode == SlideshowMode::Sequential) {
        const auto found = std::find_if(eligible.begin(), eligible.end(),
            [&](const fs::path& entry) { return !current.empty() && SameVideoPath(entry, current); });
        if (found == eligible.end()) return eligible.front();
        const size_t nextIndex = (static_cast<size_t>(found - eligible.begin()) + 1) % eligible.size();
        return eligible[nextIndex];
    }
    const auto inEligible = [&](const fs::path& path) {
        return std::any_of(eligible.begin(), eligible.end(),
            [&](const fs::path& entry) { return SameVideoPath(entry, path); });
    };
    std::erase_if(slideshowPlayed_, [&](const fs::path& entry) { return !inEligible(entry); });
    const auto inPlayed = [&](const fs::path& path) {
        return std::any_of(slideshowPlayed_.begin(), slideshowPlayed_.end(),
            [&](const fs::path& entry) { return SameVideoPath(entry, path); });
    };
    if (recordHistory && !current.empty() && inEligible(current) && !inPlayed(current))
        slideshowPlayed_.push_back(current);
    std::vector<fs::path> candidates;
    candidates.reserve(eligible.size());
    for (const auto& entry : eligible) {
        if (!current.empty() && SameVideoPath(entry, current)) continue;
        if (!inPlayed(entry)) candidates.push_back(entry);
    }
    if (candidates.empty()) {
        if (recordHistory) {
            slideshowPlayed_.clear();
            if (!current.empty() && inEligible(current)) slideshowPlayed_.push_back(current);
        }
        for (const auto& entry : eligible) {
            if (!current.empty() && SameVideoPath(entry, current)) continue;
            candidates.push_back(entry);
        }
    }
    if (candidates.empty()) return {};
    std::uniform_int_distribution<size_t> dist(0, candidates.size() - 1);
    const auto chosen = candidates[dist(slideshowRng_)];
    if (recordHistory && !inPlayed(chosen)) slideshowPlayed_.push_back(chosen);
    return chosen;
}
bool App::CanAutoAdvanceSlideshow() const {
    if (settings_.slideshowInterval <= 0 || PlaybackPath().empty()) return false;
    if (!pendingVideo_.empty() || audioReloading_ || autoUnloaded_) return false;
    if (policy_.manual || policy_.locked || policy_.displayOff || policy_.suspended) return false;
    if (policy_.fullscreen || policy_.windowCovered) return false;
    if (currentReason_ == PauseReason::OnBattery || currentReason_ == PauseReason::EnergySaver)
        return false;
    return true;
}
void App::ResetSlideshowSchedule() {
    slideshowDeferred_ = false;
    if (settings_.slideshowInterval <= 0 || PlaybackPath().empty()) {
        nextSlideshowAt_ = 0;
    } else {
        const ULONGLONG now = GetTickCount64();
        const ULONGLONG intervalMs = static_cast<ULONGLONG>(settings_.slideshowInterval) * 60'000ULL;
        nextSlideshowAt_ = now + intervalMs;
    }
    UpdateSlideshowTimer();
}
void App::UpdateSlideshowTimer() {
    if (!controller_) return;
    if (options_.smoke || options_.testSession || settings_.slideshowInterval <= 0 || PlaybackPath().empty()) {
        if (slideshowTimerActive_) {
            KillTimer(controller_, SlideshowTimer);
            slideshowTimerActive_ = false;
        }
        nextSlideshowAt_ = 0;
        armedSlideshowAt_ = 0;
        slideshowDeferred_ = false;
        return;
    }
    if (slideshowDeferred_) {
        if (slideshowTimerActive_) {
            KillTimer(controller_, SlideshowTimer);
            slideshowTimerActive_ = false;
            armedSlideshowAt_ = 0;
        }
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (nextSlideshowAt_ == 0) {
        const ULONGLONG intervalMs = static_cast<ULONGLONG>(settings_.slideshowInterval) * 60'000ULL;
        nextSlideshowAt_ = now + intervalMs;
    }
    if (slideshowTimerActive_ && armedSlideshowAt_ == nextSlideshowAt_) return;
    const ULONGLONG remaining = nextSlideshowAt_ > now ? nextSlideshowAt_ - now : 1000ULL;
    const UINT delay = static_cast<UINT>(std::min<ULONGLONG>(remaining, static_cast<ULONGLONG>(USER_TIMER_MAXIMUM)));
    slideshowTimerActive_ = SetCoalescableTimer(controller_, SlideshowTimer, delay, nullptr, 5000) != 0 ||
        SetTimer(controller_, SlideshowTimer, delay, nullptr) != 0;
    armedSlideshowAt_ = slideshowTimerActive_ ? nextSlideshowAt_ : 0;
}
bool App::AdvanceSlideshow(bool manualTrigger) {
    const auto next = PickNextSlideshowWallpaper(true);
    if (next.empty()) {
        if (manualTrigger)
            throw Failure(L"当前轮播范围内没有可切换的其他壁纸。", E_INVALIDARG);
        ResetSlideshowSchedule();
        return false;
    }
    ResetSlideshowSchedule();
    return Apply(next);
}
void App::RefreshPolicy(bool checkAudioNow) {
    policy_.pauseFullscreen = settings_.pauseFullscreen;
    policy_.batteryPolicy = settings_.batteryPolicy;
    const auto& path = PlaybackPath();
    const bool checkCoverage = ShouldCheckDesktopCoverage();
    if (!checkCoverage) lastCoveringWindow_ = nullptr;
    const auto coverage = checkCoverage
        ? GetDesktopCoverage(GetCurrentProcessId(), &lastCoveringWindow_) : DesktopCoverage::None;
    policy_.fullscreen = coverage == DesktopCoverage::Fullscreen;
    policy_.windowCovered = coverage == DesktopCoverage::WorkArea;
    const auto reason = EvaluatePolicy(policy_);
    const bool changed = reason != currentReason_;
    currentReason_ = reason;
    if (settings_.releaseOnCover && settings_.pauseFullscreen &&
        (policy_.fullscreen || policy_.windowCovered) && !path.empty()) {
        if (!autoUnloaded_) {
            const bool restoringAtSignIn = desktopRecovery_ == DesktopRecovery::SignIn;
            const HWND coveringWindow = lastCoveringWindow_;
            double savedPos = 0.0;
            if (wallpaper_ && player_ && player_->IsReady()) {
                const double currentPos = player_->Time();
                if (std::isfinite(currentPos) && currentPos > 0.05) savedPos = currentPos;
            }
            Stop(false);
            lastCoveringWindow_ = coveringWindow;
            if (savedPos > 0.05) {
                autoUnloadResumeTime_ = savedPos;
                autoUnloadResumePath_ = path;
            }
            if (restoringAtSignIn) desktopRecovery_ = DesktopRecovery::SignIn;
            autoUnloaded_ = true;
            UpdateUi();
        }
    } else if (autoUnloaded_) {
        if (!policy_.manual && !policy_.locked && !policy_.displayOff && !policy_.suspended) {
            autoUnloaded_ = false;
            UpdateTrackedCoveringWindowHook(nullptr);
            const double resumeAt = !path.empty() && SameVideoPath(path, autoUnloadResumePath_) ? autoUnloadResumeTime_ : 0.0;
            autoUnloadResumeTime_ = 0.0;
            autoUnloadResumePath_.clear();
            if (desktopRecovery_ != DesktopRecovery::SignIn) {
                try { OpenWallpaper(resumeAt, true); }
                catch (const Failure& error) { FailPlayback(error); }
            }
            UpdateUi();
        }
    } else player_->SetPaused(reason != PauseReason::None);
    const bool checkOtherAudio = ShouldCheckOtherAudio();
    if (!checkOtherAudio) lastAudioSessionCheckAt_ = 0;
    const bool duckAudio = checkOtherAudio ? QueryOtherAudioActive(checkAudioNow) : false;
    if (duckAudio != otherAudioMuted_) {
        otherAudioMuted_ = duckAudio;
        if (wallpaper_ && player_ && player_->HasAudioPipeline()) {
            const auto prefs = settings_.PreferencesFor(path);
            const bool mutedWhileLoading = HasRetainedWallpaper() && !pendingVideo_.empty();
            try { player_->SetMuted(mutedWhileLoading || !prefs.AudioEnabled() || otherAudioMuted_); } catch (...) {}
        }
        UpdateUi();
    }
    if (changed) UpdateUi();
    UpdatePolicyTimer();
    if (slideshowDeferred_ && CanAutoAdvanceSlideshow()) {
        slideshowDeferred_ = false;
        try { AdvanceSlideshow(false); } catch (const Failure&) {}
    } else {
        UpdateSlideshowTimer();
    }
}
void App::ShowFailure(const Failure& error, bool notify, const fs::path& video) {
    failedVideo_ = video;
    failedVideoMissing_ = error.code == MissingWallpaper;
    lastError_ = error.message + L"（" + Hex(error.code) + L"）";
    statusDirty_ = true;
    HWND ui = Library();
    const bool uiVisible = ui && IsWindowVisible(ui) && !IsIconic(ui);
    if (notify && !options_.smoke && !options_.testSession && !uiVisible) Balloon(lastError_, true);
    UpdateUi();
}
void App::HandleFailure(const Failure& error, bool command) {
    statusDirty_ = true;
    if (command) lastCommandError_ = error.message + L"（" + Hex(error.code) + L"）";
    else ShowFailure(error);
}
void App::Command(UINT id) {
    switch (id) {
    case IdPause:
        policy_.manual = !policy_.manual; settings_.manualPaused = policy_.manual; RefreshPolicy(); Save(); UpdateUi(); break;
    case IdMute: {
        const auto& current = PlaybackPath();
        if (current.empty()) break;
        auto prefs = settings_.PreferencesFor(current);
        if (!prefs.AudioEnabled()) {
            prefs.mute = false;
            if (prefs.volume == 0) prefs.volume = 100;
        } else {
            prefs.mute = true;
        }
        SetWallpaperPreferences(current, prefs);
        RefreshPolicy();
        UpdateUi();
        break;
    }
    case IdReveal: {
        const auto& current = PlaybackPath();
        if (!current.empty() && IsFile(current)) RevealInExplorerNative(current);
        break;
    }
    case IdNext:
        AdvanceSlideshow(true);
        break;
    case IdStop: Stop(); break;
    case IdLibrary: ShowLibrary(); break;
    case IdExit:
        exiting_ = true;
        if (const auto window = Library()) PostMessageW(window, WM_CLOSE, 0, 0);
        Stop(false);
        PostQuitMessage(0);
        break;
    default: break;
    }
}
void App::ApplyMenuTheme(bool flushOnly) const {
    if (options_.smoke || options_.testSession) return;
    SetUxMenuTheme(settings_.theme, flushOnly);
}
void App::AddTray() {
    tray_ = {}; tray_.cbSize = sizeof(tray_); tray_.hWnd = controller_; tray_.uID = 1;
    tray_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP; tray_.uCallbackMessage = MsgTray; tray_.hIcon = icon_;
    StringCchCopyW(tray_.szTip, ARRAYSIZE(tray_.szTip), AppName); Shell_NotifyIconW(NIM_ADD, &tray_);
    tray_.uVersion = NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION, &tray_);
}
void App::UpdateTray() {
    if (!tray_.hWnd) return;
    const auto stateText = autoUnloaded_ ? L"资源已释放" :
        wallpaper_ ? currentReason_ == PauseReason::None ? L"正在播放" : L"已暂停" : L"未运行";
    const auto& current = PlaybackPath();
    auto text = std::wstring(AppName) + L" · " + stateText;
    if (!current.empty()) text += L" · " + current.stem().wstring();
    text = TruncateText(std::move(text), ARRAYSIZE(tray_.szTip) - 1);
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
    ApplyMenuTheme(true);
    HMENU menu = CreatePopupMenu();
    const auto& current = PlaybackPath();
    if (!current.empty()) {
        const auto brief = autoUnloaded_ ? L"资源已释放" :
            currentReason_ == PauseReason::None ? L"正在播放" : L"已暂停";
        const auto header = TruncateText(current.stem().wstring(), 32) + L" · " + brief;
        AppendMenuW(menu, MF_STRING | MF_GRAYED | MF_DISABLED, 0, header.c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, IdLibrary, L"打开 WinWallpaper");
    const bool canNext = !PickNextSlideshowWallpaper(false).empty();
    AppendMenuW(menu, MF_STRING | (canNext ? 0 : MF_GRAYED), IdNext, L"下一张壁纸");
    AppendMenuW(menu, MF_STRING | (wallpaper_ || autoUnloaded_ ? 0 : MF_GRAYED), IdPause, policy_.manual ? L"恢复播放" : L"暂停播放");
    if (!current.empty()) {
        const auto prefs = settings_.PreferencesFor(current);
        const UINT muteFlags = MF_STRING | (wallpaper_ || autoUnloaded_ ? 0 : MF_GRAYED) | (!prefs.AudioEnabled() ? MF_CHECKED : 0);
        AppendMenuW(menu, muteFlags, IdMute, L"静音播放");
    }
    if (!current.empty())
        AppendMenuW(menu, MF_STRING | (IsFile(current) ? 0 : MF_GRAYED), IdReveal, L"打开当前壁纸所在位置");
    AppendMenuW(menu, MF_STRING | (wallpaper_ || autoUnloaded_ ? 0 : MF_GRAYED), IdStop, L"取消应用");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr); AppendMenuW(menu, MF_STRING, IdExit, L"退出");
    SetMenuDefaultItem(menu, IdLibrary, FALSE);
    POINT point{}; GetCursorPos(&point); SetForegroundWindow(controller_);
    const UINT command = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, controller_, nullptr));
    DestroyMenu(menu); PostMessageW(controller_, WM_NULL, 0, 0); if (command) Command(command);
}
void App::RestoreSavedWallpaper() {
    if (settings_.active.empty()) return;
    if (options_.tray) {
        ScheduleDesktopRecovery(DesktopRecovery::SignIn, 0);
        return;
    }
    try { Apply(settings_.active); } catch (const Failure& error) { ShowFailure(error); }
}
void App::ScheduleDesktopRecovery(DesktopRecovery reason, ULONGLONG delay) {
    desktopRecovery_ = reason;
    recoveryAttempts_ = 0;
    recoveryAt_ = GetTickCount64() + delay;
    UpdatePolicyTimer();
}
void App::RecoverDesktop() {
    if (desktopRecovery_ == DesktopRecovery::None || autoUnloaded_ || PlaybackPath().empty() || GetTickCount64() < recoveryAt_) return;
    const auto reason = desktopRecovery_;
    desktopRecovery_ = DesktopRecovery::None;
    try {
        OpenWallpaper();
        recoveryAttempts_ = 0;
        UpdateUi();
    } catch (const Failure& error) {
        HandleDesktopRecoveryFailure(reason, error);
    }
    UpdatePolicyTimer();
}
void App::HandleDesktopRecoveryFailure(DesktopRecovery reason, const Failure& error) {
    const bool signIn = reason == DesktopRecovery::SignIn;
    const bool retryable = signIn ? error.code == DesktopNotReady : error.code != MissingWallpaper;
    if (retryable && ++recoveryAttempts_ < DesktopRecoveryAttempts) {
        desktopRecovery_ = reason;
        recoveryAt_ = GetTickCount64() + DesktopRetryDelay;
    } else if (signIn) {
        desktopRecovery_ = DesktopRecovery::None;
        ShowFailure(error, false, PlaybackPath());
    } else {
        FailPlayback(error);
    }
    UpdatePolicyTimer();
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
        if (desktopRecovery_ != DesktopRecovery::SignIn && !autoUnloaded_ && !PlaybackPath().empty()) {
            Stop(false);
            ScheduleDesktopRecovery(DesktopRecovery::Resume, 1500);
        }
        return 0;
    }
    switch (message) {
    case MsgSnapshot:
        if (!statusDirty_ && lparam == 1 && wparam != 0 && wparam == snapshotRevision_ && StartupCacheFresh())
            return 2;
        PublishStatus();
        return lparam == 1 && wparam != 0 && wparam == snapshotRevision_ ? 2 : 1;
    case MsgCoverageCheck:
        g_coverageCheckPending.store(false, std::memory_order_release);
        RefreshPolicy(false);
        return 0;
    case WM_COPYDATA: {
        return ReceiveCommand(ReadCommandPacket(reinterpret_cast<const COPYDATASTRUCT*>(lparam))) ? 1 : 0;
    }
    case WM_TIMER:
        if (wparam == TestTimer && smoke_) { try { smoke_->Tick(); } catch (const Failure& error) { smoke_->Fail(error); } }
        if (wparam == SlideshowTimer) {
            KillTimer(controller_, SlideshowTimer);
            slideshowTimerActive_ = false;
            armedSlideshowAt_ = 0;
            if (settings_.slideshowInterval > 0 && !PlaybackPath().empty()) {
                if (CanAutoAdvanceSlideshow()) {
                    slideshowDeferred_ = false;
                    try { AdvanceSlideshow(false); } catch (const Failure&) {}
                } else {
                    slideshowDeferred_ = true;
                }
            }
            return 0;
        }
        if (wparam == PolicyTimer) {
            RefreshPolicy();
            if (wallpaper_ && player_->IsReady() && !player_->HasSurfacePresented() &&
                (player_->HasVideoFrame() || player_->Time() > 0.05 || (player_->IsPaused() && player_->HasFirstFrameShown()))) {
                try {
                    player_->EnsureSurfacePresented();
                    UpdatePolicyTimer();
                } catch (const Failure& presentError) { FailPlayback(presentError); }
            }
            if ((!pendingVideo_.empty() || audioReloading_) && wallpaper_ && player_->IsReady() &&
                player_->HasPlaybackValidated() &&
                (player_->HasVideoFrame() || player_->Time() > 0.05 || (player_->IsPaused() && player_->HasFirstFrameShown()))) {
                try {
                    player_->EnsureSurfacePresented();
                    CommitWallpaper();
                    UpdateUi();
                } catch (const Failure& commitError) { FailPlayback(commitError); }
            }
            if (playbackReadyBy_ && GetTickCount64() >= playbackReadyBy_)
                FailPlayback(Failure(L"视频加载超时，请检查文件是否可读。", HRESULT_FROM_WIN32(ERROR_TIMEOUT)));
            RecoverDesktop();
        }
        return 0;
    case MsgMedia: {
        if (wparam != generation_) return 0;
        const auto packed = static_cast<UINT64>(lparam); const DWORD code = static_cast<DWORD>(packed);
        const HRESULT error = static_cast<HRESULT>(packed >> 32);
        if (code == MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA) {
            try {
                player_->Ready();
                if (failedVideo_.empty()) lastError_.clear();
                RefreshPolicy(); UpdateUi();
            }
            catch (const Failure& readyError) { FailPlayback(readyError); }
        } else if (code == MF_MEDIA_ENGINE_EVENT_PLAYING || code == MF_MEDIA_ENGINE_EVENT_FRAMESTEPCOMPLETED ||
            code == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY || code == MF_MEDIA_ENGINE_EVENT_SEEKED) {
            try {
                if (player_->HandlePlaybackEvent(code) && (!HasRetainedWallpaper() || player_->HasVideoFrame()))
                    CommitWallpaper();
            }
            catch (const Failure& readyError) { FailPlayback(readyError); }
            UpdateUi();
            UpdatePolicyTimer();
        } else if (code == MF_MEDIA_ENGINE_EVENT_ERROR || code == MF_MEDIA_ENGINE_EVENT_STREAMRENDERINGERROR) {
            FailPlayback(Failure(L"视频无法播放，请检查文件或尝试 H.264 编码的 MP4。", FAILED(error) ? error : E_FAIL));
        } else if (code == MF_MEDIA_ENGINE_EVENT_RESOURCELOST) {
            if (!pendingVideo_.empty() || audioReloading_) FailPlayback(Failure(L"加载视频时显卡设备不可用。", FAILED(error) ? error : E_FAIL));
            else { Stop(false); ScheduleDesktopRecovery(DesktopRecovery::Resume, 1500); }
        } else UpdateUi();
        return 0;
    }
    case MsgRescanReady:
        CompleteAsyncRescan();
        return 0;
    case WM_SETTINGCHANGE:
        ApplyMenuTheme(true);
        return 0;
    case MsgTray:
        if (LOWORD(lparam) == WM_CONTEXTMENU || LOWORD(lparam) == WM_RBUTTONUP) TrayMenu();
        else if (LOWORD(lparam) == NIN_SELECT || LOWORD(lparam) == NIN_KEYSELECT) ShowLibrary(); return 0;
    case MsgWallpaperLost:
        if (retained_.player && wparam == retained_.generation) {
            DiscardRetainedWallpaper();
            return 0;
        }
        if (wparam == generation_ && !stopping_ && !exiting_ && !autoUnloaded_ && !PlaybackPath().empty()) {
            Stop(false);
            ScheduleDesktopRecovery(DesktopRecovery::Resume, 2000);
        }
        return 0;
    case MsgShow: ShowLibrary(); return 0;
    case MsgPause: if (!policy_.manual) Command(IdPause); return 0;
    case MsgResume: if (policy_.manual) Command(IdPause); return 0;
    case MsgNext: if (!PickNextSlideshowWallpaper(false).empty()) Command(IdNext); return 0;
    case MsgQuit: Command(IdExit); return 0;
    case WM_COMMAND: Command(LOWORD(wparam)); return 0;
    case WM_WTSSESSION_CHANGE:
        if (wparam == WTS_SESSION_LOCK) policy_.locked = true;
        if (wparam == WTS_SESSION_UNLOCK) policy_.locked = false;
        RefreshPolicy(); return 0;
    case WM_POWERBROADCAST:
        if (wparam == PBT_POWERSETTINGCHANGE) {
            const auto* setting = reinterpret_cast<POWERBROADCAST_SETTING*>(lparam);
            if (setting && setting->DataLength >= sizeof(DWORD)) {
                DWORD state{};
                memcpy(&state, setting->Data, sizeof(state));
                if (setting->PowerSetting == GUID_SESSION_DISPLAY_STATUS) policy_.displayOff = state == 0;
                else if (setting->PowerSetting == GUID_ACDC_POWER_SOURCE && !options_.smoke && !options_.testSession)
                    policy_.onBattery = state != PoAc;
                else if (setting->PowerSetting == GUID_POWER_SAVING_STATUS && !options_.smoke && !options_.testSession)
                    policy_.energySaver = state != 0;
            }
        } else if (wparam == PBT_APMPOWERSTATUSCHANGE) {
            if (!options_.smoke && !options_.testSession) SyncPowerStatus();
        } else if (wparam == PBT_APMSUSPEND) policy_.suspended = true;
        else if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND) {
            policy_.suspended = false;
            if (!options_.smoke && !options_.testSession) SyncPowerStatus();
        }
        RefreshPolicy(); return TRUE;
    case WM_DISPLAYCHANGE:
        if (wallpaper_ || HasRetainedWallpaper()) {
            try {
                const auto target = FindDesktop();
                if (wallpaper_ && !player_->MatchesPrimaryAdapter()) {
                    const double resumePos = player_->IsReady() ? player_->Time() : 0.0;
                    CloseLoadedWallpaper();
                    DiscardRetainedWallpaper();
                    audioReloading_ = false;
                    OpenWallpaperOn(target, resumePos);
                    UpdateUi();
                } else {
                    if (HasRetainedWallpaper()) {
                        AttachToDesktop(retained_.window, target);
                        retained_.player->Resize(true);
                    }
                    if (wallpaper_) {
                        AttachToDesktop(wallpaper_, target, HasRetainedWallpaper() ? retained_.window : nullptr);
                        player_->Resize(true);
                    }
                }
            } catch (const Failure&) {
                if (desktopRecovery_ != DesktopRecovery::SignIn && !autoUnloaded_ && !PlaybackPath().empty()) {
                    Stop(false);
                    ScheduleDesktopRecovery(DesktopRecovery::Resume, 1500);
                }
            }
        }
        return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if (wparam) Command(IdExit); return 0;
    default: return DefWindowProcW(window, message, wparam, lparam);
    }
}
LRESULT CALLBACK App::WallpaperProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCREATE) SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams));
    auto* self = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    Player* player = nullptr;
    UINT generation = 0;
    if (self && window == self->wallpaper_) {
        player = self->player_.get();
        generation = self->generation_;
    } else if (self && window == self->retained_.window) {
        player = self->retained_.player.get();
        generation = self->retained_.generation;
    }
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_DESTROY && player && !self->stopping_ && !self->exiting_)
        PostMessageW(self->controller_, MsgWallpaperLost, generation, 0);
    return DefWindowProcW(window, message, wparam, lparam);
}
}
