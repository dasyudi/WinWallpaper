#pragma once
#include "Common.h"
#include <string_view>

namespace qj {
inline constexpr UINT ProtocolVersion = 8;
inline constexpr size_t MaxVideos = 500;
inline constexpr size_t MaxFolders = 50;
inline constexpr size_t MaxExcluded = 2000;
inline constexpr size_t MaxPathCharacters = 32767;
inline constexpr DWORD MaxCommandBytes = 8 * 1024 * 1024;
enum class CommandKind {
    Import, Apply, Remove, Relocate, RelocateBatch, Reorder,
    AddFolders, RemoveFolder, RelocateFolder, RestoreExcluded, RestoreAllExcluded, Rescan, RescanAsync,
    Pause, Resume, Stop, Mute, Volume, Fullscreen, Coverage, BatteryPolicy, MuteOnOtherAudio,
    Slideshow, NextWallpaper, Theme, Startup, Fit,
    VideoMute, VideoVolume, VideoAudio, VideoFit, VideoSpeed, VideoPin, VideoFavorite
};
struct ParsedCommand {
    CommandKind kind;
    std::vector<std::wstring> arguments;
};
std::wstring ReadCommandPacket(const COPYDATASTRUCT* packet);
ParsedCommand ParseCommand(std::wstring_view text);
}
