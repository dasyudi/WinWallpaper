#pragma once
#include "Common.h"
#include "Settings.h"
#include "Player.h"
#include "Desktop.h"
#include "Policy.h"
#include <shellapi.h>
#include <memory>
#include <mutex>
#include <optional>
#include <random>

namespace qj {
struct Options {
    bool tray{}, smoke{}, background{}, testSession{};
    fs::path video, reportDirectory, dataDirectory;
};
class SmokeTest;
class App {
public:
    explicit App(Options options);
    ~App();
    int Run();
    void ShowLibrary();
    bool Apply(const fs::path& path);
    void Stop(bool clearActive = true);
    void RefreshPolicy(bool checkAudioNow = true);
    void UpdateUi();
    void Save();
    void PublishStatus();
    void ShowFailure(const Failure& error, bool notify = true, const fs::path& video = {});
    HWND Controller() const { return controller_; }
    HWND Library() const;
    HWND Wallpaper() const { return wallpaper_; }
    Player& VideoPlayer() { return *player_; }
    const Settings& Configuration() const { return settings_; }
    const std::wstring& LastError() const { return lastError_; }
    friend class SmokeTest;
    friend int RunSettingsTest(const fs::path& directory);
    friend int RunAudioTest(const fs::path& video, const fs::path& directory);
    friend int RunPausedSwitchTest(const fs::path& video, const fs::path& directory);
    friend int RunDesktopSwitchTest(const fs::path& first, const fs::path& second, const fs::path& directory);
private:
    enum class DesktopRecovery { None, Resume, SignIn };
    struct RetainedWallpaper {
        std::unique_ptr<Player> player;
        HWND window{};
        UINT generation{};
    };
    struct FolderSourceStatus {
        fs::path path;
        bool available{};
        size_t videoCount{};
    };
    struct LibraryScanResult {
        Settings settings;
        std::vector<fs::path> resolvedVideos;
        std::vector<FolderSourceStatus> folderStatuses;
        std::vector<bool> standaloneAvailable;
        size_t libraryTruncated{};
        fs::path pendingVideo;
        fs::path failedVideo;
        bool changed{};
        bool clearFailedError{};
        uint64_t mutationSeq{};
    };
    struct AsyncRescanSlot {
        std::mutex lock;
        std::optional<LibraryScanResult> result;
    };
    static LRESULT CALLBACK ControllerProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK WallpaperProc(HWND, UINT, WPARAM, LPARAM);
    static void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static void CALLBACK CoveringWindowWinEventProc(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    static bool IsTrackedCoveringWindowEvent(DWORD event, HWND hwnd, LONG idObject, LONG idChild, HWND tracked);
    static void BuildLibraryIndex(const Settings& settings, std::vector<fs::path>& resolved,
        std::vector<FolderSourceStatus>& statuses, std::vector<bool>& standaloneAvailable, size_t& libraryTruncated);
    static LibraryScanResult ComputeReconcile(Settings next, fs::path nextPending, fs::path nextFailed);
    LRESULT OnController(HWND, UINT, WPARAM, LPARAM);
    void RegisterClasses();
    void RebuildLibrary();
    void ApplyReconcileResult(LibraryScanResult&& result, bool persistChanges = true, bool ignoreSaveFailure = false);
    void ReconcileLibrary(bool persistChanges = true, bool ignoreSaveFailure = false);
    void StartAsyncRescan();
    void CompleteAsyncRescan();
    bool InLibrary(const fs::path& path) const;
    void Import(const std::vector<fs::path>& paths);
    void AddFolders(const std::vector<fs::path>& folders);
    void RemoveFolder(const fs::path& folder);
    void RelocateFolder(const fs::path& oldFolder, const fs::path& newFolder);
    void RestoreExcluded(const fs::path& path);
    void RestoreAllExcluded();
    void Command(UINT id);
    bool ReceiveCommand(const std::wstring& text);
    bool Relocate(const fs::path& oldPath, const fs::path& newPath);
    bool RelocateWallpapers(const std::vector<std::pair<fs::path, fs::path>>& paths, bool batch);
    void ReorderWallpapers(const std::vector<fs::path>& order);
    void SetWallpaperPreferences(const fs::path& path, WallpaperPreferences preferences);
    void ReloadAudioMode();
    void AddTray();
    void ApplyMenuTheme(bool flushOnly = false) const;
    void UpdateTray();
    void TrayMenu();
    void Balloon(const std::wstring& message, bool error = false);
    void RestoreSavedWallpaper();
    void ScheduleDesktopRecovery(DesktopRecovery reason, ULONGLONG delay);
    void RecoverDesktop();
    void HandleDesktopRecoveryFailure(DesktopRecovery reason, const Failure& error);
    bool ApplyWallpaper(const fs::path& path, const DesktopTarget* target);
    void OpenWallpaper(double startTime = 0.0, bool snapToKeyframe = false);
    void OpenWallpaperOn(const DesktopTarget& target, double startTime = 0.0, bool snapToKeyframe = false);
    void RetainCurrentWallpaper();
    void CloseLoadedWallpaper();
    void DiscardRetainedWallpaper();
    bool RestoreRetainedWallpaper();
    bool HasRetainedWallpaper() const;
    void CommitWallpaper();
    void FailPlayback(const Failure& error);
    bool ShouldCheckDesktopCoverage() const;
    bool ShouldCheckOtherAudio() const;
    bool QueryOtherAudioActive(bool force);
    bool NeedsPolicyTimer() const;
    void UpdatePolicyTimer();
    void UpdateWinEventHooks(bool enabled);
    void UpdateTrackedCoveringWindowHook(HWND window);
    void UnhookTrackedCoveringWindow();
    void SyncPowerStatus();
    std::vector<fs::path> EligibleSlideshowWallpapers() const;
    fs::path PickNextSlideshowWallpaper(bool recordHistory = true);
    bool AdvanceSlideshow(bool manualTrigger);
    bool CanAutoAdvanceSlideshow() const;
    void ResetSlideshowSchedule();
    void UpdateSlideshowTimer();
    bool StartupCacheFresh() const;
    StartupState CurrentStartupState();
    const fs::path& PlaybackPath() const { return pendingVideo_.empty() ? settings_.active : pendingVideo_; }
    void HandleFailure(const Failure& error, bool command);
    std::wstring Status() const;
    Options options_;
    fs::path dataDirectory_;
    Settings settings_;
    std::vector<fs::path> resolvedVideos_;
    std::vector<FolderSourceStatus> folderStatuses_;
    std::vector<bool> standaloneAvailable_;
    size_t libraryTruncated_{};
    PolicyState policy_;
    PauseReason currentReason_{PauseReason::None};
    std::unique_ptr<Player> player_ = std::make_unique<Player>();
    RetainedWallpaper retained_;
    HWND controller_{}, wallpaper_{}, lastCoveringWindow_{}, trackedCoveringWindow_{};
    DWORD trackedCoveringProcess_{}, trackedCoveringThread_{};
    HICON icon_{};
    HPOWERNOTIFY sessionPowerNotify_{}, powerSourceNotify_{}, powerSavingNotify_{};
    HWINEVENTHOOK winEventHooks_[3]{};
    HWINEVENTHOOK coveringWindowHooks_[4]{};
    UINT generation_{}, lastGeneration_{}, taskbarCreated_{};
    NOTIFYICONDATAW tray_{};
    bool stopping_{}, exiting_{}, autoUnloaded_{}, policyTimerActive_{}, winEventHooksActive_{};
    bool audioReloading_{}, statusDirty_{true};
    bool otherAudioMuted_{}, testOtherAudioActive_{}, asyncRescanRunning_{};
    bool slideshowTimerActive_{}, slideshowDeferred_{};
    double autoUnloadResumeTime_{};
    fs::path autoUnloadResumePath_;
    uint64_t libraryMutationSeq_{};
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::shared_ptr<AsyncRescanSlot> asyncRescanSlot_ = std::make_shared<AsyncRescanSlot>();
    DesktopRecovery desktopRecovery_{DesktopRecovery::None};
    ULONGLONG recoveryAt_{}, playbackReadyBy_{}, startupCheckedAt_{}, lastAudioSessionCheckAt_{};
    ULONGLONG nextSlideshowAt_{}, armedSlideshowAt_{};
    std::vector<fs::path> slideshowPlayed_;
    std::mt19937_64 slideshowRng_;
    ComPtr<IUnknown> audioEnumerator_;
    UINT recoveryAttempts_{};
    StartupState cachedStartup_{StartupState::Disabled};
    WPARAM snapshotRevision_{};
    fs::path pendingVideo_, failedVideo_;
    bool failedVideoMissing_{};
    struct ImportResult { size_t added{}, duplicate{}, unavailable{}, invalid{}, full{}, foldersAdded{}, truncated{}; } importResult_;
    std::wstring lastError_, lastCommandError_;
    std::string lastSnapshotBody_;
    std::unique_ptr<SmokeTest> smoke_;
};
inline constexpr UINT IdPause = 102, IdStop = 103, IdMute = 104, IdReveal = 105, IdNext = 106, IdLibrary = 109, IdExit = 110;
}
