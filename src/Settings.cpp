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
bool ParseIniBoundedInt(const std::wstring& text, int minValue, int maxValue, int& out) {
    if (text.empty() || text.size() > 4) return false;
    if (text.size() > 1 && text[0] == L'0') return false;
    int value = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        value = value * 10 + static_cast<int>(ch - L'0');
    }
    if (value < minValue || value > maxValue) return false;
    out = value;
    return true;
}
bool ParseIniVolume(const std::wstring& text, int& out) {
    return ParseIniBoundedInt(text, 0, 100, out);
}
bool ParseIniSpeed(const std::wstring& text, int& out) {
    return ParseIniBoundedInt(text, MinPlaybackSpeed, MaxPlaybackSpeed, out);
}
int HexNibble(wchar_t ch) {
    if (ch >= L'0' && ch <= L'9') return ch - L'0';
    if (ch >= L'a' && ch <= L'f') return 10 + (ch - L'a');
    if (ch >= L'A' && ch <= L'F') return 10 + (ch - L'A');
    return -1;
}
bool ParseHexUInt64(const std::wstring& text, ULONGLONG& out) {
    if (text.empty() || text.size() > 16) return false;
    ULONGLONG value = 0;
    for (wchar_t ch : text) {
        const int nibble = HexNibble(ch);
        if (nibble < 0) return false;
        value = (value << 4) | static_cast<ULONGLONG>(nibble);
    }
    out = value;
    return true;
}
bool ParseHexBytes16(const std::wstring& text, std::array<unsigned char, 16>& out) {
    if (text.size() != 32) return false;
    for (size_t i = 0; i < 16; ++i) {
        const int hi = HexNibble(text[i * 2]);
        const int lo = HexNibble(text[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<unsigned char>((hi << 4) | lo);
    }
    return true;
}
std::wstring FormatHexUInt64(ULONGLONG value) {
    constexpr wchar_t digits[] = L"0123456789ABCDEF";
    std::wstring text(16, L'0');
    for (int i = 15; i >= 0; --i) {
        text[static_cast<size_t>(i)] = digits[value & 0xF];
        value >>= 4;
    }
    return text;
}
std::wstring FormatHexBytes16(const std::array<unsigned char, 16>& bytes) {
    constexpr wchar_t digits[] = L"0123456789ABCDEF";
    std::wstring text;
    text.reserve(32);
    for (unsigned char byte : bytes) {
        text.push_back(digits[byte >> 4]);
        text.push_back(digits[byte & 0xF]);
    }
    return text;
}
HANDLE OpenMatchingVolumeRoot(const std::wstring& rootPath, ULONGLONG expectedSerial) {
    if (rootPath.empty()) return INVALID_HANDLE_VALUE;
    const HANDLE handle = CreateFileW(
        rootPath.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    FILE_ID_INFO volInfo{};
    const bool matched =
        GetFileInformationByHandleEx(handle, FileIdInfo, &volInfo, sizeof(volInfo)) != FALSE &&
        volInfo.VolumeSerialNumber == expectedSerial;
    if (matched) return handle;
    CloseHandle(handle);
    return INVALID_HANDLE_VALUE;
}
HANDLE OpenVolumeBySerial(ULONGLONG volumeSerial, const fs::path& hintPath) {
    if (volumeSerial == 0) return INVALID_HANDLE_VALUE;
    std::wstring triedRoot;
    if (!hintPath.empty()) {
        std::wstring volumeRoot(std::max<size_t>(MAX_PATH, hintPath.native().size() + 2), L'\0');
        if (GetVolumePathNameW(hintPath.c_str(), volumeRoot.data(), static_cast<DWORD>(volumeRoot.size()))) {
            volumeRoot.resize(wcslen(volumeRoot.c_str()));
            triedRoot = volumeRoot;
            if (HANDLE handle = OpenMatchingVolumeRoot(triedRoot, volumeSerial); handle != INVALID_HANDLE_VALUE)
                return handle;
        }
        const auto fallbackRoot = hintPath.root_path().wstring();
        if (!fallbackRoot.empty() && CompareStringOrdinal(fallbackRoot.c_str(), -1, triedRoot.c_str(), -1, TRUE) != CSTR_EQUAL) {
            if (HANDLE handle = OpenMatchingVolumeRoot(fallbackRoot, volumeSerial); handle != INVALID_HANDLE_VALUE)
                return handle;
            if (triedRoot.empty()) triedRoot = fallbackRoot;
        }
    }
    const DWORD needed = GetLogicalDriveStringsW(0, nullptr);
    if (needed == 0 || needed > 32768) return INVALID_HANDLE_VALUE;
    std::wstring drives(needed + 1, L'\0');
    const DWORD written = GetLogicalDriveStringsW(static_cast<DWORD>(drives.size()), drives.data());
    if (written == 0 || written >= drives.size()) return INVALID_HANDLE_VALUE;
    for (const wchar_t* cursor = drives.c_str(); *cursor; cursor += wcslen(cursor) + 1) {
        if (!triedRoot.empty() && CompareStringOrdinal(cursor, -1, triedRoot.c_str(), -1, TRUE) == CSTR_EQUAL)
            continue;
        const UINT driveType = GetDriveTypeW(cursor);
        if (driveType != DRIVE_FIXED && driveType != DRIVE_RAMDISK)
            continue;
        if (HANDLE handle = OpenMatchingVolumeRoot(cursor, volumeSerial); handle != INVALID_HANDLE_VALUE)
            return handle;
    }
    return INVALID_HANDLE_VALUE;
}
std::wstring StripExtendedPathPrefix(std::wstring path) {
    if (path.rfind(L"\\\\?\\UNC\\", 0) == 0) return L"\\\\" + path.substr(8);
    if (path.rfind(L"\\\\?\\", 0) == 0) return path.substr(4);
    return path;
}
}
fs::path NormalizeWallpaperPath(const fs::path& path) {
    const auto& text = path.native();
    if (text.empty() || text.size() > MaxPathCharacters || !path.is_absolute() || !IsVideo(path) ||
        std::any_of(text.begin(), text.end(), [](wchar_t ch) { return ch < L' ' || ch == L'"'; }))
        throw Failure(L"壁纸路径无效，请重新导入本地视频", E_INVALIDARG);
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
fs::path RebasePathUnderFolder(const fs::path& file, const fs::path& oldFolder, const fs::path& newFolder) {
    if (!IsPathUnderFolder(file, oldFolder)) return file;
    const auto fileText = file.lexically_normal().wstring();
    const auto oldText = oldFolder.lexically_normal().wstring();
    size_t offset = oldText.size();
    while (offset < fileText.size() && (fileText[offset] == L'\\' || fileText[offset] == L'/')) ++offset;
    return (newFolder / fs::path(fileText.substr(offset))).lexically_normal();
}
bool SameVideoPath(const fs::path& left, const fs::path& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}
bool IsInRecycleBin(const fs::path& path) {
    for (const auto& part : path) {
        const auto name = part.wstring();
        if (CompareStringOrdinal(name.c_str(), -1, L"$Recycle.Bin", -1, TRUE) == CSTR_EQUAL ||
            CompareStringOrdinal(name.c_str(), -1, L"RECYCLER", -1, TRUE) == CSTR_EQUAL)
            return true;
    }
    return false;
}
bool IsNameSurrogateReparseTag(DWORD reparseTag) {
    return reparseTag != 0 && IsReparseTagNameSurrogate(reparseTag) != 0;
}
bool IsLinkReparsePoint(const fs::path& path) {
    if (path.empty()) return false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
        return false;
    const HANDLE handle = CreateFileW(
        path.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) return true;
    FILE_ATTRIBUTE_TAG_INFO tagInfo{};
    const BOOL ok = GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tagInfo, sizeof(tagInfo));
    CloseHandle(handle);
    if (!ok) return true;
    return IsNameSurrogateReparseTag(tagInfo.ReparseTag);
}
FileIdentity ReadFileIdentity(const fs::path& path, bool directory) {
    if (path.empty()) return {};
    const HANDLE handle = CreateFileW(
        path.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    FILE_STANDARD_INFO stdInfo{};
    FILE_ID_INFO idInfo{};
    const bool ok =
        GetFileInformationByHandleEx(handle, FileStandardInfo, &stdInfo, sizeof(stdInfo)) != FALSE &&
        bool(stdInfo.Directory) == directory &&
        !stdInfo.DeletePending &&
        GetFileInformationByHandleEx(handle, FileIdInfo, &idInfo, sizeof(idInfo)) != FALSE;
    CloseHandle(handle);
    if (!ok) return {};
    FileIdentity result{};
    result.volumeSerial = idInfo.VolumeSerialNumber;
    memcpy(result.fileId.data(), idInfo.FileId.Identifier, result.fileId.size());
    const bool anyIdByte = std::any_of(result.fileId.begin(), result.fileId.end(), [](unsigned char byte) { return byte != 0; });
    result.valid = result.volumeSerial != 0 && anyIdByte;
    return result.valid ? result : FileIdentity{};
}
fs::path ResolveFileByIdentity(const FileIdentity& identity, bool expectDirectory, const fs::path& hintPath) {
    if (!identity.valid) return {};
    const HANDLE volume = OpenVolumeBySerial(identity.volumeSerial, hintPath);
    if (volume == INVALID_HANDLE_VALUE) return {};
    FILE_ID_DESCRIPTOR desc{};
    desc.dwSize = sizeof(desc);
    desc.Type = ExtendedFileIdType;
    memcpy(desc.ExtendedFileId.Identifier, identity.fileId.data(), sizeof(desc.ExtendedFileId.Identifier));
    const HANDLE target = OpenFileById(
        volume,
        &desc,
        FILE_READ_ATTRIBUTES | SYNCHRONIZE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        FILE_FLAG_BACKUP_SEMANTICS);
    CloseHandle(volume);
    if (target == INVALID_HANDLE_VALUE) return {};

    FILE_STANDARD_INFO stdInfo{};
    const bool validMeta =
        GetFileInformationByHandleEx(target, FileStandardInfo, &stdInfo, sizeof(stdInfo)) != FALSE &&
        !stdInfo.DeletePending &&
        stdInfo.NumberOfLinks > 0 &&
        bool(stdInfo.Directory) == expectDirectory;
    std::wstring finalPath;
    if (validMeta) {
        const DWORD length = GetFinalPathNameByHandleW(target, nullptr, 0, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (length > 0 && length <= MaxPathCharacters + 16) {
            finalPath.resize(length);
            const DWORD written = GetFinalPathNameByHandleW(target, finalPath.data(), length, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
            if (written > 0 && written < length) finalPath.resize(written);
            else finalPath.clear();
        }
    }
    CloseHandle(target);
    if (finalPath.empty()) return {};
    finalPath = StripExtendedPathPrefix(std::move(finalPath));
    if (finalPath.empty()) return {};
    const fs::path candidate(finalPath);
    if (IsInRecycleBin(candidate)) return {};
    try {
        if (expectDirectory) {
            const auto normalized = NormalizeFolderPath(candidate);
            const DWORD attrs = GetFileAttributesW(normalized.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
                IsLinkReparsePoint(normalized))
                return {};
            return normalized;
        }
        const auto normalized = NormalizeWallpaperPath(candidate);
        return IsFile(normalized) ? normalized : fs::path{};
    } catch (const Failure&) {
        return {};
    }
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
    const auto battery = ReadIni(entries, L"general", L"batterypolicy");
    if (battery == L"0") value.batteryPolicy = BatteryPolicy::Continue;
    else if (battery == L"1") value.batteryPolicy = BatteryPolicy::PauseOnEnergySaver;
    else if (battery == L"2") value.batteryPolicy = BatteryPolicy::PauseOnBatteryOrSaver;
    value.muteOnOtherAudio = ReadIni(entries, L"general", L"muteonotheraudio") != L"0";
    int slideshowInterval = 0;
    if (ParseIniBoundedInt(ReadIni(entries, L"general", L"slideshowinterval"), 0, MaxSlideshowInterval, slideshowInterval))
        value.slideshowInterval = slideshowInterval;
    if (ReadIni(entries, L"general", L"slideshowmode") == L"1") value.slideshowMode = SlideshowMode::Random;
    const auto theme = ReadIni(entries, L"general", L"theme");
    if (theme == L"1") value.theme = AppTheme::Light;
    else if (theme == L"2") value.theme = AppTheme::Dark;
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
                int itemSpeed = DefaultPlaybackSpeed;
                if (ParseIniSpeed(ReadIni(entries, section, L"speed"), itemSpeed)) preferences.speed = itemSpeed;
                preferences.pinned = ReadIni(entries, section, L"pinned") == L"1";
                preferences.favorite = ReadIni(entries, section, L"favorite") == L"1";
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
    const UINT excludedCount = std::min(ReadIniUint(entries, L"excluded", L"count"), static_cast<UINT>(MaxExcluded));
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
            int itemSpeed = DefaultPlaybackSpeed;
            if (ParseIniSpeed(ReadIni(entries, section, L"speed"), itemSpeed)) preferences.speed = itemSpeed;
            preferences.pinned = ReadIni(entries, section, L"pinned") == L"1";
            preferences.favorite = ReadIni(entries, section, L"favorite") == L"1";
            const auto existing = std::find_if(value.wallpaperOptions.begin(), value.wallpaperOptions.end(),
                [&](const WallpaperOptions& option) { return SameVideoPath(option.path, normalized); });
            if (existing == value.wallpaperOptions.end()) value.wallpaperOptions.push_back({normalized, preferences});
            else existing->preferences = preferences;
        } catch (const Failure&) {}
    }
    const UINT orderCount = std::min(ReadIniUint(entries, L"customorder", L"count"), static_cast<UINT>(MaxVideos));
    value.customOrder.reserve(orderCount);
    for (UINT i = 0; i < orderCount; ++i) {
        try {
            const auto normalized = NormalizeWallpaperPath(ReadIni(entries, L"customorder", std::to_wstring(i)));
            if (std::none_of(value.customOrder.begin(), value.customOrder.end(),
                [&](const fs::path& entry) { return SameVideoPath(entry, normalized); }))
                value.customOrder.push_back(normalized);
        } catch (const Failure&) {}
    }
    const UINT fileIdCount = std::min(ReadIniUint(entries, L"fileids", L"count"), static_cast<UINT>(MaxFileIds));
    value.fileIds.reserve(fileIdCount);
    for (UINT i = 0; i < fileIdCount; ++i) {
        try {
            const auto section = L"fileid" + std::to_wstring(i);
            const bool isDirectory = ReadIni(entries, section, L"directory") == L"1";
            const auto rawPath = ReadIni(entries, section, L"path");
            const auto normalized = isDirectory ? NormalizeFolderPath(rawPath) : NormalizeWallpaperPath(rawPath);
            FileIdentity identity{};
            if (!ParseHexUInt64(ReadIni(entries, section, L"volume"), identity.volumeSerial)) continue;
            if (!ParseHexBytes16(ReadIni(entries, section, L"id"), identity.fileId)) continue;
            const bool anyIdByte = std::any_of(identity.fileId.begin(), identity.fileId.end(), [](unsigned char byte) { return byte != 0; });
            if (identity.volumeSerial == 0 || !anyIdByte) continue;
            identity.valid = true;
            value.SetIdentity(normalized, isDirectory, identity);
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
        << L"\r\nBatteryPolicy=" << static_cast<int>(batteryPolicy)
        << L"\r\nMuteOnOtherAudio=" << (muteOnOtherAudio ? 1 : 0)
        << L"\r\nSlideshowInterval=" << std::clamp(slideshowInterval, 0, MaxSlideshowInterval)
        << L"\r\nSlideshowMode=" << static_cast<int>(slideshowMode)
        << L"\r\nTheme=" << static_cast<int>(theme)
        << L"\r\nManualPaused=" << (manualPaused ? 1 : 0)
        << L"\r\nFit=" << static_cast<int>(fit) << L"\r\nActive=" << quotePath(active)
        << L"\r\n[Library]\r\nCount=" << videos.size() << L"\r\n";
    for (size_t i = 0; i < videos.size(); ++i)
        output << i << L'=' << quotePath(videos[i]) << L"\r\n";
    for (size_t i = 0; i < videos.size(); ++i) {
        const auto preferences = PreferencesAt(i);
        output << L"[Wallpaper" << i << L"]\r\nMute=" << (preferences.mute ? 1 : 0)
            << L"\r\nVolume=" << std::clamp(preferences.volume, 0, 100)
            << L"\r\nFit=" << static_cast<int>(preferences.fit)
            << L"\r\nSpeed=" << std::clamp(preferences.speed, MinPlaybackSpeed, MaxPlaybackSpeed)
            << L"\r\nPinned=" << (preferences.pinned ? 1 : 0)
            << L"\r\nFavorite=" << (preferences.favorite ? 1 : 0) << L"\r\n";
    }
    output << L"[Folders]\r\nCount=" << folders.size() << L"\r\n";
    for (size_t i = 0; i < folders.size(); ++i)
        output << i << L'=' << quoteFolder(folders[i]) << L"\r\n";
    const size_t savedExcludedCount = std::min(excluded.size(), MaxExcluded);
    output << L"[Excluded]\r\nCount=" << savedExcludedCount << L"\r\n";
    for (size_t i = 0; i < savedExcludedCount; ++i)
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
            << L"\r\nFit=" << static_cast<int>(option.preferences.fit)
            << L"\r\nSpeed=" << std::clamp(option.preferences.speed, MinPlaybackSpeed, MaxPlaybackSpeed)
            << L"\r\nPinned=" << (option.preferences.pinned ? 1 : 0)
            << L"\r\nFavorite=" << (option.preferences.favorite ? 1 : 0) << L"\r\n";
    }
    const size_t savedOrderCount = std::min(customOrder.size(), MaxVideos);
    output << L"[CustomOrder]\r\nCount=" << savedOrderCount << L"\r\n";
    for (size_t i = 0; i < savedOrderCount; ++i)
        output << i << L'=' << quotePath(customOrder[i]) << L"\r\n";
    const auto isTrackedIdentity = [&](const FileIdentityEntry& entry) {
        if (!entry.identity.valid) return false;
        if (entry.directory) {
            return std::any_of(folders.begin(), folders.end(),
                [&](const fs::path& folder) { return SameVideoPath(folder, entry.path); });
        }
        if (!active.empty() && SameVideoPath(active, entry.path)) return true;
        if (std::any_of(videos.begin(), videos.end(), [&](const fs::path& v) { return SameVideoPath(v, entry.path); })) return true;
        if (std::any_of(excluded.begin(), excluded.end(), [&](const fs::path& e) { return SameVideoPath(e, entry.path); })) return true;
        if (std::any_of(customOrder.begin(), customOrder.end(), [&](const fs::path& o) { return SameVideoPath(o, entry.path); })) return true;
        return std::any_of(wallpaperOptions.begin(), wallpaperOptions.end(),
            [&](const WallpaperOptions& opt) { return SameVideoPath(opt.path, entry.path); });
    };
    std::vector<const FileIdentityEntry*> savedIds;
    savedIds.reserve(fileIds.size());
    for (const auto& entry : fileIds) {
        if (!isTrackedIdentity(entry)) continue;
        if (std::any_of(savedIds.begin(), savedIds.end(), [&](const FileIdentityEntry* existing) {
            return existing->directory == entry.directory && SameVideoPath(existing->path, entry.path);
        })) continue;
        savedIds.push_back(&entry);
        if (savedIds.size() >= MaxFileIds) break;
    }
    output << L"[FileIds]\r\nCount=" << savedIds.size() << L"\r\n";
    for (size_t i = 0; i < savedIds.size(); ++i) {
        const auto& entry = *savedIds[i];
        output << L"[FileId" << i << L"]\r\nDirectory=" << (entry.directory ? 1 : 0)
            << L"\r\nPath=" << (entry.directory ? quoteFolder(entry.path) : quotePath(entry.path))
            << L"\r\nVolume=" << FormatHexUInt64(entry.identity.volumeSerial)
            << L"\r\nId=" << FormatHexBytes16(entry.identity.fileId) << L"\r\n";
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
bool Settings::HasPreferences(const fs::path& path) const {
    return std::any_of(wallpaperOptions.begin(), wallpaperOptions.end(),
        [&](const WallpaperOptions& option) { return SameVideoPath(option.path, path); });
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
    if (preferences.speed < MinPlaybackSpeed || preferences.speed > MaxPlaybackSpeed)
        throw Failure(L"播放倍速参数无效", E_INVALIDARG);
    const auto entry = std::find_if(wallpaperOptions.begin(), wallpaperOptions.end(),
        [&](const WallpaperOptions& option) { return SameVideoPath(option.path, normalized); });
    if (entry == wallpaperOptions.end()) wallpaperOptions.push_back({normalized, preferences});
    else entry->preferences = preferences;
}
void Settings::ForgetPreferences(const fs::path& path) {
    std::erase_if(wallpaperOptions, [&](const WallpaperOptions& option) { return SameVideoPath(option.path, path); });
}
void Settings::ReplaceCustomOrderPath(const fs::path& oldPath, const fs::path& newPath) {
    if (SameVideoPath(oldPath, newPath)) return;
    const auto oldIt = std::find_if(customOrder.begin(), customOrder.end(),
        [&](const fs::path& entry) { return SameVideoPath(entry, oldPath); });
    if (oldIt == customOrder.end()) return;
    const bool hasNew = std::any_of(customOrder.begin(), customOrder.end(),
        [&](const fs::path& entry) { return SameVideoPath(entry, newPath); });
    if (hasNew) customOrder.erase(oldIt);
    else *oldIt = newPath;
}
void Settings::ForgetCustomOrder(const fs::path& path) {
    std::erase_if(customOrder, [&](const fs::path& entry) { return SameVideoPath(entry, path); });
}
FileIdentity Settings::IdentityFor(const fs::path& path, bool directory) const {
    const auto entry = std::find_if(fileIds.begin(), fileIds.end(),
        [&](const FileIdentityEntry& item) { return item.directory == directory && SameVideoPath(item.path, path); });
    return entry == fileIds.end() ? FileIdentity{} : entry->identity;
}
bool Settings::SetIdentity(const fs::path& path, bool directory, const FileIdentity& identity) {
    if (!identity.valid) return false;
    const auto normalized = directory ? NormalizeFolderPath(path) : NormalizeWallpaperPath(path);
    const auto entry = std::find_if(fileIds.begin(), fileIds.end(),
        [&](const FileIdentityEntry& item) { return item.directory == directory && SameVideoPath(item.path, normalized); });
    if (entry == fileIds.end()) {
        if (fileIds.size() >= MaxFileIds) return false;
        fileIds.push_back({normalized, directory, identity});
        return true;
    }
    if (entry->identity == identity && entry->path == normalized) return false;
    entry->path = normalized;
    entry->identity = identity;
    return true;
}
bool Settings::ForgetIdentity(const fs::path& path, bool directory) {
    const auto removed = std::erase_if(fileIds,
        [&](const FileIdentityEntry& item) { return item.directory == directory && SameVideoPath(item.path, path); });
    return removed > 0;
}
bool Settings::RenameIdentity(const fs::path& oldPath, const fs::path& newPath, bool directory) {
    const auto identity = IdentityFor(oldPath, directory);
    if (!identity.valid) return false;
    bool changed = ForgetIdentity(oldPath, directory);
    if (SetIdentity(newPath, directory, identity)) changed = true;
    return changed;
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
