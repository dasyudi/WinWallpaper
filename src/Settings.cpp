#include "Settings.h"
#include "FileStore.h"
#include <shlobj.h>
#include <shellapi.h>
#include <memory>

namespace qj {
namespace {
constexpr wchar_t RunValue[] = L"DynamicWallpaper";
std::wstring Read(const fs::path& file, const wchar_t* section, const wchar_t* key) {
    std::wstring buffer(32768, L'\0');
    buffer.resize(GetPrivateProfileStringW(section, key, L"", buffer.data(),
        static_cast<DWORD>(buffer.size()), file.c_str()));
    return buffer;
}
int ParseVolume(const std::wstring& raw, int fallback = 100) {
    if (raw.empty() || raw.size() > 3 || !std::all_of(raw.begin(), raw.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }))
        return fallback;
    const int value = std::stoi(raw);
    return value >= 0 && value <= 100 ? value : fallback;
}
}
fs::path NormalizeWallpaperPath(const fs::path& path) {
    const auto& text = path.native();
    if (text.empty() || text.size() > MaxPathCharacters || !path.is_absolute() || (!IsVideo(path) && !IsImage(path)) ||
        std::any_of(text.begin(), text.end(), [](wchar_t ch) { return ch < L' ' || ch == L'"'; }))
        throw Failure(L"壁纸路径无效，请重新导入本地图片或视频", E_INVALIDARG);
    return path.lexically_normal();
}
fs::path NormalizeFolderPath(const fs::path& path) {
    const auto& text = path.native();
    if (text.empty() || text.size() > MaxPathCharacters || !path.is_absolute() ||
        std::any_of(text.begin(), text.end(), [](wchar_t ch) { return ch < L' ' || ch == L'"'; }))
        throw Failure(L"文件夹路径无效，请选择本地文件夹", E_INVALIDARG);
    auto normalized = path.lexically_normal().wstring();
    while (normalized.size() > 3 && (normalized.back() == L'\\' || normalized.back() == L'/'))
        normalized.pop_back();
    if (normalized.size() == 2 && normalized[1] == L':') normalized.push_back(L'\\');
    return normalized;
}
bool IsPathUnderFolder(const fs::path& file, const fs::path& folder) {
    const auto fileText = file.lexically_normal().wstring();
    const auto folderText = folder.lexically_normal().wstring();
    if (folderText.empty() || fileText.size() <= folderText.size()) return false;
    if (CompareStringOrdinal(fileText.c_str(), static_cast<int>(folderText.size()),
        folderText.c_str(), static_cast<int>(folderText.size()), TRUE) != CSTR_EQUAL)
        return false;
    return folderText.back() == L'\\' || folderText.back() == L'/' ||
        fileText[folderText.size()] == L'\\' || fileText[folderText.size()] == L'/';
}
bool SameVideoPath(const fs::path& left, const fs::path& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}
fs::path DefaultDataDirectory() {
    PWSTR folder{};
    Check(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &folder), L"读取设置目录失败");
    const fs::path result = fs::path(folder) / L"DynamicWallpaper";
    CoTaskMemFree(folder);
    return result;
}
Settings Settings::Load(const fs::path& directory) {
    Settings value;
    const auto file = directory / L"settings.ini";
    value.mute = Read(file, L"General", L"Mute") != L"0";
    value.pauseFullscreen = Read(file, L"General", L"PauseFullscreen") != L"0";
    value.releaseOnCover = Read(file, L"General", L"ReleaseOnCover") == L"1";
    value.manualPaused = Read(file, L"General", L"ManualPaused") == L"1";
    const auto fit = Read(file, L"General", L"Fit");
    if (fit == L"1") value.fit = FitMode::Fit;
    if (fit == L"2") value.fit = FitMode::Stretch;
    value.active = Read(file, L"General", L"Active");
    const UINT count = std::min(GetPrivateProfileIntW(L"Library", L"Count", 0, file.c_str()), static_cast<UINT>(MaxVideos));
    for (UINT i = 0; i < count; ++i) {
        const auto path = Read(file, L"Library", std::to_wstring(i).c_str());
        try {
            const auto normalized = NormalizeWallpaperPath(path);
            if (std::none_of(value.videos.begin(), value.videos.end(), [&](const fs::path& entry) { return SameVideoPath(entry, normalized); })) {
                value.videos.push_back(normalized);
                WallpaperPreferences preferences{value.mute, value.fit};
                const auto section = L"Wallpaper" + std::to_wstring(i);
                const auto muted = Read(file, section.c_str(), L"Mute");
                if (muted == L"0" || muted == L"1") preferences.mute = muted == L"1";
                const auto mode = Read(file, section.c_str(), L"Fit");
                if (mode.size() == 1 && mode[0] >= L'0' && mode[0] <= L'2') preferences.fit = static_cast<FitMode>(mode[0] - L'0');
                preferences.volume = ParseVolume(Read(file, section.c_str(), L"Volume"), 100);
                value.wallpaperOptions.push_back({normalized, preferences});
            }
        } catch (const Failure&) { /* Ignore invalid entries without losing the remaining library. */ }
    }
    const UINT folderCount = std::min(GetPrivateProfileIntW(L"Folders", L"Count", 0, file.c_str()), static_cast<UINT>(MaxFolders));
    for (UINT i = 0; i < folderCount; ++i) {
        try {
            const auto normalized = NormalizeFolderPath(Read(file, L"Folders", std::to_wstring(i).c_str()));
            if (std::none_of(value.folders.begin(), value.folders.end(), [&](const fs::path& entry) { return SameVideoPath(entry, normalized); }))
                value.folders.push_back(normalized);
        } catch (const Failure&) {}
    }
    const UINT excludedCount = std::min(GetPrivateProfileIntW(L"Excluded", L"Count", 0, file.c_str()), static_cast<UINT>(MaxVideos));
    for (UINT i = 0; i < excludedCount; ++i) {
        try {
            const auto normalized = NormalizeWallpaperPath(Read(file, L"Excluded", std::to_wstring(i).c_str()));
            if (std::none_of(value.excluded.begin(), value.excluded.end(), [&](const fs::path& entry) { return SameVideoPath(entry, normalized); }))
                value.excluded.push_back(normalized);
        } catch (const Failure&) {}
    }
    const UINT prefCount = std::min(GetPrivateProfileIntW(L"WallpaperPrefs", L"Count", 0, file.c_str()), static_cast<UINT>(MaxVideos));
    for (UINT i = 0; i < prefCount; ++i) {
        try {
            const auto section = L"WallpaperPref" + std::to_wstring(i);
            const auto normalized = NormalizeWallpaperPath(Read(file, section.c_str(), L"Path"));
            WallpaperPreferences preferences{value.mute, value.fit, 100};
            const auto muted = Read(file, section.c_str(), L"Mute");
            if (muted == L"0" || muted == L"1") preferences.mute = muted == L"1";
            const auto mode = Read(file, section.c_str(), L"Fit");
            if (mode.size() == 1 && mode[0] >= L'0' && mode[0] <= L'2') preferences.fit = static_cast<FitMode>(mode[0] - L'0');
            preferences.volume = ParseVolume(Read(file, section.c_str(), L"Volume"), 100);
            const auto existing = std::find_if(value.wallpaperOptions.begin(), value.wallpaperOptions.end(),
                [&](const WallpaperOptions& option) { return SameVideoPath(option.path, normalized); });
            if (existing == value.wallpaperOptions.end()) value.wallpaperOptions.push_back({normalized, preferences});
            else existing->preferences = preferences;
        } catch (const Failure&) {}
    }
    try { value.active = NormalizeWallpaperPath(value.active); } catch (const Failure&) { value.active.clear(); }
    const auto active = std::find_if(value.videos.begin(), value.videos.end(), [&](const fs::path& entry) { return SameVideoPath(entry, value.active); });
    if (active != value.videos.end()) {
        value.active = *active;
    } else if (!value.active.empty()) {
        const bool inFolder = std::any_of(value.folders.begin(), value.folders.end(),
            [&](const fs::path& folder) { return IsPathUnderFolder(value.active, folder); });
        const bool isExcluded = std::any_of(value.excluded.begin(), value.excluded.end(),
            [&](const fs::path& entry) { return SameVideoPath(entry, value.active); });
        if (!inFolder || isExcluded) value.active.clear();
    }
    return value;
}
void Settings::Save(const fs::path& directory) const {
    if (videos.size() > MaxVideos) throw Failure(L"壁纸库最多保存 500 项", E_BOUNDS);
    if (folders.size() > MaxFolders) throw Failure(L"最多添加 50 个壁纸文件夹", E_BOUNDS);
    if (!active.empty()) NormalizeWallpaperPath(active);
    std::wostringstream output;
    output << L'\xFEFF' << L"[General]\r\nMute=" << (mute ? 1 : 0)
        << L"\r\nPauseFullscreen=" << (pauseFullscreen ? 1 : 0)
        << L"\r\nReleaseOnCover=" << (releaseOnCover ? 1 : 0)
        << L"\r\nManualPaused=" << (manualPaused ? 1 : 0)
        << L"\r\nFit=" << static_cast<int>(fit) << L"\r\nActive=" << active.native()
        << L"\r\n[Library]\r\nCount=" << videos.size() << L"\r\n";
    for (size_t i = 0; i < videos.size(); ++i)
        output << i << L'=' << NormalizeWallpaperPath(videos[i]).native() << L"\r\n";
    for (size_t i = 0; i < videos.size(); ++i) {
        const auto preferences = PreferencesFor(videos[i]);
        output << L"[Wallpaper" << i << L"]\r\nMute=" << (preferences.mute ? 1 : 0)
            << L"\r\nFit=" << static_cast<int>(preferences.fit)
            << L"\r\nVolume=" << std::clamp(preferences.volume, 0, 100) << L"\r\n";
    }
    output << L"[Folders]\r\nCount=" << folders.size() << L"\r\n";
    for (size_t i = 0; i < folders.size(); ++i)
        output << i << L'=' << NormalizeFolderPath(folders[i]).native() << L"\r\n";
    output << L"[Excluded]\r\nCount=" << excluded.size() << L"\r\n";
    for (size_t i = 0; i < excluded.size(); ++i)
        output << i << L'=' << NormalizeWallpaperPath(excluded[i]).native() << L"\r\n";
    std::vector<const WallpaperOptions*> folderPrefs;
    for (const auto& option : wallpaperOptions) {
        const bool inVideos = std::any_of(videos.begin(), videos.end(),
            [&](const fs::path& entry) { return SameVideoPath(entry, option.path); });
        if (!inVideos) folderPrefs.push_back(&option);
    }
    if (folderPrefs.size() > MaxVideos) folderPrefs.resize(MaxVideos);
    output << L"[WallpaperPrefs]\r\nCount=" << folderPrefs.size() << L"\r\n";
    for (size_t i = 0; i < folderPrefs.size(); ++i) {
        const auto& option = *folderPrefs[i];
        output << L"[WallpaperPref" << i << L"]\r\nPath=" << NormalizeWallpaperPath(option.path).native()
            << L"\r\nMute=" << (option.preferences.mute ? 1 : 0)
            << L"\r\nFit=" << static_cast<int>(option.preferences.fit)
            << L"\r\nVolume=" << std::clamp(option.preferences.volume, 0, 100) << L"\r\n";
    }
    const auto data = output.str();
    WriteDataFile(directory / L"settings.ini", directory / L"settings.pending.ini",
        {reinterpret_cast<const char*>(data.data()), data.size() * sizeof(wchar_t)});
}
WallpaperPreferences Settings::PreferencesFor(const fs::path& path) const {
    const auto entry = std::find_if(wallpaperOptions.begin(), wallpaperOptions.end(),
        [&](const WallpaperOptions& option) { return SameVideoPath(option.path, path); });
    return entry == wallpaperOptions.end() ? WallpaperPreferences{mute, fit, 100} : entry->preferences;
}
void Settings::SetPreferences(const fs::path& path, WallpaperPreferences preferences, bool requireInVideos) {
    const auto normalized = NormalizeWallpaperPath(path);
    if (requireInVideos && std::none_of(videos.begin(), videos.end(), [&](const fs::path& entry) { return SameVideoPath(entry, normalized); }))
        throw Failure(L"壁纸已从壁纸库移除", E_INVALIDARG);
    if (preferences.fit < FitMode::Fill || preferences.fit > FitMode::Stretch)
        throw Failure(L"画面适配参数无效", E_INVALIDARG);
    if (preferences.volume < 0 || preferences.volume > 100)
        throw Failure(L"音量参数无效", E_INVALIDARG);
    const auto entry = std::find_if(wallpaperOptions.begin(), wallpaperOptions.end(),
        [&](const WallpaperOptions& option) { return SameVideoPath(option.path, normalized); });
    if (entry == wallpaperOptions.end()) wallpaperOptions.push_back({normalized, preferences});
    else entry->preferences = preferences;
}
void Settings::ForgetPreferences(const fs::path& path) {
    std::erase_if(wallpaperOptions, [&](const WallpaperOptions& option) { return SameVideoPath(option.path, path); });
}
StartupState ReadStartupState(const wchar_t* runKey) {
    std::wstring value(32768, L'\0');
    DWORD bytes = static_cast<DWORD>(value.size() * sizeof(wchar_t));
    const auto result = RegGetValueW(HKEY_CURRENT_USER, runKey, RunValue, RRF_RT_REG_SZ, nullptr, value.data(), &bytes);
    if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND) return StartupState::Disabled;
    if (result == ERROR_UNSUPPORTED_TYPE || result == ERROR_MORE_DATA) return StartupState::NeedsUpdate;
    Check(HRESULT_FROM_WIN32(result), L"读取开机启动设置失败");
    value.resize(wcslen(value.c_str()));
    if (value.empty()) return StartupState::NeedsUpdate;
    int count{};
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> arguments(CommandLineToArgvW(value.c_str(), &count), &LocalFree);
    if (!arguments) throw Failure(L"读取开机启动命令失败", HRESULT_FROM_WIN32(GetLastError()));
    const bool hasTrayArgument = count == 2 && std::wstring_view(arguments.get()[1]) == L"--tray";
    const fs::path executable(arguments.get()[0]);
    return hasTrayArgument && executable.is_absolute() && SameVideoPath(executable.lexically_normal(), ExePath())
        ? StartupState::Current : StartupState::NeedsUpdate;
}
void SetStartupEnabled(bool enabled, const wchar_t* runKey) {
    HKEY key{};
    const LSTATUS opened = RegCreateKeyExW(HKEY_CURRENT_USER, runKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    Check(HRESULT_FROM_WIN32(opened), L"设置开机启动失败");
    LSTATUS result;
    if (enabled) {
        const std::wstring value = L"\"" + ExePath().wstring() + L"\" --tray";
        result = RegSetValueExW(key, RunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
            static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    } else {
        result = RegDeleteValueW(key, RunValue);
        if (result == ERROR_FILE_NOT_FOUND) result = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    Check(HRESULT_FROM_WIN32(result), L"设置开机启动失败");
}
}
