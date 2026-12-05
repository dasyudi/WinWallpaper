#pragma once
#include "Common.h"
#include "Protocol.h"
namespace qj {
enum class FitMode { Fill, Fit, Stretch };
struct Settings {
    std::vector<fs::path> videos;
    fs::path active;
    bool mute{true};
    bool pauseFullscreen{true};
    bool releaseOnCover{};
    bool manualPaused{};
    FitMode fit{FitMode::Fill};
    static Settings Load(const fs::path& directory);
    void Save(const fs::path& directory) const;
};
fs::path DefaultDataDirectory();
fs::path NormalizeVideoPath(const fs::path& path);
bool SameVideoPath(const fs::path& left, const fs::path& right);
bool IsStartupEnabled();
void SetStartupEnabled(bool enabled);
}
