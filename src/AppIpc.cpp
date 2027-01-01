#include "App.h"
#include "Protocol.h"
#include "FileStore.h"

namespace qj {
namespace {
void AppendJsonString(std::string& output, const std::wstring& value) {
    output.push_back('"');
    if (!value.empty()) {
        const int length = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
        std::string utf8(static_cast<size_t>(length), '\0');
        WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), utf8.data(), length, nullptr, nullptr);
        for (unsigned char ch : utf8) {
            if (ch == '"' || ch == '\\') { output.push_back('\\'); output.push_back(static_cast<char>(ch)); }
            else if (ch < 32) {
                constexpr char hex[] = "0123456789abcdef";
                output.append("\\u00", 4);
                output.push_back(hex[ch >> 4]);
                output.push_back(hex[ch & 0xF]);
            } else output.push_back(static_cast<char>(ch));
        }
    }
    output.push_back('"');
}
}
bool App::StartupCacheFresh() const {
    if (options_.smoke || options_.testSession) return true;
    return startupCheckedAt_ != 0 && (GetTickCount64() - startupCheckedAt_) < 5000;
}
StartupState App::CurrentStartupState() {
    if (options_.smoke || options_.testSession) return StartupState::Disabled;
    const ULONGLONG now = GetTickCount64();
    if (startupCheckedAt_ && now - startupCheckedAt_ < 5000) return cachedStartup_;
    cachedStartup_ = ReadStartupState();
    startupCheckedAt_ = now ? now : 1;
    return cachedStartup_;
}
void App::PublishStatus() {
    const bool hasVideoError = lastCommandError_.empty() && !failedVideo_.empty();
    const auto startup = CurrentStartupState();
    const auto preferences = settings_.PreferencesFor(PlaybackPath());
    std::string body;
    body.reserve(lastSnapshotBody_.size() + 256);
    body.append("\"Protocol\":"); body.append(std::to_string(ProtocolVersion));
    body.append(",\"ProcessId\":"); body.append(std::to_string(GetCurrentProcessId()));
    body.append(",\"Version\":"); AppendJsonString(body, Version);
    body.append(",\"Active\":"); AppendJsonString(body, settings_.active.wstring());
    body.append(",\"PendingVideo\":"); AppendJsonString(body, pendingVideo_.wstring());
    body.append(",\"Status\":"); AppendJsonString(body, Status());
    body.append(",\"Error\":"); AppendJsonString(body, lastCommandError_.empty() ? lastError_ : lastCommandError_);
    body.append(",\"ErrorVideo\":"); AppendJsonString(body, hasVideoError ? failedVideo_.wstring() : L"");
    body.append(",\"ErrorVideoMissing\":"); body.append(hasVideoError && failedVideoMissing_ ? "true" : "false");
    body.append(",\"Import\":{\"Added\":"); body.append(std::to_string(importResult_.added));
    body.append(",\"Duplicate\":"); body.append(std::to_string(importResult_.duplicate));
    body.append(",\"Unavailable\":"); body.append(std::to_string(importResult_.unavailable));
    body.append(",\"Invalid\":"); body.append(std::to_string(importResult_.invalid));
    body.append(",\"Full\":"); body.append(std::to_string(importResult_.full));
    body.append(",\"FoldersAdded\":"); body.append(std::to_string(importResult_.foldersAdded));
    body.append(",\"Truncated\":"); body.append(std::to_string(importResult_.truncated));
    body.append("},\"Running\":"); body.append(wallpaper_ || autoUnloaded_ ? "true" : "false");
    body.append(",\"ResourcesReleased\":"); body.append(autoUnloaded_ ? "true" : "false");
    body.append(",\"ManualPaused\":"); body.append(policy_.manual ? "true" : "false");
    body.append(",\"Muted\":"); body.append(preferences.mute ? "true" : "false");
    body.append(",\"Volume\":"); body.append(std::to_string(std::clamp(preferences.volume, 0, 100)));
    body.append(",\"Speed\":"); body.append(std::to_string(std::clamp(preferences.speed, MinPlaybackSpeed, MaxPlaybackSpeed)));
    body.append(",\"PauseFullscreen\":"); body.append(settings_.pauseFullscreen ? "true" : "false");
    body.append(",\"ReleaseOnCover\":"); body.append(settings_.releaseOnCover ? "true" : "false");
    body.append(",\"BatteryPolicy\":"); body.append(std::to_string(static_cast<int>(settings_.batteryPolicy)));
    body.append(",\"MuteOnOtherAudio\":"); body.append(settings_.muteOnOtherAudio ? "true" : "false");
    body.append(",\"MutedByOtherAudio\":"); body.append(otherAudioMuted_ ? "true" : "false");
    body.append(",\"SlideshowInterval\":"); body.append(std::to_string(std::clamp(settings_.slideshowInterval, 0, MaxSlideshowInterval)));
    body.append(",\"SlideshowMode\":"); body.append(std::to_string(static_cast<int>(settings_.slideshowMode)));
    body.append(",\"Theme\":"); body.append(std::to_string(static_cast<int>(settings_.theme)));
    body.append(",\"LibraryTruncated\":"); body.append(std::to_string(libraryTruncated_));
    body.append(",\"Startup\":"); body.append(startup != StartupState::Disabled ? "true" : "false");
    body.append(",\"StartupNeedsUpdate\":"); body.append(startup == StartupState::NeedsUpdate ? "true" : "false");
    body.append(",\"Fit\":"); body.append(std::to_string(static_cast<int>(preferences.fit)));
    body.append(",\"Videos\":[");
    for (size_t i = 0; i < resolvedVideos_.size(); ++i) {
        if (i) body.push_back(',');
        AppendJsonString(body, resolvedVideos_[i].wstring());
    }
    body.append("],\"VideoSettings\":[");
    for (size_t i = 0; i < resolvedVideos_.size(); ++i) {
        if (i) body.push_back(',');
        const auto item = settings_.PreferencesFor(resolvedVideos_[i]);
        body.append("{\"Muted\":"); body.append(item.mute ? "true" : "false");
        body.append(",\"Volume\":"); body.append(std::to_string(std::clamp(item.volume, 0, 100)));
        body.append(",\"Fit\":"); body.append(std::to_string(static_cast<int>(item.fit)));
        body.append(",\"Speed\":"); body.append(std::to_string(std::clamp(item.speed, MinPlaybackSpeed, MaxPlaybackSpeed)));
        body.append(",\"Pinned\":"); body.append(item.pinned ? "true" : "false");
        body.append(",\"Favorite\":"); body.append(item.favorite ? "true" : "false");
        body.push_back('}');
    }
    body.append("],\"Folders\":[");
    for (size_t i = 0; i < folderStatuses_.size(); ++i) {
        if (i) body.push_back(',');
        const auto& folder = folderStatuses_[i];
        body.append("{\"Path\":"); AppendJsonString(body, folder.path.wstring());
        body.append(",\"Available\":"); body.append(folder.available ? "true" : "false");
        body.append(",\"VideoCount\":"); body.append(std::to_string(folder.videoCount));
        body.push_back('}');
    }
    body.append("],\"StandaloneFiles\":[");
    for (size_t i = 0; i < settings_.videos.size(); ++i) {
        if (i) body.push_back(',');
        AppendJsonString(body, settings_.videos[i].wstring());
    }
    body.append("],\"StandaloneFileStates\":[");
    for (size_t i = 0; i < settings_.videos.size(); ++i) {
        if (i) body.push_back(',');
        const bool available = i < standaloneAvailable_.size() ? standaloneAvailable_[i] : IsFile(settings_.videos[i]);
        body.append(available ? "true" : "false");
    }
    body.append("],\"Excluded\":[");
    for (size_t i = 0; i < settings_.excluded.size(); ++i) {
        if (i) body.push_back(',');
        AppendJsonString(body, settings_.excluded[i].wstring());
    }
    body.append("]}");
    const auto statusFile = dataDirectory_ / L"status.json";
    if (snapshotRevision_ != 0 && body == lastSnapshotBody_ && IsFile(statusFile)) {
        statusDirty_ = false;
        return;
    }
    if (++snapshotRevision_ == 0) snapshotRevision_ = 1;
    std::string snapshot;
    snapshot.reserve(body.size() + 32);
    snapshot.append("{\"Revision\":");
    snapshot.append(std::to_string(snapshotRevision_));
    snapshot.push_back(',');
    snapshot.append(body);
    WriteDataFile(statusFile, dataDirectory_ / L"status.pending.json", snapshot, false);
    lastSnapshotBody_ = std::move(body);
    statusDirty_ = false;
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
    case CommandKind::RelocateFolder:
        RelocateFolder(argument(), command.arguments.at(1)); break;
    case CommandKind::RestoreExcluded:
        RestoreExcluded(argument()); break;
    case CommandKind::RestoreAllExcluded:
        RestoreAllExcluded(); break;
    case CommandKind::Rescan:
        ReconcileLibrary(true); break;
    case CommandKind::RescanAsync:
        StartAsyncRescan(); break;
    case CommandKind::Apply: {
        const auto path = NormalizeWallpaperPath(argument());
        const bool wasInLibrary = InLibrary(path);
        auto found = std::find_if(resolvedVideos_.begin(), resolvedVideos_.end(), [&](const fs::path& entry) { return SameVideoPath(entry, path); });
        if (found == resolvedVideos_.end() || !IsFile(*found)) {
            const auto id = settings_.IdentityFor(path, false);
            ReconcileLibrary(true);
            fs::path target = path;
            if (id.valid) {
                const auto mapped = std::find_if(settings_.fileIds.begin(), settings_.fileIds.end(),
                    [&](const FileIdentityEntry& entry) { return !entry.directory && entry.identity == id; });
                if (mapped != settings_.fileIds.end()) target = mapped->path;
            }
            found = std::find_if(resolvedVideos_.begin(), resolvedVideos_.end(), [&](const fs::path& entry) { return SameVideoPath(entry, target); });
            if (found == resolvedVideos_.end()) {
                if (!wasInLibrary) throw Failure(L"请先导入该壁纸", E_INVALIDARG);
                ShowFailure(Failure(L"找不到原壁纸文件，已刷新壁纸库。", HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)), true);
                accepted = false;
                break;
            }
        }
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
            if (const auto id = ReadFileIdentity(path, false); id.valid)
                next.SetIdentity(path, false, id);
        } else if (!underFolder) {
            next.ForgetIdentity(path, false);
        }
        next.ForgetPreferences(path);
        next.ForgetCustomOrder(path);
        next.Save(dataDirectory_);
        settings_ = std::move(next);
        RebuildLibrary();
        if (removingActive) DiscardRetainedWallpaper();
        if (removingPending) {
            const bool restored = RestoreRetainedWallpaper();
            pendingVideo_.clear();
            if (restored) {
                const auto prefs = settings_.PreferencesFor(settings_.active);
                if (player_->HasAudioPipeline() != prefs.AudioEnabled())
                    ReloadAudioMode();
                RefreshPolicy();
            } else {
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
    case CommandKind::Reorder: {
        std::vector<fs::path> order;
        order.reserve(command.arguments.size());
        for (const auto& path : command.arguments) order.emplace_back(path);
        ReorderWallpapers(order);
        break;
    }
    case CommandKind::Pause:
    case CommandKind::Resume:
        policy_.manual = command.kind == CommandKind::Pause;
        settings_.manualPaused = policy_.manual; RefreshPolicy(); Save(); break;
    case CommandKind::Stop: Stop(); break;
    case CommandKind::Mute: {
        if (PlaybackPath().empty()) { settings_.mute = argument() == L"1"; Save(); break; }
        auto preferences = settings_.PreferencesFor(PlaybackPath());
        preferences.mute = argument() == L"1";
        SetWallpaperPreferences(PlaybackPath(), preferences); break;
    }
    case CommandKind::Volume: {
        const int volume = std::stoi(argument());
        if (PlaybackPath().empty()) { settings_.volume = volume; Save(); break; }
        auto preferences = settings_.PreferencesFor(PlaybackPath());
        preferences.volume = volume;
        SetWallpaperPreferences(PlaybackPath(), preferences); break;
    }
    case CommandKind::VideoMute:
    case CommandKind::VideoVolume:
    case CommandKind::VideoAudio:
    case CommandKind::VideoFit:
    case CommandKind::VideoSpeed:
    case CommandKind::VideoPin:
    case CommandKind::VideoFavorite: {
        const auto path = NormalizeWallpaperPath(argument());
        auto preferences = settings_.PreferencesFor(path);
        if (command.kind == CommandKind::VideoMute) {
            preferences.mute = command.arguments[1] == L"1";
        } else if (command.kind == CommandKind::VideoVolume) {
            preferences.volume = std::stoi(command.arguments[1]);
        } else if (command.kind == CommandKind::VideoAudio) {
            preferences.mute = command.arguments[1] == L"1";
            preferences.volume = std::stoi(command.arguments[2]);
        } else if (command.kind == CommandKind::VideoSpeed) {
            preferences.speed = std::stoi(command.arguments[1]);
        } else if (command.kind == CommandKind::VideoPin) {
            preferences.pinned = command.arguments[1] == L"1";
        } else if (command.kind == CommandKind::VideoFavorite) {
            preferences.favorite = command.arguments[1] == L"1";
        } else {
            preferences.fit = static_cast<FitMode>(command.arguments[1][0] - L'0');
        }
        SetWallpaperPreferences(path, preferences); break;
    }
    case CommandKind::Fullscreen:
        settings_.pauseFullscreen = argument() == L"1"; RefreshPolicy(); Save(); break;
    case CommandKind::Coverage:
        settings_.pauseFullscreen = argument() != L"0";
        settings_.releaseOnCover = argument() == L"2";
        RefreshPolicy(); Save(); break;
    case CommandKind::BatteryPolicy:
        settings_.batteryPolicy = static_cast<BatteryPolicy>(std::stoi(argument()));
        RefreshPolicy(); Save(); break;
    case CommandKind::MuteOnOtherAudio:
        settings_.muteOnOtherAudio = argument() == L"1"; RefreshPolicy(); Save(); break;
    case CommandKind::Slideshow: {
        const int interval = std::stoi(command.arguments[0]);
        const auto mode = static_cast<SlideshowMode>(std::stoi(command.arguments[1]));
        if (mode != settings_.slideshowMode)
            slideshowPlayed_.clear();
        settings_.slideshowInterval = interval;
        settings_.slideshowMode = mode;
        ResetSlideshowSchedule();
        Save(); break;
    }
    case CommandKind::NextWallpaper:
        accepted = AdvanceSlideshow(true); break;
    case CommandKind::Theme:
        settings_.theme = static_cast<AppTheme>(std::stoi(argument()));
        ApplyMenuTheme(false);
        Save(); break;
    case CommandKind::Startup:
        if (options_.smoke || options_.testSession) throw Failure(L"测试会话不修改系统启动项", E_ACCESSDENIED);
        SetStartupEnabled(argument() == L"1");
        startupCheckedAt_ = 0;
        break;
    case CommandKind::Fit: {
        const auto fit = static_cast<FitMode>(argument()[0] - L'0');
        if (PlaybackPath().empty()) { settings_.fit = fit; Save(); break; }
        auto preferences = settings_.PreferencesFor(PlaybackPath());
        preferences.fit = fit;
        SetWallpaperPreferences(PlaybackPath(), preferences); break;
    }
    }
    UpdateUi(); statusDirty_ = true; PublishStatus();
    return accepted;
}
void App::SetWallpaperPreferences(const fs::path& path, WallpaperPreferences preferences) {
    const auto normalized = NormalizeWallpaperPath(path);
    const bool inVideos = std::any_of(settings_.videos.begin(), settings_.videos.end(),
        [&](const fs::path& entry) { return SameVideoPath(entry, normalized); });
    if (!inVideos && !InLibrary(normalized))
        throw Failure(L"壁纸已从壁纸库移除", E_INVALIDARG);
    auto next = settings_;
    const auto previous = settings_.PreferencesFor(normalized);
    next.SetPreferences(normalized, preferences, false);
    if (const auto id = ReadFileIdentity(normalized, false); id.valid)
        next.SetIdentity(normalized, false, id);
    // Persist before mutating the live player so save failures never alter playback state.
    next.Save(dataDirectory_);
    settings_ = std::move(next);
    if (preferences.pinned != previous.pinned) {
        RebuildLibrary();
    } else {
        ++libraryMutationSeq_;
        statusDirty_ = true;
    }

    Player* target = nullptr;
    if (SameVideoPath(PlaybackPath(), normalized)) target = player_.get();
    else if (HasRetainedWallpaper() && SameVideoPath(settings_.active, normalized)) target = retained_.player.get();
    if (!target) return;

    const bool mutedWhileLoading = target == player_.get() && HasRetainedWallpaper() && !pendingVideo_.empty();
    if (preferences.fit != previous.fit) {
        target->SetFit(preferences.fit);
    }
    if (preferences.speed != previous.speed) {
        target->SetSpeed(preferences.speed);
    }
    if (preferences.mute != previous.mute || preferences.volume != previous.volume) {
        if (!preferences.AudioEnabled() && target == player_.get()) otherAudioMuted_ = false;
        if (target == player_.get() && wallpaper_ &&
            target->HasAudioPipeline() != preferences.AudioEnabled()) {
            ReloadAudioMode();
        } else {
            target->SetVolume(preferences.volume);
            target->SetMuted(mutedWhileLoading || !preferences.AudioEnabled() || (target == player_.get() && otherAudioMuted_));
        }
        if (target == player_.get()) RefreshPolicy();
    }
}
bool App::Relocate(const fs::path& oldPath, const fs::path& newPath) {
    return RelocateWallpapers({{oldPath, newPath}}, false);
}
bool App::RelocateWallpapers(const std::vector<std::pair<fs::path, fs::path>>& paths, bool batch) {
    auto next = settings_;
    fs::path playbackReplacement, failedReplacement;
    bool replacingActive = false;
    const auto isUnderAnyFolder = [&](const fs::path& file) {
        return std::any_of(next.folders.begin(), next.folders.end(),
            [&](const fs::path& folder) { return IsPathUnderFolder(file, folder); });
    };
    for (const auto& [oldPath, newPath] : paths) {
        const auto original = NormalizeWallpaperPath(oldPath);
        const auto replacement = NormalizeWallpaperPath(newPath);
        if (batch && !SameVideoPath(original.filename(), replacement.filename()))
            throw Failure(L"批量修复需要与原文件同名。", E_INVALIDARG);
        const auto entry = std::find_if(next.videos.begin(), next.videos.end(),
            [&](const fs::path& video) { return SameVideoPath(video, original); });
        const bool standalone = entry != next.videos.end();
        const bool folderOwned = !standalone && !batch && InLibrary(original);
        if (!standalone && !folderOwned)
            throw Failure(batch ? L"原壁纸已从壁纸库移除，请重新扫描。" : L"原壁纸已从壁纸库移除。", E_INVALIDARG);
        if (IsFile(original))
            throw Failure(batch ? L"原壁纸文件已可用，请重新扫描。" : L"原壁纸文件已可用，请直接应用。", E_INVALIDARG);
        if (!IsFile(replacement)) {
            const Failure error(L"选定的文件不可用，请重新选择。", HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
            if (batch) throw error;
            ShowFailure(error, false, original);
            return false;
        }
        const bool inStandalone = std::any_of(next.videos.begin(), next.videos.end(),
            [&](const fs::path& video) { return SameVideoPath(video, replacement); });
        const bool underFolder = isUnderAnyFolder(replacement);
        const bool alreadyInLibrary = inStandalone || (underFolder && InLibrary(replacement));
        if (alreadyInLibrary && batch) throw Failure(L"目标文件已在壁纸库中，请重新扫描。", E_INVALIDARG);
        const bool hasPreferences = next.HasPreferences(original);
        const auto preferences = next.PreferencesFor(original);
        if (standalone) {
            if (alreadyInLibrary) {
                next.videos.erase(entry);
            } else if (underFolder) {
                next.videos.erase(entry);
                std::erase_if(next.excluded, [&](const fs::path& item) { return SameVideoPath(item, replacement); });
                if (hasPreferences && !next.HasPreferences(replacement))
                    next.SetPreferences(replacement, preferences, false);
            } else {
                *entry = replacement;
                next.SetPreferences(replacement, preferences);
            }
        } else {
            if (underFolder) {
                std::erase_if(next.excluded, [&](const fs::path& item) { return SameVideoPath(item, replacement); });
                if (hasPreferences && !next.HasPreferences(replacement))
                    next.SetPreferences(replacement, preferences, false);
            } else if (!alreadyInLibrary) {
                next.videos.push_back(replacement);
                next.SetPreferences(replacement, hasPreferences ? preferences : WallpaperPreferences{}, false);
            }
        }
        next.ForgetPreferences(original);
        next.ReplaceCustomOrderPath(original, replacement);
        next.ForgetIdentity(original, false);
        if (const auto id = ReadFileIdentity(replacement, false); id.valid)
            next.SetIdentity(replacement, false, id);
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
void App::ReorderWallpapers(const std::vector<fs::path>& order) {
    if (order.empty() || order.size() > MaxVideos)
        throw Failure(L"排序列表数量无效", E_INVALIDARG);
    std::vector<fs::path> normalizedOrder;
    normalizedOrder.reserve(order.size());
    for (const auto& rawPath : order) {
        const auto normalized = NormalizeWallpaperPath(rawPath);
        if (!InLibrary(normalized))
            throw Failure(L"排序列表包含不在壁纸库中的壁纸", E_INVALIDARG);
        if (std::any_of(normalizedOrder.begin(), normalizedOrder.end(),
            [&](const fs::path& existing) { return SameVideoPath(existing, normalized); }))
            throw Failure(L"排序列表包含重复壁纸", E_INVALIDARG);
        normalizedOrder.push_back(normalized);
    }
    auto next = settings_;
    const auto isUnderUnavailableFolder = [&](const fs::path& path) {
        return std::any_of(folderStatuses_.begin(), folderStatuses_.end(), [&](const FolderSourceStatus& status) {
            return !status.available && IsPathUnderFolder(path, status.path);
        });
    };
    for (const auto& existing : settings_.customOrder) {
        if (normalizedOrder.size() >= MaxVideos) break;
        if (!isUnderUnavailableFolder(existing)) continue;
        if (std::none_of(normalizedOrder.begin(), normalizedOrder.end(),
            [&](const fs::path& entry) { return SameVideoPath(entry, existing); }))
            normalizedOrder.push_back(existing);
    }
    next.customOrder = std::move(normalizedOrder);
    for (const auto& path : next.customOrder) {
        if (!next.IdentityFor(path, false).valid && IsFile(path)) {
            if (const auto id = ReadFileIdentity(path, false); id.valid)
                next.SetIdentity(path, false, id);
        }
    }
    next.Save(dataDirectory_);
    settings_ = std::move(next);
    RebuildLibrary();
}
}
