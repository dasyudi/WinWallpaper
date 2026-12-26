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
    struct Definition { std::wstring_view name; CommandKind kind; size_t minimum, maximum; int range; size_t rangeArgument{}; };
    constexpr Definition definitions[] = {
        {L"import", CommandKind::Import, 1, MaxVideos, -1},
        {L"apply", CommandKind::Apply, 1, 1, -1}, {L"remove", CommandKind::Remove, 1, 1, -1},
        {L"relocate", CommandKind::Relocate, 2, 2, -1},
        {L"relocate-batch", CommandKind::RelocateBatch, 2, MaxVideos * 2, -1},
        {L"add-folders", CommandKind::AddFolders, 1, MaxFolders, -1},
        {L"remove-folder", CommandKind::RemoveFolder, 1, 1, -1},
        {L"rescan", CommandKind::Rescan, 0, 0, -1},
        {L"pause", CommandKind::Pause, 0, 0, -1}, {L"resume", CommandKind::Resume, 0, 0, -1},
        {L"stop", CommandKind::Stop, 0, 0, -1}, {L"mute", CommandKind::Mute, 1, 1, 1},
        {L"fullscreen", CommandKind::Fullscreen, 1, 1, 1}, {L"coverage", CommandKind::Coverage, 1, 1, 2},
        {L"startup", CommandKind::Startup, 1, 1, 1}, {L"fit", CommandKind::Fit, 1, 1, 2},
        {L"video-mute", CommandKind::VideoMute, 2, 2, 1, 1}, {L"video-fit", CommandKind::VideoFit, 2, 2, 2, 1},
        {L"video-volume", CommandKind::VideoVolume, 2, 2, -1}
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
    if (found->range >= 0 && (result.arguments[found->rangeArgument].size() != 1 || result.arguments[found->rangeArgument][0] < L'0' ||
        result.arguments[found->rangeArgument][0] > L'0' + found->range))
        throw Failure(L"设置参数无效", E_INVALIDARG);
    if (result.kind == CommandKind::VideoVolume) {
        const auto& raw = result.arguments[1];
        if (raw.empty() || raw.size() > 3 || !std::all_of(raw.begin(), raw.end(), [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }))
            throw Failure(L"音量参数无效", E_INVALIDARG);
        const int volume = std::stoi(raw);
        if (volume < 0 || volume > 100) throw Failure(L"音量参数无效", E_INVALIDARG);
    }
    return result;
}
}
