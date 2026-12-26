#pragma once
#include "Common.h"
#include <string_view>

namespace qj {
inline constexpr UINT ProtocolVersion = 3;
inline constexpr size_t MaxVideos = 500;
inline constexpr size_t MaxFolders = 50;
inline constexpr size_t MaxPathCharacters = 32767;
inline constexpr DWORD MaxCommandBytes = 8 * 1024 * 1024;
enum class CommandKind {
    Import, Apply, Remove, Relocate, RelocateBatch,
    AddFolders, RemoveFolder, Rescan,
    Pause, Resume, Stop, Mute, Fullscreen, Coverage, Startup, Fit,
    VideoMute, VideoFit, VideoVolume
};
struct ParsedCommand {
    CommandKind kind;
    std::vector<std::wstring> arguments;
};
std::wstring ReadCommandPacket(const COPYDATASTRUCT* packet);
ParsedCommand ParseCommand(std::wstring_view text);
}
