#pragma once
#include "Common.h"
#include <string_view>
namespace qj {
struct DesktopTarget { HWND parent{}; HWND icons{}; RECT bounds{}; bool modern{}; };
enum class DesktopCoverage { None, Fullscreen, WorkArea };
inline const HRESULT DesktopNotReady = HRESULT_FROM_WIN32(ERROR_RETRY);
DesktopTarget FindDesktop();
void AttachToDesktop(HWND window, const DesktopTarget& target, HWND behind = nullptr);
bool IsIgnoredCoverageWindow(std::wstring_view className, LONG_PTR extendedStyle, std::wstring_view processFileName = {});
bool IsFullscreenOnPrimary(DWORD ownProcess);
bool CoversPrimaryMonitor(HWND window, DWORD ownProcess);
DesktopCoverage GetWindowCoverage(HWND window, DWORD ownProcess);
DesktopCoverage GetDesktopCoverage(DWORD ownProcess, HWND* coveringWindow = nullptr);
}
