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
}
fs::path NormalizeVideoPath(const fs::path& path) {
    const auto& text = path.native();
    if (text.empty() || text.size() > MaxPathCharacters || !path.is_absolute() || !IsVideo(path) ||
        std::any_of(text.begin(), text.end(), [](wchar_t ch) { return ch < L' ' || ch == L'"'; }))
        throw Failure(L"视频路径无效，请重新导入本地视频", E_INVALIDARG);
    return path.lexically_normal();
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
            const auto normalized = NormalizeVideoPath(path);
            if (std::none_of(value.videos.begin(), value.videos.end(), [&](const fs::path& entry) { return SameVideoPath(entry, normalized); }))
                value.videos.push_back(normalized);
        } catch (const Failure&) { /* Ignore invalid entries without losing the remaining library. */ }
    }
    try { value.active = NormalizeVideoPath(value.active); } catch (const Failure&) { value.active.clear(); }
    const auto active = std::find_if(value.videos.begin(), value.videos.end(), [&](const fs::path& entry) { return SameVideoPath(entry, value.active); });
    value.active = active != value.videos.end() ? *active : fs::path{};
    return value;
}
void Settings::Save(const fs::path& directory) const {
    if (videos.size() > MaxVideos) throw Failure(L"视频列表最多保存 100 项", E_BOUNDS);
    if (!active.empty()) NormalizeVideoPath(active);
    std::wostringstream output;
    output << L'\xFEFF' << L"[General]\r\nMute=" << (mute ? 1 : 0)
        << L"\r\nPauseFullscreen=" << (pauseFullscreen ? 1 : 0)
        << L"\r\nReleaseOnCover=" << (releaseOnCover ? 1 : 0)
        << L"\r\nManualPaused=" << (manualPaused ? 1 : 0)
        << L"\r\nFit=" << static_cast<int>(fit) << L"\r\nActive=" << active.native()
        << L"\r\n[Library]\r\nCount=" << videos.size() << L"\r\n";
    for (size_t i = 0; i < videos.size(); ++i)
        output << i << L'=' << NormalizeVideoPath(videos[i]).native() << L"\r\n";
    const auto data = output.str();
    WriteDataFile(directory / L"settings.ini", directory / L"settings.pending.ini",
        {reinterpret_cast<const char*>(data.data()), data.size() * sizeof(wchar_t)});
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
