#include "App.h"
#include "SmokeTest.h"
#include "resource.h"
#include <commctrl.h>
#include <wtsapi32.h>
#include <powrprof.h>
#include <dbt.h>
#include <strsafe.h>
#include <utility>

namespace qj {
namespace {
constexpr UINT_PTR PolicyTimer = 1, TestTimer = 2;
constexpr ULONGLONG PlaybackLoadTimeout = 15000;
constexpr ULONGLONG DesktopRetryDelay = 3000;
constexpr UINT DesktopRecoveryAttempts = 3;
const HRESULT MissingWallpaper = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
HICON MakeIcon() {
    HICON icon{};
    Check(LoadIconMetric(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP_ICON), LIM_SMALL, &icon), L"加载应用图标失败");
    return icon;
}
void EnableDarkMenus(bool flushOnly = false) {
    static HMODULE uxtheme = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!uxtheme) return;
    using SetPreferredAppModeFn = int(WINAPI*)(int);
    using FlushMenuThemesFn = void(WINAPI*)();
    if (!flushOnly) {
        if (auto setMode = reinterpret_cast<SetPreferredAppModeFn>(GetProcAddress(uxtheme, MAKEINTRESOURCEA(135))))
            setMode(1); // AllowDark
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
bool IsReparsePoint(const fs::path& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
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
}
App::App(Options options) : options_(std::move(options)) {
    dataDirectory_ = options_.smoke ? options_.reportDirectory / L"data" :
        options_.dataDirectory.empty() ? DefaultDataDirectory() : options_.dataDirectory;
    settings_ = options_.smoke ? Settings{} : Settings::Load(dataDirectory_);
    RebuildLibrary();
    policy_.manual = settings_.manualPaused;
    policy_.pauseFullscreen = settings_.pauseFullscreen;
    icon_ = MakeIcon();
}
App::~App() {
    UpdateWinEventHooks(false);
    Stop(false);
    if (policyTimerActive_ && controller_) KillTimer(controller_, PolicyTimer);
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
    if (!options_.smoke && !options_.testSession) EnableDarkMenus(false);
    const auto controllerClass = options_.smoke ? L"Wallpaper.Controller.Smoke" : options_.testSession ? L"Wallpaper.Controller.UITest" : ControllerClass;
    controller_ = CreateWindowExW(WS_EX_TOOLWINDOW, controllerClass, AppName, WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), this);
    CheckWin(controller_ != nullptr, L"创建控制窗口失败");
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    if (!options_.smoke && !options_.testSession) AddTray();
    WTSRegisterSessionNotification(controller_, NOTIFY_FOR_THIS_SESSION);
    sessionPowerNotify_ = RegisterPowerSettingNotification(controller_, &GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);
    if (options_.smoke) {
        smoke_ = std::make_unique<SmokeTest>(*this, options_.reportDirectory);
        SetTimer(controller_, TestTimer, 200, nullptr);
        try { Import({options_.video}); } catch (const Failure& error) { ShowFailure(error, false); }
    } else {
        RestoreSavedWallpaper();
        if (!options_.background && !options_.tray) ShowLibrary();
    }
    UpdatePolicyTimer();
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
    if (player_->IsImage() && currentReason_ == PauseReason::None)
        return L"正在显示 · " + std::to_wstring(player_->Width()) + L" × " + std::to_wstring(player_->Height());
    switch (currentReason_) {
    case PauseReason::Manual: return L"已手动暂停";
    case PauseReason::Locked: return L"已暂停 · Windows 已锁定";
    case PauseReason::DisplayOff: return L"已暂停 · 显示器已关闭";
    case PauseReason::Suspended: return L"已暂停 · 系统正在休眠";
    case PauseReason::Fullscreen: return L"已自动暂停 · 主屏有全屏应用";
    case PauseReason::WindowCovered: return L"已自动暂停 · 主屏被窗口覆盖";
    default: {
        const auto prefs = settings_.PreferencesFor(PlaybackPath());
        const auto audioSuffix = !prefs.AudioEnabled() ? L" · 静音循环" :
            prefs.volume < 100 ? L" · 音量 " + std::to_wstring(prefs.volume) + L"% · 循环播放" :
            L" · 循环播放";
        return L"正在播放 · " + std::to_wstring(player_->Width()) + L" × " + std::to_wstring(player_->Height()) + audioSuffix;
    }
    }
}
void App::UpdateUi() { statusDirty_ = true; UpdateTray(); }
bool App::InLibrary(const fs::path& path) const {
    return std::any_of(resolvedVideos_.begin(), resolvedVideos_.end(), [&](const fs::path& entry) { return SameVideoPath(entry, path); });
}
void App::RebuildLibrary() {
    std::vector<fs::path> resolved;
    std::vector<FolderSourceStatus> statuses;
    const auto contains = [](const std::vector<fs::path>& list, const fs::path& target) {
        return std::any_of(list.begin(), list.end(), [&](const fs::path& entry) { return SameVideoPath(entry, target); });
    };
    for (const auto& entry : settings_.videos) {
        if (!contains(resolved, entry) && resolved.size() < MaxVideos)
            resolved.push_back(entry);
    }
    for (const auto& folder : settings_.folders) {
        FolderSourceStatus status{folder, false, 0, 0};
        if (IsDirectory(folder) && !IsReparsePoint(folder)) {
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
                    if (entry.is_symlink(itemEc) || IsReparsePoint(entry.path()))
                        it.disable_recursion_pending();
                } else if (!itemEc && entry.is_regular_file(itemEc)) {
                    const auto& candidate = entry.path();
                    if (IsImage(candidate) || IsVideo(candidate)) {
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
                if (contains(settings_.excluded, file)) continue;
                if (IsImage(file)) ++status.imageCount;
                else ++status.videoCount;
                if (!contains(resolved, file) && resolved.size() < MaxVideos)
                    resolved.push_back(file);
            }
        }
        statuses.push_back(std::move(status));
    }
    resolvedVideos_ = std::move(resolved);
    folderStatuses_ = std::move(statuses);
    statusDirty_ = true;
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
        if (!IsDirectory(normalized)) { ++result.unavailable; continue; }
        if (contains(next.folders, normalized)) { ++result.duplicate; continue; }
        if (next.folders.size() >= MaxFolders) { ++result.full; continue; }
        next.folders.push_back(normalized);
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
    }
    importResult_ = result;
    statusDirty_ = true;
    if (wasEmpty && resolvedVideos_.size() == 1) Apply(resolvedVideos_.front());
}
void App::RemoveFolder(const fs::path& folder) {
    const auto normalized = NormalizeFolderPath(folder);
    auto next = settings_;
    const auto found = std::find_if(next.folders.begin(), next.folders.end(),
        [&](const fs::path& entry) { return SameVideoPath(entry, normalized); });
    if (found == next.folders.end()) throw Failure(L"未找到该壁纸文件夹", E_INVALIDARG);
    const auto previous = resolvedVideos_;
    next.folders.erase(found);
    std::erase_if(next.excluded, [&](const fs::path& file) { return IsPathUnderFolder(file, normalized); });
    const auto oldSettings = settings_;
    const auto oldResolved = resolvedVideos_;
    const auto oldStatuses = folderStatuses_;
    settings_ = next;
    RebuildLibrary();
    const bool activeRemoved = !next.active.empty() && !InLibrary(next.active);
    const bool pendingRemoved = !pendingVideo_.empty() && !InLibrary(pendingVideo_);
    if (activeRemoved) {
        next.active.clear();
        if (pendingVideo_.empty()) next.manualPaused = false;
    }
    for (const auto& entry : previous) {
        if (!InLibrary(entry)) next.ForgetPreferences(entry);
    }
    try {
        next.Save(dataDirectory_);
    } catch (...) {
        settings_ = oldSettings;
        resolvedVideos_ = oldResolved;
        folderStatuses_ = oldStatuses;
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
            if (!player_->IsImage() && player_->HasAudioPipeline() != prefs.AudioEnabled())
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
        if (!player_->IsImage() && player_->HasAudioPipeline() != prefs.AudioEnabled())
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
void App::OpenWallpaper(double startTime) {
    const auto& path = PlaybackPath();
    if (!IsFile(path)) throw Failure(L"找不到原壁纸文件，请重新定位。", MissingWallpaper);
    OpenWallpaperOn(FindDesktop(), startTime);
}
void App::OpenWallpaperOn(const DesktopTarget& target, double startTime) {
    const auto& path = PlaybackPath();
    const DWORD style = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT |
        (IsImage(path) ? 0UL : WS_EX_NOREDIRECTIONBITMAP);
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
        const bool tempMute = HasRetainedWallpaper() && preferences.AudioEnabled();
        player_->Open(wallpaper_, controller_, generation_, path, wantMute, preferences.fit,
            preferences.volume, tempMute, startTime);
        player_->SetPaused(currentReason_ != PauseReason::None);
        if (player_->IsImage()) {
            if (player_->IsReady()) {
                UpdateWindow(wallpaper_);
                CommitWallpaper();
            } else if (!pendingVideo_.empty()) {
                playbackReadyBy_ = GetTickCount64() + PlaybackLoadTimeout;
                UpdatePolicyTimer();
            }
        } else if (!pendingVideo_.empty() || audioReloading_) {
            playbackReadyBy_ = GetTickCount64() + PlaybackLoadTimeout;
            UpdatePolicyTimer();
        }
    } catch (...) { CloseLoadedWallpaper(); throw; }
}
void App::ReloadAudioMode() {
    if (!wallpaper_ || player_->IsImage() || autoUnloaded_) return;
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
    if (!pendingVideo_.empty()) {
        auto next = settings_;
        next.active = pendingVideo_;
        if (IsImage(next.active)) {
            next.manualPaused = false;
            policy_.manual = false;
        } else {
            const auto prefs = next.PreferencesFor(next.active);
            player_->SetVolume(prefs.volume);
            player_->SetMuted(!prefs.AudioEnabled());
        }
        next.Save(dataDirectory_);
        settings_ = std::move(next);
        pendingVideo_.clear();
    } else {
        const auto prefs = settings_.PreferencesFor(settings_.active);
        player_->SetVolume(prefs.volume);
        player_->SetMuted(!prefs.AudioEnabled());
    }
    audioReloading_ = false;
    playbackReadyBy_ = 0;
    DiscardRetainedWallpaper();
    statusDirty_ = true;
    UpdatePolicyTimer();
}
void App::Stop(bool clearActive) {
    stopping_ = true;
    audioReloading_ = false;
    CloseLoadedWallpaper();
    DiscardRetainedWallpaper();
    stopping_ = false; desktopRecovery_ = DesktopRecovery::None; autoUnloaded_ = false;
    lastCoveringWindow_ = nullptr;
    if (clearActive) {
        pendingVideo_.clear(); settings_.active.clear(); failedVideo_.clear(); lastError_.clear(); lastCommandError_.clear();
        settings_.manualPaused = false; policy_.manual = false;
        Save(); UpdateUi();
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
void App::Save() { settings_.Save(dataDirectory_); }
bool App::ShouldCheckDesktopCoverage() const {
    const auto& path = PlaybackPath();
    if (path.empty() || IsImage(path) || !settings_.pauseFullscreen) return false;
    if (policy_.locked || policy_.displayOff || policy_.suspended) return false;
    if (policy_.manual && (!settings_.releaseOnCover || autoUnloaded_)) return false;
    return true;
}
bool App::NeedsPolicyTimer() const {
    if (playbackReadyBy_ != 0) return true;
    if (desktopRecovery_ != DesktopRecovery::None && !autoUnloaded_ && !PlaybackPath().empty()) return true;
    return ShouldCheckDesktopCoverage();
}
void CALLBACK App::WinEventProc(HWINEVENTHOOK, DWORD, HWND, LONG idObject, LONG, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW) return;
    if (HWND controller = g_winEventController.load(std::memory_order_acquire)) {
        if (!g_coverageCheckPending.exchange(true, std::memory_order_acq_rel))
            PostMessageW(controller, MsgCoverageCheck, 0, 0);
    }
}
void App::UpdateWinEventHooks(bool enabled) {
    if (options_.smoke || options_.testSession) return;
    if (!controller_ && enabled) return;
    if (enabled == winEventHooksActive_) return;
    if (enabled) {
        g_winEventController.store(controller_, std::memory_order_release);
        g_coverageCheckPending.store(false, std::memory_order_release);
        constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
        winEventHooks_[0] = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, WinEventProc, 0, 0, flags);
        winEventHooks_[1] = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, WinEventProc, 0, 0, flags);
        winEventHooks_[2] = SetWinEventHook(EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND, nullptr, WinEventProc, 0, 0, flags);
        winEventHooksActive_ = true;
    } else {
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
void App::RefreshPolicy() {
    policy_.pauseFullscreen = settings_.pauseFullscreen;
    const auto& path = PlaybackPath();
    const bool staticWallpaper = !path.empty() && IsImage(path);
    const bool checkCoverage = ShouldCheckDesktopCoverage();
    if (!checkCoverage) lastCoveringWindow_ = nullptr;
    const auto coverage = checkCoverage
        ? GetDesktopCoverage(GetCurrentProcessId(), &lastCoveringWindow_) : DesktopCoverage::None;
    policy_.fullscreen = coverage == DesktopCoverage::Fullscreen;
    policy_.windowCovered = coverage == DesktopCoverage::WorkArea;
    const auto reason = staticWallpaper ? PauseReason::None : EvaluatePolicy(policy_);
    const bool changed = reason != currentReason_;
    currentReason_ = reason;
    if (!staticWallpaper && settings_.releaseOnCover && settings_.pauseFullscreen &&
        (policy_.fullscreen || policy_.windowCovered) && !path.empty()) {
        if (!autoUnloaded_) {
            const bool restoringAtSignIn = desktopRecovery_ == DesktopRecovery::SignIn;
            Stop(false);
            if (restoringAtSignIn) desktopRecovery_ = DesktopRecovery::SignIn;
            autoUnloaded_ = true;
            UpdateUi();
        }
    } else if (autoUnloaded_) {
        if (!policy_.manual && !policy_.locked && !policy_.displayOff && !policy_.suspended) {
            autoUnloaded_ = false;
            if (desktopRecovery_ != DesktopRecovery::SignIn) {
                try { OpenWallpaper(); }
                catch (const Failure& error) { FailPlayback(error); }
            }
            UpdateUi();
        }
    } else player_->SetPaused(reason != PauseReason::None);
    if (changed) UpdateUi();
    UpdatePolicyTimer();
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
        if (IsImage(PlaybackPath())) break;
        policy_.manual = !policy_.manual; settings_.manualPaused = policy_.manual; RefreshPolicy(); Save(); UpdateUi(); break;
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
void App::AddTray() {
    tray_ = {}; tray_.cbSize = sizeof(tray_); tray_.hWnd = controller_; tray_.uID = 1;
    tray_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP; tray_.uCallbackMessage = MsgTray; tray_.hIcon = icon_;
    StringCchCopyW(tray_.szTip, ARRAYSIZE(tray_.szTip), AppName); Shell_NotifyIconW(NIM_ADD, &tray_);
    tray_.uVersion = NOTIFYICON_VERSION_4; Shell_NotifyIconW(NIM_SETVERSION, &tray_);
}
void App::UpdateTray() {
    if (!tray_.hWnd) return;
    const auto stateText = autoUnloaded_ ? L"资源已释放" :
        wallpaper_ ? currentReason_ == PauseReason::None ? (player_->IsImage() ? L"正在显示" : L"正在播放") : L"已暂停" : L"未运行";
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
    if (!options_.smoke && !options_.testSession) EnableDarkMenus(true);
    HMENU menu = CreatePopupMenu();
    const auto& current = PlaybackPath();
    if (!current.empty()) {
        const auto brief = autoUnloaded_ ? L"资源已释放" :
            currentReason_ == PauseReason::None ? (IsImage(current) ? L"正在显示" : L"正在播放") : L"已暂停";
        const auto header = TruncateText(current.stem().wstring(), 32) + L" · " + brief;
        AppendMenuW(menu, MF_STRING | MF_GRAYED | MF_DISABLED, 0, header.c_str());
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(menu, MF_STRING, IdLibrary, L"打开 WinWallpaper");
    if (!IsImage(PlaybackPath()))
        AppendMenuW(menu, MF_STRING | (wallpaper_ || autoUnloaded_ ? 0 : MF_GRAYED), IdPause, policy_.manual ? L"恢复播放" : L"暂停播放");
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
        RefreshPolicy();
        return 0;
    case WM_COPYDATA: {
        return ReceiveCommand(ReadCommandPacket(reinterpret_cast<const COPYDATASTRUCT*>(lparam))) ? 1 : 0;
    }
    case WM_TIMER:
        if (wparam == TestTimer && smoke_) { try { smoke_->Tick(); } catch (const Failure& error) { smoke_->Fail(error); } }
        if (wparam == PolicyTimer) {
            RefreshPolicy();
            if ((!pendingVideo_.empty() || audioReloading_) && wallpaper_ && player_->IsReady() &&
                !player_->IsImage() && player_->HasPlaybackValidated() &&
                (player_->HasVideoFrame() || player_->Time() > 0.05 || (player_->IsPaused() && player_->HasFirstFrameShown()))) {
                try {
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
            code == MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY) {
            try {
                if (player_->HandlePlaybackEvent(code) && (!HasRetainedWallpaper() || player_->HasVideoFrame()))
                    CommitWallpaper();
            }
            catch (const Failure& readyError) { FailPlayback(readyError); }
            UpdateUi();
        } else if (code == MF_MEDIA_ENGINE_EVENT_ERROR || code == MF_MEDIA_ENGINE_EVENT_STREAMRENDERINGERROR) {
            FailPlayback(Failure(L"视频无法播放，请检查文件或尝试 H.264 编码的 MP4。", FAILED(error) ? error : E_FAIL));
        } else if (code == MF_MEDIA_ENGINE_EVENT_RESOURCELOST) {
            if (!pendingVideo_.empty() || audioReloading_) FailPlayback(Failure(L"加载视频时显卡设备不可用。", FAILED(error) ? error : E_FAIL));
            else { Stop(false); ScheduleDesktopRecovery(DesktopRecovery::Resume, 1500); }
        } else UpdateUi();
        return 0;
    }
    case MsgImageReady: {
        if (wparam != generation_) return 0;
        try {
            player_->FinishImageDecode();
            if (failedVideo_.empty()) lastError_.clear();
            if (wallpaper_) { InvalidateRect(wallpaper_, nullptr, FALSE); UpdateWindow(wallpaper_); }
            CommitWallpaper();
            RefreshPolicy();
            UpdateUi();
        } catch (const Failure& decodeError) {
            FailPlayback(decodeError);
        }
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (!options_.smoke && !options_.testSession) EnableDarkMenus(true);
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
    case WM_DISPLAYCHANGE:
        if (wallpaper_ || HasRetainedWallpaper()) {
            try {
                const auto target = FindDesktop();
                if (HasRetainedWallpaper()) {
                    AttachToDesktop(retained_.window, target);
                    retained_.player->Resize();
                }
                if (wallpaper_) {
                    AttachToDesktop(wallpaper_, target, HasRetainedWallpaper() ? retained_.window : nullptr);
                    player_->Resize();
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
    if (player && player->IsImage()) {
        if (message == WM_ERASEBKGND) return 1;
        if (message == WM_SIZE) player->Resize();
        if (message == WM_PAINT) {
            PAINTSTRUCT paint{};
            const auto dc = BeginPaint(window, &paint);
            RECT bounds{};
            GetClientRect(window, &bounds);
            player->PaintImage(dc, bounds, &paint.rcPaint);
            EndPaint(window, &paint);
            return 0;
        }
    }
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_DESTROY && player && !self->stopping_ && !self->exiting_)
        PostMessageW(self->controller_, MsgWallpaperLost, generation, 0);
    return DefWindowProcW(window, message, wparam, lparam);
}
}
