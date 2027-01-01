#include "Protocol.h"

namespace qj {
std::wstring ReadCommandPacket(const COPYDATASTRUCT* packet) {
    if (!packet || packet->dwData != CopyDataTag || !packet->lpData ||
        packet->cbData < sizeof(wchar_t) || packet->cbData > MaxCommandBytes || packet->cbData % sizeof(wchar_t))
        throw Failure(L"管理界面命令格式无效", E_INVALIDARG);
    const auto* data = static_cast<const wchar_t*>(packet->lpData);
    const size_t length = packet->cbData / sizeof(wchar_t);
    if (data[length - 1] != L'\0' || std::find(data, data + length - 1, L'\0') != data + length - 1)
        throw Failure(L"管理界面命令包含无效字符", E_INVALIDARG);
    return {data, length - 1};
}
ParsedCommand ParseCommand(std::wstring_view text) {
    if (text.empty() || text.size() >= MaxCommandBytes / sizeof(wchar_t) ||
        std::any_of(text.begin(), text.end(), [](wchar_t ch) { return ch < L' ' && ch != L'\n'; }))
        throw Failure(L"管理界面命令包含无效字符", E_INVALIDARG);
    const auto separator = text.find(L'\n');
    const auto name = text.substr(0, separator);
    struct Definition {
        std::wstring_view name;
        CommandKind kind;
        size_t minimum, maximum;
        int minRange{-1}, maxRange{-1};
        size_t rangeArgument{};
        int minRange2{-1}, maxRange2{-1};
        size_t rangeArgument2{};
    };
    constexpr Definition definitions[] = {
        {L"import", CommandKind::Import, 1, MaxVideos},
        {L"apply", CommandKind::Apply, 1, 1}, {L"remove", CommandKind::Remove, 1, 1},
        {L"relocate", CommandKind::Relocate, 2, 2},
        {L"relocate-batch", CommandKind::RelocateBatch, 2, MaxVideos * 2},
        {L"reorder", CommandKind::Reorder, 1, MaxVideos},
        {L"add-folders", CommandKind::AddFolders, 1, MaxFolders},
        {L"remove-folder", CommandKind::RemoveFolder, 1, 1},
        {L"relocate-folder", CommandKind::RelocateFolder, 2, 2},
        {L"restore-excluded", CommandKind::RestoreExcluded, 1, 1},
        {L"restore-all-excluded", CommandKind::RestoreAllExcluded, 0, 0},
        {L"rescan", CommandKind::Rescan, 0, 0},
        {L"rescan-async", CommandKind::RescanAsync, 0, 0},
        {L"pause", CommandKind::Pause, 0, 0}, {L"resume", CommandKind::Resume, 0, 0},
        {L"stop", CommandKind::Stop, 0, 0}, {L"mute", CommandKind::Mute, 1, 1, 0, 1},
        {L"volume", CommandKind::Volume, 1, 1, 0, 100},
        {L"fullscreen", CommandKind::Fullscreen, 1, 1, 0, 1}, {L"coverage", CommandKind::Coverage, 1, 1, 0, 2},
        {L"battery-policy", CommandKind::BatteryPolicy, 1, 1, 0, 2},
        {L"mute-other-audio", CommandKind::MuteOnOtherAudio, 1, 1, 0, 1},
        {L"slideshow", CommandKind::Slideshow, 2, 2, 0, 1440, 0, 0, 1, 1},
        {L"next-wallpaper", CommandKind::NextWallpaper, 0, 0},
        {L"theme", CommandKind::Theme, 1, 1, 0, 2},
        {L"startup", CommandKind::Startup, 1, 1, 0, 1}, {L"fit", CommandKind::Fit, 1, 1, 0, 2},
        {L"video-mute", CommandKind::VideoMute, 2, 2, 0, 1, 1},
        {L"video-volume", CommandKind::VideoVolume, 2, 2, 0, 100, 1},
        {L"video-audio", CommandKind::VideoAudio, 3, 3, 0, 1, 1, 0, 100, 2},
        {L"video-fit", CommandKind::VideoFit, 2, 2, 0, 2, 1},
        {L"video-speed", CommandKind::VideoSpeed, 2, 2, 50, 200, 1},
        {L"video-pin", CommandKind::VideoPin, 2, 2, 0, 1, 1},
        {L"video-favorite", CommandKind::VideoFavorite, 2, 2, 0, 1, 1}
    };
    const auto found = std::find_if(std::begin(definitions), std::end(definitions),
        [&](const Definition& definition) { return definition.name == name; });
    if (found == std::end(definitions)) throw Failure(L"管理界面命令不受支持，请检查版本", E_INVALIDARG);
    ParsedCommand result{found->kind, {}};
    auto next = separator;
    while (next != std::wstring_view::npos) {
        const auto start = next + 1;
        next = text.find(L'\n', start);
        const auto argument = text.substr(start, next == std::wstring_view::npos ? next : next - start);
        if (argument.empty() || argument.size() > MaxPathCharacters || result.arguments.size() >= found->maximum)
            throw Failure(L"管理界面参数数量或长度无效", E_INVALIDARG);
        result.arguments.emplace_back(argument);
    }
    if (result.arguments.size() < found->minimum || (result.kind == CommandKind::RelocateBatch && result.arguments.size() % 2 != 0))
        throw Failure(L"管理界面参数不完整", E_INVALIDARG);
    const auto validateRange = [&](size_t index, int minValue, int maxValue) {
        const auto& valueText = result.arguments[index];
        if (valueText.empty() || valueText.size() > 4 || (valueText.size() > 1 && valueText[0] == L'0'))
            throw Failure(L"设置参数无效", E_INVALIDARG);
        int parsed = 0;
        for (wchar_t ch : valueText) {
            if (ch < L'0' || ch > L'9') throw Failure(L"设置参数无效", E_INVALIDARG);
            parsed = parsed * 10 + static_cast<int>(ch - L'0');
        }
        if (parsed < minValue || parsed > maxValue) throw Failure(L"设置参数无效", E_INVALIDARG);
    };
    if (found->maxRange >= 0) validateRange(found->rangeArgument, found->minRange, found->maxRange);
    if (found->maxRange2 >= 0) validateRange(found->rangeArgument2, found->minRange2, found->maxRange2);
    return result;
}
}
