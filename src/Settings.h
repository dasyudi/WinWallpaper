#pragma once
#include "Common.h"
#include "Policy.h"
#include "Protocol.h"
#include <array>
namespace qj {
inline constexpr size_t MaxFileIds = MaxVideos * 2 + MaxFolders + MaxExcluded + 16;
inline constexpr int MinPlaybackSpeed = 50;
inline constexpr int MaxPlaybackSpeed = 200;
inline constexpr int DefaultPlaybackSpeed = 100;
inline constexpr int MaxSlideshowInterval = 1440;
enum class FitMode { Fill, Fit, Stretch };
enum class SlideshowMode { Sequential = 0, Random = 1 };
enum class AppTheme { System = 0, Light = 1, Dark = 2 };
struct WallpaperPreferences {
    bool mute{true};
    int volume{100};
    FitMode fit{FitMode::Fill};
    int speed{DefaultPlaybackSpeed};
    bool pinned{};
    bool favorite{};
    bool AudioEnabled() const { return !mute && volume > 0; }
};
struct WallpaperOptions {
    fs::path path;
    WallpaperPreferences preferences;
};
struct FileIdentity {
    ULONGLONG volumeSerial{};
    std::array<unsigned char, 16> fileId{};
    bool valid{};
    bool operator==(const FileIdentity& other) const {
        return valid == other.valid && (!valid || (volumeSerial == other.volumeSerial && fileId == other.fileId));
    }
};
struct FileIdentityEntry {
    fs::path path;
    bool directory{};
    FileIdentity identity;
};
struct Settings {
    std::vector<fs::path> videos;
    std::vector<fs::path> folders;
    std::vector<fs::path> excluded;
    std::vector<fs::path> customOrder;
    fs::path active;
    // Retained only as migration defaults for settings from older versions.
    bool mute{true};
    int volume{100};
    bool pauseFullscreen{true};
    bool releaseOnCover{};
    BatteryPolicy batteryPolicy{BatteryPolicy::PauseOnBatteryOrSaver};
    bool muteOnOtherAudio{true};
    int slideshowInterval{};
    SlideshowMode slideshowMode{SlideshowMode::Sequential};
    AppTheme theme{AppTheme::System};
    bool manualPaused{};
    FitMode fit{FitMode::Fill};
    std::vector<WallpaperOptions> wallpaperOptions;
    std::vector<FileIdentityEntry> fileIds;
    WallpaperPreferences PreferencesFor(const fs::path& path) const;
    WallpaperPreferences PreferencesAt(size_t index) const;
    bool HasPreferences(const fs::path& path) const;
    void SetPreferences(const fs::path& path, WallpaperPreferences preferences, bool requireInVideos = true);
    void ForgetPreferences(const fs::path& path);
    void ReplaceCustomOrderPath(const fs::path& oldPath, const fs::path& newPath);
    void ForgetCustomOrder(const fs::path& path);
    FileIdentity IdentityFor(const fs::path& path, bool directory) const;
    bool SetIdentity(const fs::path& path, bool directory, const FileIdentity& identity);
    bool ForgetIdentity(const fs::path& path, bool directory);
    bool RenameIdentity(const fs::path& oldPath, const fs::path& newPath, bool directory);
    static Settings Load(const fs::path& directory);
    void Save(const fs::path& directory) const;
};
fs::path DefaultDataDirectory();
fs::path NormalizeWallpaperPath(const fs::path& path);
fs::path NormalizeFolderPath(const fs::path& path);
bool IsPathUnderFolder(const fs::path& file, const fs::path& folder);
fs::path RebasePathUnderFolder(const fs::path& file, const fs::path& oldFolder, const fs::path& newFolder);
bool SameVideoPath(const fs::path& left, const fs::path& right);
bool IsInRecycleBin(const fs::path& path);
bool IsNameSurrogateReparseTag(DWORD reparseTag);
bool IsLinkReparsePoint(const fs::path& path);
FileIdentity ReadFileIdentity(const fs::path& path, bool directory);
fs::path ResolveFileByIdentity(const FileIdentity& identity, bool expectDirectory, const fs::path& hintPath = {});
enum class StartupState { Disabled, Current, NeedsUpdate };
inline constexpr wchar_t StartupRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
StartupState ReadStartupState(const wchar_t* runKey = StartupRunKey);
void SetStartupEnabled(bool enabled, const wchar_t* runKey = StartupRunKey);
}
