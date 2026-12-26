#pragma once
#include "Common.h"
#include "Protocol.h"
namespace qj {
enum class FitMode { Fill, Fit, Stretch };
struct WallpaperPreferences {
    bool mute{true};
    FitMode fit{FitMode::Fill};
    int volume{100};
};
struct WallpaperOptions {
    fs::path path;
    WallpaperPreferences preferences;
};
struct Settings {
    std::vector<fs::path> videos;
    std::vector<fs::path> folders;
    std::vector<fs::path> excluded;
    fs::path active;
    // Retained only as migration defaults for settings from older versions.
    bool mute{true};
    bool pauseFullscreen{true};
    bool releaseOnCover{};
    bool manualPaused{};
    FitMode fit{FitMode::Fill};
    std::vector<WallpaperOptions> wallpaperOptions;
    WallpaperPreferences PreferencesFor(const fs::path& path) const;
    void SetPreferences(const fs::path& path, WallpaperPreferences preferences, bool requireInVideos = true);
    void ForgetPreferences(const fs::path& path);
    static Settings Load(const fs::path& directory);
    void Save(const fs::path& directory) const;
};
fs::path DefaultDataDirectory();
fs::path NormalizeWallpaperPath(const fs::path& path);
fs::path NormalizeFolderPath(const fs::path& path);
bool IsPathUnderFolder(const fs::path& file, const fs::path& folder);
bool SameVideoPath(const fs::path& left, const fs::path& right);
enum class StartupState { Disabled, Current, NeedsUpdate };
inline constexpr wchar_t StartupRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
StartupState ReadStartupState(const wchar_t* runKey = StartupRunKey);
void SetStartupEnabled(bool enabled, const wchar_t* runKey = StartupRunKey);
}
