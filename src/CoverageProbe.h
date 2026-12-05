#pragma once
#include "Common.h"
namespace qj {
enum class CoverageProbeMode { Windowed, Borderless, Fullscreen, Exclusive, WorkArea, Count };
inline constexpr UINT MsgProbeEnter = WM_APP + 20, MsgProbeState = WM_APP + 21, MsgProbeLeave = WM_APP + 22;
inline constexpr LRESULT ProbeReady = 1, ProbeWindowed = 2, ProbeExclusive = 4, ProbePresented = 8, ProbeFailed = 16;
const wchar_t* CoverageProbeName(CoverageProbeMode mode);
int RunCoverageProbe(CoverageProbeMode mode);
}
