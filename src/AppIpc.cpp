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
        << ",\"Full\":" << importResult_.full << ",\"FoldersAdded\":" << importResult_.foldersAdded << '}'
        << ",\"Running\":" << (wallpaper_ || autoUnloaded_ ? "true" : "false")
        << ",\"ResourcesReleased\":" << (autoUnloaded_ ? "true" : "false")
        << ",\"ManualPaused\":" << (policy_.manual ? "true" : "false")
        << ",\"Muted\":" << (preferences.mute ? "true" : "false")
        << ",\"Volume\":" << std::clamp(preferences.volume, 0, 100)
        << ",\"PauseFullscreen\":" << (settings_.pauseFullscreen ? "true" : "false")
        << ",\"ReleaseOnCover\":" << (settings_.releaseOnCover ? "true" : "false")
        << ",\"Startup\":" << (startup != StartupState::Disabled ? "true" : "false")
        << ",\"StartupNeedsUpdate\":" << (startup == StartupState::NeedsUpdate ? "true" : "false")
        << ",\"Fit\":" << static_cast<int>(preferences.fit) << ",\"Videos\":[";
    for (size_t i = 0; i < resolvedVideos_.size(); ++i) {
        if (i) output << ',';
        output << JsonString(resolvedVideos_[i].wstring());
    }
    output << "],\"VideoSettings\":[";
    for (size_t i = 0; i < resolvedVideos_.size(); ++i) {
        if (i) output << ',';
        const auto item = settings_.PreferencesFor(resolvedVideos_[i]);
        output << "{\"Muted\":" << (item.mute ? "true" : "false")
            << ",\"Fit\":" << static_cast<int>(item.fit)
            << ",\"Volume\":" << std::clamp(item.volume, 0, 100) << '}';
    }
    output << "],\"Folders\":[";
    for (size_t i = 0; i < folderStatuses_.size(); ++i) {
        if (i) output << ',';
        const auto& folder = folderStatuses_[i];
        output << "{\"Path\":" << JsonString(folder.path.wstring())
            << ",\"Available\":" << (folder.available ? "true" : "false")
            << ",\"ImageCount\":" << folder.imageCount
            << ",\"VideoCount\":" << folder.videoCount << '}';
    }
    output << "],\"StandaloneFiles\":[";
    for (size_t i = 0; i < settings_.videos.size(); ++i) {
        if (i) output << ',';
        output << JsonString(settings_.videos[i].wstring());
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
    case CommandKind::AddFolders: {
        std::vector<fs::path> folders;
        for (const auto& folder : command.arguments) folders.emplace_back(folder);
        AddFolders(folders); break;
    }
    case CommandKind::RemoveFolder:
        RemoveFolder(argument()); break;
    case CommandKind::Rescan:
        RebuildLibrary(); break;
    case CommandKind::Apply: {
        const auto path = NormalizeWallpaperPath(argument());
        const auto found = std::find_if(resolvedVideos_.begin(), resolvedVideos_.end(), [&](const fs::path& entry) { return SameVideoPath(entry, path); });
        if (found == resolvedVideos_.end()) throw Failure(L"请先导入该壁纸", E_INVALIDARG);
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
        const bool underFolder = std::any_of(next.folders.begin(), next.folders.end(),
            [&](const fs::path& folder) { return IsPathUnderFolder(path, folder); });
        if (underFolder && std::none_of(next.excluded.begin(), next.excluded.end(),
            [&](const fs::path& entry) { return SameVideoPath(entry, path); })) {
            next.excluded.push_back(path);
        }
        next.ForgetPreferences(path);
        next.Save(dataDirectory_);
        settings_ = std::move(next);
        RebuildLibrary();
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
    case CommandKind::RelocateBatch: {
        std::vector<std::pair<fs::path, fs::path>> paths;
        paths.reserve(command.arguments.size() / 2);
        for (size_t i = 0; i < command.arguments.size(); i += 2)
            paths.emplace_back(command.arguments[i], command.arguments[i + 1]);
        accepted = RelocateWallpapers(paths, true);
        break;
    }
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
    case CommandKind::VideoFit:
    case CommandKind::VideoVolume: {
        const auto path = NormalizeWallpaperPath(argument());
        auto preferences = settings_.PreferencesFor(path);
        if (command.kind == CommandKind::VideoMute) {
            if (IsImage(path)) break;
            preferences.mute = command.arguments[1] == L"1";
        } else if (command.kind == CommandKind::VideoVolume) {
            if (IsImage(path)) break;
            preferences.volume = std::stoi(command.arguments[1]);
        } else preferences.fit = static_cast<FitMode>(command.arguments[1][0] - L'0');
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
    const auto normalized = NormalizeWallpaperPath(path);
    const bool inVideos = std::any_of(settings_.videos.begin(), settings_.videos.end(),
        [&](const fs::path& entry) { return SameVideoPath(entry, normalized); });
    if (!inVideos && !InLibrary(normalized))
        throw Failure(L"壁纸已从壁纸库移除", E_INVALIDARG);
    auto next = settings_;
    next.SetPreferences(normalized, preferences, false);
    Player* target = nullptr;
    if (SameVideoPath(PlaybackPath(), normalized)) target = player_.get();
    else if (HasRetainedWallpaper() && SameVideoPath(settings_.active, normalized)) target = retained_.player.get();
    const bool mutedWhileLoading = target == player_.get() && retained_.player && !pendingVideo_.empty();
    const auto previous = settings_.PreferencesFor(normalized);
    try {
        if (target) {
            target->SetFit(preferences.fit);
            target->SetMuted(mutedWhileLoading || preferences.mute);
            target->SetVolume(preferences.volume);
        }
        next.Save(dataDirectory_);
    } catch (...) {
        if (target) {
            try {
                target->SetFit(previous.fit);
                target->SetMuted(mutedWhileLoading || previous.mute);
                target->SetVolume(previous.volume);
            } catch (...) {}
        }
        throw;
    }
    settings_ = std::move(next);
}
bool App::Relocate(const fs::path& oldPath, const fs::path& newPath) {
    return RelocateWallpapers({{oldPath, newPath}}, false);
}
bool App::RelocateWallpapers(const std::vector<std::pair<fs::path, fs::path>>& paths, bool batch) {
    auto next = settings_;
    fs::path playbackReplacement, failedReplacement;
    bool replacingActive = false;
    for (const auto& [oldPath, newPath] : paths) {
        const auto original = NormalizeWallpaperPath(oldPath);
        const auto replacement = NormalizeWallpaperPath(newPath);
        if (IsImage(original) != IsImage(replacement))
            throw Failure(L"请选择与原壁纸类型相同的文件。", E_INVALIDARG);
        if (batch && !SameVideoPath(original.filename(), replacement.filename()))
            throw Failure(L"批量修复需要与原文件同名。", E_INVALIDARG);
        const auto entry = std::find_if(next.videos.begin(), next.videos.end(),
            [&](const fs::path& video) { return SameVideoPath(video, original); });
        if (entry == next.videos.end())
            throw Failure(batch ? L"原壁纸已从壁纸库移除，请重新扫描。" : L"原壁纸已从壁纸库移除。", E_INVALIDARG);
        if (IsFile(original))
            throw Failure(batch ? L"原壁纸文件已可用，请重新扫描。" : L"原壁纸文件已可用，请直接应用。", E_INVALIDARG);
        if (!IsFile(replacement)) {
            const Failure error(L"选定的文件不可用，请重新选择。", HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
            if (batch) throw error;
            ShowFailure(error, false, original);
            return false;
        }
        const bool alreadyInLibrary = std::any_of(next.videos.begin(), next.videos.end(),
            [&](const fs::path& video) { return SameVideoPath(video, replacement); });
        if (alreadyInLibrary && batch) throw Failure(L"目标文件已在壁纸库中，请重新扫描。", E_INVALIDARG);
        const auto preferences = next.PreferencesFor(original);
        if (alreadyInLibrary) next.videos.erase(entry);
        else { *entry = replacement; next.SetPreferences(replacement, preferences); }
        next.ForgetPreferences(original);
        if (SameVideoPath(PlaybackPath(), original)) playbackReplacement = replacement;
        if (SameVideoPath(failedVideo_, original)) failedReplacement = replacement;
        if (SameVideoPath(next.active, original)) {
            next.active.clear();
            replacingActive = true;
        }
    }
    next.Save(dataDirectory_);
    settings_ = std::move(next);
    RebuildLibrary();
    if (replacingActive) DiscardRetainedWallpaper();
    const bool retryFailed = pendingVideo_.empty() && failedVideoMissing_ && !failedReplacement.empty();
    if (!failedReplacement.empty()) { failedVideo_.clear(); lastError_.clear(); failedVideoMissing_ = false; }
    const auto& reapply = playbackReplacement.empty() && retryFailed ? failedReplacement : playbackReplacement;
    if (reapply.empty()) return true;
    const bool applied = Apply(reapply);
    return applied || batch;
}
}
