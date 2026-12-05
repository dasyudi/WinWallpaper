#pragma once
#include "Common.h"
namespace qj {
struct DesktopTarget { HWND parent{}; HWND icons{}; RECT bounds{}; bool modern{}; };
enum class DesktopCoverage { None, Fullscreen, WorkArea };
DesktopTarget FindDesktop();
void AttachToDesktop(HWND window, const DesktopTarget& target);
bool IsFullscreenOnPrimary(DWORD ownProcess);
bool CoversPrimaryMonitor(HWND window, DWORD ownProcess);
DesktopCoverage GetWindowCoverage(HWND window, DWORD ownProcess);
DesktopCoverage GetDesktopCoverage(DWORD ownProcess);
}
