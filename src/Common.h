#pragma once
#include <windows.h>
#include <wrl/client.h>
#include <string>
#include <vector>
#include <filesystem>
#include <atomic>
#include <stdexcept>
#include <sstream>
#include <iomanip>
#include <algorithm>

namespace qj {
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
inline constexpr wchar_t AppName[] = L"WinWallpaper";
inline constexpr wchar_t ControllerClass[] = L"Wallpaper.Controller";
inline constexpr wchar_t MainClass[] = L"Wallpaper.Library";
inline constexpr wchar_t WallpaperClass[] = L"Wallpaper.Wallpaper";
// Keep the single-instance mutex name stable across releases so upgrades detect running older cores.
inline constexpr wchar_t CoreMutexName[] = L"Local\\DynamicWallpaper.0.1";
inline constexpr wchar_t Version[] = L"0.4.0-beta.1";
inline constexpr UINT MsgMedia = WM_APP + 1;
inline constexpr UINT MsgTray = WM_APP + 2;
inline constexpr UINT MsgWallpaperLost = WM_APP + 3;
inline constexpr UINT MsgShow = WM_APP + 4;
inline constexpr UINT MsgPause = WM_APP + 5;
inline constexpr UINT MsgResume = WM_APP + 6;
inline constexpr UINT MsgQuit = WM_APP + 7;
inline constexpr UINT MsgSnapshot = WM_APP + 8;
inline constexpr UINT MsgCoverageCheck = WM_APP + 9;
inline constexpr UINT MsgImageReady = WM_APP + 10;
inline constexpr UINT MsgRescanReady = WM_APP + 11;
inline constexpr UINT MsgNext = WM_APP + 12;
inline constexpr ULONG_PTR CopyDataTag = 0x514A0002;

inline std::wstring Hex(HRESULT hr) {
    std::wostringstream out;
    out << L"0x" << std::uppercase << std::hex << std::setw(8)
        << std::setfill(L'0') << static_cast<unsigned long>(hr);
    return out.str();
}
struct Failure : std::exception {
    std::wstring message;
    HRESULT code;
    Failure(std::wstring text, HRESULT hr) : message(std::move(text)), code(hr) {}
};
inline void Check(HRESULT hr, const wchar_t* operation) {
    if (FAILED(hr)) throw Failure(operation, hr);
}
inline void CheckWin(BOOL result, const wchar_t* operation) {
    if (!result) throw Failure(operation, HRESULT_FROM_WIN32(GetLastError()));
}
inline std::wstring WindowClass(HWND window) {
    wchar_t name[256]{};
    GetClassNameW(window, name, 256);
    return name;
}
inline const fs::path& ExePath() {
    static const fs::path cached = [] {
        wchar_t stackBuffer[MAX_PATH]{};
        DWORD length = GetModuleFileNameW(nullptr, stackBuffer, ARRAYSIZE(stackBuffer));
        if (length > 0 && length < ARRAYSIZE(stackBuffer)) return fs::path(stackBuffer, stackBuffer + length);
        std::wstring buffer(32768, L'\0');
        length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (!length || length == buffer.size()) throw Failure(L"读取程序路径失败", E_FAIL);
        buffer.resize(length);
        return fs::path(std::move(buffer));
    }();
    return cached;
}
inline std::wstring FileExtension(const fs::path& path) {
    auto extension = path.extension().wstring();
    std::transform(extension.begin(), extension.end(), extension.begin(), towlower);
    return extension;
}
inline bool IsVideo(const fs::path& path) {
    const auto extension = FileExtension(path);
    return extension == L".mp4" || extension == L".m4v" || extension == L".mov" ||
        extension == L".mkv" || extension == L".wmv" || extension == L".avi" || extension == L".webm";
}
inline bool IsImage(const fs::path& path) {
    const auto extension = FileExtension(path);
    return extension == L".jpg" || extension == L".jpeg" || extension == L".jfif" ||
        extension == L".png" || extension == L".bmp" || extension == L".gif" ||
        extension == L".tif" || extension == L".tiff" || extension == L".ico" ||
        extension == L".webp" || extension == L".heic" || extension == L".heif" || extension == L".avif";
}
inline bool IsFile(const fs::path& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec);
}
inline bool IsDirectory(const fs::path& path) {
    std::error_code ec;
    return fs::is_directory(path, ec);
}
}
