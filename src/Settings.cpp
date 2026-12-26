#include "Settings.h"
#include "FileStore.h"
#include <shlobj.h>
#include <shellapi.h>
#include <memory>
#include <unordered_map>

namespace qj {
namespace {
constexpr wchar_t RunValue[] = L"DynamicWallpaper";
constexpr DWORD MaxSettingsBytes = 4 * 1024 * 1024;
std::wstring_view TrimIniWhitespace(std::wstring_view text) {
    while (!text.empty() && (text.front() == L' ' || text.front() == L'\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == L' ' || text.back() == L'\t')) text.remove_suffix(1);
    return text;
}
std::wstring LowerIniToken(std::wstring_view text) {
    std::wstring result(text);
    if (!result.empty()) CharLowerBuffW(result.data(), static_cast<DWORD>(result.size()));
    return result;
}
std::unordered_map<std::wstring, std::wstring> LoadIniEntries(const fs::path& file) {
    std::unordered_map<std::wstring, std::wstring> entries;
    const HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return entries;
    LARGE_INTEGER size{};
    std::vector<char> raw;
    bool ok = GetFileSizeEx(handle, &size) && size.QuadPart >= 0 && size.QuadPart <= MaxSettingsBytes;
    if (ok && size.QuadPart > 0) {
        raw.resize(static_cast<size_t>(size.QuadPart));
        DWORD read{};
        ok = ReadFile(handle, raw.data(), static_cast<DWORD>(raw.size()), &read, nullptr) && read == raw.size();
    }
    CloseHandle(handle);
    if (!ok || raw.empty()) return entries;

    std::wstring content;
    if (raw.size() >= 2 && static_cast<unsigned char>(raw[0]) == 0xFF && static_cast<unsigned char>(raw[1]) == 0xFE) {
        content.resize((raw.size() - 2) / sizeof(wchar_t));
        if (!content.empty()) memcpy(content.data(), raw.data() + 2, content.size() * sizeof(wchar_t));
    } else if (raw.size() >= 2 && raw.size() % sizeof(wchar_t) == 0 && std::find(raw.begin(), raw.end(), '\0') != raw.end()) {
        content.resize(raw.size() / sizeof(wchar_t));
        memcpy(content.data(), raw.data(), content.size() * sizeof(wchar_t));
    } else {
        size_t offset = 0;
        if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
            static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) offset = 3;
        const char* source = raw.data() + offset;
        const int bytes = static_cast<int>(raw.size() - offset);
        if (bytes > 0) {
            UINT codePage = CP_UTF8;
            int chars = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, source, bytes, nullptr, 0);
            if (chars <= 0) {
                codePage = CP_ACP;
                chars = MultiByteToWideChar(codePage, 0, source, bytes, nullptr, 0);
            }
            if (chars > 0) {
                content.resize(static_cast<size_t>(chars));
                MultiByteToWideChar(codePage, 0, source, bytes, content.data(), chars);
            }
        }
    }

    std::wstring section;
    std::wstring_view remaining(content);
    while (!remaining.empty()) {
        const auto newline = remaining.find(L'\n');
        auto line = remaining.substr(0, newline);
        remaining = newline == std::wstring_view::npos ? std::wstring_view{} : remaining.substr(newline + 1);
        if (!line.empty() && line.back() == L'\r') line.remove_suffix(1);
        line = TrimIniWhitespace(line);
        if (line.empty() || line.front() == L';') continue;
        if (line.front() == L'[') {
            const auto close = line.find(L']');
            if (close != std::wstring_view::npos) section = LowerIniToken(TrimIniWhitespace(line.substr(1, close - 1)));
            continue;
        }
        if (section.empty()) continue;
        const auto equals = line.find(L'=');
        if (equals == std::wstring_view::npos) continue;
        const auto key = TrimIniWhitespace(line.substr(0, equals));
        if (key.empty()) continue;
        auto value = TrimIniWhitespace(line.substr(equals + 1));
        if (value.size() >= 2 && ((value.front() == L'"' && value.back() == L'"') ||
            (value.front() == L'\'' && value.back() == L'\'')))
            value = value.substr(1, value.size() - 2);
        std::wstring composite;
        composite.reserve(section.size() + 1 + key.size());
        composite.append(section).push_back(L'\n');
        composite.append(LowerIniToken(key));
        entries.try_emplace(std::move(composite), value);
    }
    return entries;
}
std::wstring ReadIni(const std::unordered_map<std::wstring, std::wstring>& entries, std::wstring_view section, std::wstring_view key) {
    std::wstring composite;
    composite.reserve(section.size() + 1 + key.size());
    composite.append(section).push_back(L'\n');
    composite.append(key);
    const auto found = entries.find(composite);
    return found == entries.end() ? std::wstring{} : found->second;
}
UINT ReadIniUint(const std::unordered_map<std::wstring, std::wstring>& entries, std::wstring_view section, std::wstring_view key) {
    const auto text = ReadIni(entries, section, key);
    UINT value = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') break;
        const UINT digit = static_cast<UINT>(ch - L'0');
        if (value > (MAXUINT - digit) / 10) return MAXUINT;
        value = value * 10 + digit;
    }
    return value;
}
bool ParseIniVolume(const std::wstring& text, int& out) {
    if (text.empty() || text.size() > 3) return false;
    if (text.size() > 1 && text[0] == L'0') return false;
    int value = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        value = value * 10 + static_cast<int>(ch - L'0');
    }
    if (value < 0 || value > 100) return false;
    out = value;
    return true;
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
    const auto entries = LoadIniEntries(directory / L"settings.ini");
    if (entries.empty()) return value;
    value.mute = ReadIni(entries, L"general", L"mute") != L"0";
    int generalVolume = 100;
    if (ParseIniVolume(ReadIni(entries, L"general", L"volume"), generalVolume)) value.volume = generalVolume;
    value.pauseFullscreen = ReadIni(entries, L"general", L"pausefullscreen") != L"0";
    value.releaseOnCover = ReadIni(entries, L"general", L"releaseoncover") == L"1";
    value.manualPaused = ReadIni(entries, L"general", L"manualpaused") == L"1";
    const auto fit = ReadIni(entries, L"general", L"fit");
    if (fit == L"1") value.fit = FitMode::Fit;
    if (fit == L"2") value.fit = FitMode::Stretch;
    value.active = ReadIni(entries, L"general", L"active");
    const UINT count = std::min(ReadIniUint(entries, L"library", L"count"), static_cast<UINT>(MaxVideos));
    value.videos.reserve(count);
    value.wallpaperOptions.reserve(count);
    for (UINT i = 0; i < count; ++i) {
        const auto indexText = std::to_wstring(i);
        const auto path = ReadIni(entries, L"library", indexText);
        try {
            const auto normalized = NormalizeWallpaperPath(path);
            if (std::none_of(value.videos.begin(), value.videos.end(), [&](const fs::path& entry) { return SameVideoPath(entry, normalized); })) {
                value.videos.push_back(normalized);
                WallpaperPreferences preferences{value.mute, value.volume, value.fit};
                const auto section = L"wallpaper" + indexText;
                const auto muted = ReadIni(entries, section, L"mute");
                if (muted == L"0" || muted == L"1") preferences.mute = muted == L"1";
                int itemVolume = value.volume;
                if (ParseIniVolume(ReadIni(entries, section, L"volume"), itemVolume)) preferences.volume = itemVolume;
                const auto mode = ReadIni(entries, section, L"fit");
                if (mode.size() == 1 && mode[0] >= L'0' && mode[0] <= L'2') preferences.fit = static_cast<FitMode>(mode[0] - L'0');
                value.wallpaperOptions.push_back({normalized, preferences});
            }
        } catch (const Failure&) { /* Ignore invalid entries without losing the remaining library. */ }
    }
    const UINT folderCount = std::min(ReadIniUint(entries, L"folders", L"count"), static_cast<UINT>(MaxFolders));
    value.folders.reserve(folderCount);
    for (UINT i = 0; i < folderCount; ++i) {
        try {
            const auto normalized = NormalizeFolderPath(ReadIni(entries, L"folders", std::to_wstring(i)));
            if (std::none_of(value.folders.begin(), value.folders.end(), [&](const fs::path& entry) { return SameVideoPath(entry, normalized); }))
                value.folders.push_back(normalized);
        } catch (const Failure&) {}
    }
    const UINT excludedCount = std::min(ReadIniUint(entries, L"excluded", L"count"), static_cast<UINT>(MaxVideos));
    value.excluded.reserve(excludedCount);
    for (UINT i = 0; i < excludedCount; ++i) {
        try {
            const auto normalized = NormalizeWallpaperPath(ReadIni(entries, L"excluded", std::to_wstring(i)));
            if (std::none_of(value.excluded.begin(), value.excluded.end(), [&](const fs::path& entry) { return SameVideoPath(entry, normalized); }))
                value.excluded.push_back(normalized);
        } catch (const Failure&) {}
    }
    const UINT prefCount = std::min(ReadIniUint(entries, L"wallpaperprefs", L"count"), static_cast<UINT>(MaxVideos));
    for (UINT i = 0; i < prefCount; ++i) {
        try {
            const auto section = L"wallpaperpref" + std::to_wstring(i);
            const auto normalized = NormalizeWallpaperPath(ReadIni(entries, section, L"path"));
            WallpaperPreferences preferences{value.mute, value.volume, value.fit};
            const auto muted = ReadIni(entries, section, L"mute");
            if (muted == L"0" || muted == L"1") preferences.mute = muted == L"1";
            int itemVolume = value.volume;
            if (ParseIniVolume(ReadIni(entries, section, L"volume"), itemVolume)) preferences.volume = itemVolume;
            const auto mode = ReadIni(entries, section, L"fit");
            if (mode.size() == 1 && mode[0] >= L'0' && mode[0] <= L'2') preferences.fit = static_cast<FitMode>(mode[0] - L'0');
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
    const auto quotePath = [](const fs::path& path) -> std::wstring {
        if (path.empty()) return {};
        return L"\"" + NormalizeWallpaperPath(path).native() + L"\"";
    };
    const auto quoteFolder = [](const fs::path& path) -> std::wstring {
        if (path.empty()) return {};
        return L"\"" + NormalizeFolderPath(path).native() + L"\"";
    };
    std::wostringstream output;
    output << L'\xFEFF' << L"[General]\r\nMute=" << (mute ? 1 : 0)
        << L"\r\nVolume=" << volume
        << L"\r\nPauseFullscreen=" << (pauseFullscreen ? 1 : 0)
        << L"\r\nReleaseOnCover=" << (releaseOnCover ? 1 : 0)
        << L"\r\nManualPaused=" << (manualPaused ? 1 : 0)
        << L"\r\nFit=" << static_cast<int>(fit) << L"\r\nActive=" << quotePath(active)
        << L"\r\n[Library]\r\nCount=" << videos.size() << L"\r\n";
    for (size_t i = 0; i < videos.size(); ++i)
        output << i << L'=' << quotePath(videos[i]) << L"\r\n";
    for (size_t i = 0; i < videos.size(); ++i) {
        const auto preferences = PreferencesAt(i);
        output << L"[Wallpaper" << i << L"]\r\nMute=" << (preferences.mute ? 1 : 0)
            << L"\r\nVolume=" << std::clamp(preferences.volume, 0, 100)
            << L"\r\nFit=" << static_cast<int>(preferences.fit) << L"\r\n";
    }
    output << L"[Folders]\r\nCount=" << folders.size() << L"\r\n";
    for (size_t i = 0; i < folders.size(); ++i)
        output << i << L'=' << quoteFolder(folders[i]) << L"\r\n";
    output << L"[Excluded]\r\nCount=" << excluded.size() << L"\r\n";
    for (size_t i = 0; i < excluded.size(); ++i)
        output << i << L'=' << quotePath(excluded[i]) << L"\r\n";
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
        output << L"[WallpaperPref" << i << L"]\r\nPath=" << quotePath(option.path)
            << L"\r\nMute=" << (option.preferences.mute ? 1 : 0)
            << L"\r\nVolume=" << std::clamp(option.preferences.volume, 0, 100)
            << L"\r\nFit=" << static_cast<int>(option.preferences.fit) << L"\r\n";
    }
    const auto data = output.str();
    WriteDataFile(directory / L"settings.ini", directory / L"settings.pending.ini",
        {reinterpret_cast<const char*>(data.data()), data.size() * sizeof(wchar_t)});
}
WallpaperPreferences Settings::PreferencesFor(const fs::path& path) const {
    const auto entry = std::find_if(wallpaperOptions.begin(), wallpaperOptions.end(),
        [&](const WallpaperOptions& option) { return SameVideoPath(option.path, path); });
    return entry == wallpaperOptions.end() ? WallpaperPreferences{mute, volume, fit} : entry->preferences;
}
WallpaperPreferences Settings::PreferencesAt(size_t index) const {
    if (index >= videos.size()) return {mute, volume, fit};
    if (index < wallpaperOptions.size() && SameVideoPath(wallpaperOptions[index].path, videos[index]))
        return wallpaperOptions[index].preferences;
    return PreferencesFor(videos[index]);
}
void Settings::SetPreferences(const fs::path& path, WallpaperPreferences preferences, bool requireInVideos) {
    const auto normalized = NormalizeWallpaperPath(path);
    if (requireInVideos && std::none_of(videos.begin(), videos.end(), [&](const fs::path& entry) { return SameVideoPath(entry, normalized); }))
        throw Failure(L"壁纸已从壁纸库移除", E_INVALIDARG);
    if (preferences.volume < 0 || preferences.volume > 100)
        throw Failure(L"音量参数无效", E_INVALIDARG);
    if (preferences.fit < FitMode::Fill || preferences.fit > FitMode::Stretch)
        throw Failure(L"画面适配参数无效", E_INVALIDARG);
    const auto entry = std::find_if(wallpaperOptions.begin(), wallpaperOptions.end(),
        [&](const WallpaperOptions& option) { return SameVideoPath(option.path, normalized); });
    if (entry == wallpaperOptions.end()) wallpaperOptions.push_back({normalized, preferences});
    else entry->preferences = preferences;
}
void Settings::ForgetPreferences(const fs::path& path) {
    std::erase_if(wallpaperOptions, [&](const WallpaperOptions& option) { return SameVideoPath(option.path, path); });
}
StartupState ReadStartupState(const wchar_t* runKey) {
    wchar_t stackBuffer[MAX_PATH * 2]{};
    DWORD bytes = sizeof(stackBuffer);
    auto result = RegGetValueW(HKEY_CURRENT_USER, runKey, RunValue, RRF_RT_REG_SZ, nullptr, stackBuffer, &bytes);
    if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND) return StartupState::Disabled;
    if (result == ERROR_UNSUPPORTED_TYPE) return StartupState::NeedsUpdate;
    std::wstring heapValue;
    const wchar_t* text = stackBuffer;
    if (result == ERROR_MORE_DATA) {
        heapValue.resize(32768, L'\0');
        bytes = static_cast<DWORD>(heapValue.size() * sizeof(wchar_t));
        result = RegGetValueW(HKEY_CURRENT_USER, runKey, RunValue, RRF_RT_REG_SZ, nullptr, heapValue.data(), &bytes);
        if (result == ERROR_MORE_DATA || result == ERROR_UNSUPPORTED_TYPE) return StartupState::NeedsUpdate;
        Check(HRESULT_FROM_WIN32(result), L"读取开机启动设置失败");
        heapValue.resize(wcslen(heapValue.c_str()));
        text = heapValue.c_str();
    } else {
        Check(HRESULT_FROM_WIN32(result), L"读取开机启动设置失败");
    }
    if (!*text) return StartupState::NeedsUpdate;
    int count{};
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> arguments(CommandLineToArgvW(text, &count), &LocalFree);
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
