#include "App.h"
#include "Protocol.h"
#include "FileStore.h"

namespace qj {
namespace {
std::string JsonString(const std::wstring& value) {
    const int length = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), utf8.data(), length, nullptr, nullptr);
    std::ostringstream escaped;
    escaped << '"';
    for (unsigned char ch : utf8) {
        if (ch == '"' || ch == '\\') escaped << '\\' << ch;
        else if (ch < 32) escaped << "\\u00" << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(ch);
        else escaped << ch;
    }
    escaped << '"';
    return escaped.str();
}
}
void App::PublishStatus() {
    const bool hasVideoError = lastCommandError_.empty() && !failedVideo_.empty();
    const auto startup = options_.smoke || options_.testSession ? StartupState::Disabled : ReadStartupState();
    const auto preferences = settings_.PreferencesFor(PlaybackPath());
    std::ostringstream output;
    output << "{\"Protocol\":" << ProtocolVersion << ",\"ProcessId\":" << GetCurrentProcessId()
        << ",\"Version\":" << JsonString(Version) << ",\"Active\":" << JsonString(settings_.active.wstring())
        << ",\"PendingVideo\":" << JsonString(pendingVideo_.wstring())
        << ",\"Status\":" << JsonString(Status()) << ",\"Error\":" << JsonString(lastCommandError_.empty() ? lastError_ : lastCommandError_)
        << ",\"ErrorVideo\":" << JsonString(hasVideoError ? failedVideo_.wstring() : L"")
        << ",\"ErrorVideoMissing\":" << (hasVideoError && failedVideoMissing_ ? "true" : "false")
        << ",\"Import\":{\"Added\":" << importResult_.added << ",\"Duplicate\":" << importResult_.duplicate
        << ",\"Unavailable\":" << importResult_.unavailable << ",\"Invalid\":" << importResult_.invalid
        << ",\"Full\":" << importResult_.full << '}'
        << ",\"Running\":" << (wallpaper_ || autoUnloaded_ ? "true" : "false")
        << ",\"ResourcesReleased\":" << (autoUnloaded_ ? "true" : "false")
        << ",\"ManualPaused\":" << (policy_.manual ? "true" : "false")
        << ",\"Muted\":" << (preferences.mute ? "true" : "false")
        << ",\"PauseFullscreen\":" << (settings_.pauseFullscreen ? "true" : "false")
        << ",\"ReleaseOnCover\":" << (settings_.releaseOnCover ? "true" : "false")
        << ",\"Startup\":" << (startup != StartupState::Disabled ? "true" : "false")
        << ",\"StartupNeedsUpdate\":" << (startup == StartupState::NeedsUpdate ? "true" : "false")
        << ",\"Fit\":" << static_cast<int>(preferences.fit) << ",\"Videos\":[";
    for (size_t i = 0; i < settings_.videos.size(); ++i) {
        if (i) output << ',';
        output << JsonString(settings_.videos[i].wstring());
    }
    output << "],\"VideoSettings\":[";
    for (size_t i = 0; i < settings_.videos.size(); ++i) {
        if (i) output << ',';
        const auto item = settings_.PreferencesFor(settings_.videos[i]);
        output << "{\"Muted\":" << (item.mute ? "true" : "false") << ",\"Fit\":" << static_cast<int>(item.fit) << '}';
    }
    output << "]}";
    const auto snapshot = output.str();
    if (snapshot == lastSnapshot_ && IsFile(dataDirectory_ / L"status.json")) return;
    WriteDataFile(dataDirectory_ / L"status.json", dataDirectory_ / L"status.pending.json", snapshot);
    lastSnapshot_ = snapshot;
}
bool App::ReceiveCommand(const std::wstring& text) {
    const auto command = ParseCommand(text);
    const auto argument = [&]() -> const std::wstring& { return command.arguments.at(0); };
    lastCommandError_.clear();
    bool accepted = true;
    switch (command.kind) {
    case CommandKind::Import: {
        std::vector<fs::path> paths;
        for (const auto& path : command.arguments) paths.emplace_back(path);
        Import(paths); break;
    }
    case CommandKind::Apply: {
        const auto path = NormalizeWallpaperPath(argument());
        const auto found = std::find_if(settings_.videos.begin(), settings_.videos.end(), [&](const fs::path& entry) { return SameVideoPath(entry, path); });
        if (found == settings_.videos.end()) throw Failure(L"请先导入该壁纸", E_INVALIDARG);
        accepted = Apply(*found); break;
    }
    case CommandKind::Remove: {
        const auto path = NormalizeWallpaperPath(argument());
        auto next = settings_;
        const bool removingPending = SameVideoPath(pendingVideo_, path);
        const bool removingActive = SameVideoPath(next.active, path);
        if (removingActive) next.active.clear();
        if (removingActive && pendingVideo_.empty()) next.manualPaused = false;
        std::erase_if(next.videos, [&](const fs::path& entry) { return SameVideoPath(entry, path); });
        next.ForgetPreferences(path);
        next.Save(dataDirectory_);
        settings_ = std::move(next);
        if (removingActive) DiscardRetainedWallpaper();
        if (removingPending) {
            const bool restored = RestoreRetainedWallpaper();
            pendingVideo_.clear();
            if (restored) RefreshPolicy();
            else {
                Stop(false);
                if (!settings_.active.empty()) Apply(settings_.active);
            }
        } else if (removingActive && pendingVideo_.empty()) {
            Stop(false);
            policy_.manual = settings_.manualPaused;
        }
        if (SameVideoPath(failedVideo_, path)) { failedVideo_.clear(); lastError_.clear(); }
        break;
    }
    case CommandKind::Relocate:
        accepted = Relocate(argument(), command.arguments.at(1)); break;
    case CommandKind::Pause:
    case CommandKind::Resume:
        if (IsImage(PlaybackPath())) break;
        policy_.manual = command.kind == CommandKind::Pause;
        settings_.manualPaused = policy_.manual; RefreshPolicy(); Save(); break;
    case CommandKind::Stop: Stop(); break;
    case CommandKind::Mute: {
        if (IsImage(PlaybackPath())) break;
        if (PlaybackPath().empty()) { settings_.mute = argument() == L"1"; Save(); break; }
        auto preferences = settings_.PreferencesFor(PlaybackPath());
        preferences.mute = argument() == L"1";
        SetWallpaperPreferences(PlaybackPath(), preferences); break;
    }
    case CommandKind::VideoMute:
    case CommandKind::VideoFit: {
        const auto path = NormalizeWallpaperPath(argument());
        auto preferences = settings_.PreferencesFor(path);
        if (command.kind == CommandKind::VideoMute) {
            if (IsImage(path)) break;
            preferences.mute = command.arguments[1] == L"1";
        }
        else preferences.fit = static_cast<FitMode>(command.arguments[1][0] - L'0');
        SetWallpaperPreferences(path, preferences); break;
    }
    case CommandKind::Fullscreen:
        settings_.pauseFullscreen = argument() == L"1"; RefreshPolicy(); Save(); break;
    case CommandKind::Coverage:
        settings_.pauseFullscreen = argument() != L"0";
        settings_.releaseOnCover = argument() == L"2";
        RefreshPolicy(); Save(); break;
    case CommandKind::Startup:
        if (options_.smoke || options_.testSession) throw Failure(L"测试会话不修改系统启动项", E_ACCESSDENIED);
        SetStartupEnabled(argument() == L"1"); break;
    case CommandKind::Fit: {
        const auto fit = static_cast<FitMode>(argument()[0] - L'0');
        if (PlaybackPath().empty()) { settings_.fit = fit; Save(); break; }
        auto preferences = settings_.PreferencesFor(PlaybackPath());
        preferences.fit = fit;
        SetWallpaperPreferences(PlaybackPath(), preferences); break;
    }
    }
    UpdateUi(); PublishStatus();
    return accepted;
}
void App::SetWallpaperPreferences(const fs::path& path, WallpaperPreferences preferences) {
    auto next = settings_;
    next.SetPreferences(path, preferences);
    Player* target = nullptr;
    if (SameVideoPath(PlaybackPath(), path)) target = player_.get();
    else if (HasRetainedWallpaper() && SameVideoPath(settings_.active, path)) target = retained_.player.get();
    const bool mutedWhileLoading = target == player_.get() && retained_.player && !pendingVideo_.empty();
    const auto previous = settings_.PreferencesFor(path);
    try {
        if (target) { target->SetFit(preferences.fit); target->SetMuted(mutedWhileLoading || preferences.mute); }
        next.Save(dataDirectory_);
    } catch (...) {
        if (target) { try { target->SetFit(previous.fit); target->SetMuted(mutedWhileLoading || previous.mute); } catch (...) {} }
        throw;
    }
    settings_ = std::move(next);
}
bool App::Relocate(const fs::path& oldPath, const fs::path& newPath) {
    const auto original = NormalizeWallpaperPath(oldPath);
    const auto replacement = NormalizeWallpaperPath(newPath);
    if (IsImage(original) != IsImage(replacement))
        throw Failure(L"请选择与原壁纸类型相同的文件。", E_INVALIDARG);
    auto next = settings_;
    const auto entry = std::find_if(next.videos.begin(), next.videos.end(),
        [&](const fs::path& video) { return SameVideoPath(video, original); });
    if (entry == next.videos.end()) throw Failure(L"原壁纸已从壁纸库移除。", E_INVALIDARG);
    if (IsFile(original)) throw Failure(L"原壁纸文件已可用，请直接应用。", E_INVALIDARG);
    if (!IsFile(replacement)) {
        ShowFailure(Failure(L"选定的文件不可用，请重新选择。", HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)), false, original);
        return false;
    }
    const bool retry = SameVideoPath(PlaybackPath(), original) ||
        (pendingVideo_.empty() && failedVideoMissing_ && SameVideoPath(failedVideo_, original));
    const auto preferences = next.PreferencesFor(original);
    if (std::any_of(next.videos.begin(), next.videos.end(), [&](const fs::path& video) { return SameVideoPath(video, replacement); }))
        next.videos.erase(entry);
    else { *entry = replacement; next.SetPreferences(replacement, preferences); }
    next.ForgetPreferences(original);
    const bool replacingActive = SameVideoPath(next.active, original);
    if (replacingActive) next.active.clear();
    next.Save(dataDirectory_);
    settings_ = std::move(next);
    if (replacingActive) DiscardRetainedWallpaper();
    if (SameVideoPath(failedVideo_, original)) { failedVideo_.clear(); lastError_.clear(); }
    return !retry || Apply(replacement);
}
}
